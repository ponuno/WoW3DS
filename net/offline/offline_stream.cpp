// offline_stream.cpp — W3DO v3 region reader and bounded region cache.
//
// The global catalogs are parsed once by offline_data.cpp. Spawns stay in per-region blocks inside
// the SPWN section; this file seeks to the requested block, inflates it if needed and keeps only a
// small LRU window resident. The .w3dp asset streamer is deliberately not involved.
#include "offline_data.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "../inflate.hpp"

namespace w3n {
namespace offline {

namespace {

struct SectionRef {
    uint32_t tag = 0, offset = 0, size = 0, codec = 0;
};

uint32_t fourcc(const char* s) {
    return ((uint32_t)(uint8_t)s[0]) | ((uint32_t)(uint8_t)s[1] << 8) |
           ((uint32_t)(uint8_t)s[2] << 16) | ((uint32_t)(uint8_t)s[3] << 24);
}

bool readAt(FILE* f, uint32_t offset, uint32_t size, Bytes& out) {
    out.resize(size);
    if (!size) return true;
    if (fseek(f, (long)offset, SEEK_SET) != 0) return false;
    return fread(out.data(), 1, size, f) == size;
}

bool readSection(FILE* f, const SectionRef& s, uint32_t fileSize, Bytes& out) {
    if (s.offset > fileSize || s.size > fileSize - s.offset) return false;
    Bytes stored;
    if (!readAt(f, s.offset, s.size, stored)) return false;
    if (s.codec == 0) { out.swap(stored); return true; }
    if (s.codec == 1) return zlibInflate(stored.data(), stored.size(), out, 0, kWorldDataMaxBytes);
    return false;
}

}  // namespace

WorldPack::~WorldPack() {
    if (file_) fclose(file_);
}

bool WorldPack::open(const char* path, WorldData& out, std::string& err) {
    const auto openStart = std::chrono::steady_clock::now();
    out = WorldData();
    out.streamed = false;
    stats_ = Stats();
    clock_ = 0;
    for (Cached& c : cache_) { c = Cached(); }
    if (file_) { fclose(file_); file_ = nullptr; }

    file_ = fopen(path, "rb");
    if (!file_) { err = std::string("cannot open ") + path; return false; }
    if (fseek(file_, 0, SEEK_END) != 0) { err = "seek failed"; return false; }
    const long end = ftell(file_);
    if (end < 12) { err = "offline pack is truncated"; return false; }
    const uint32_t fileSize = (uint32_t)end;
    rewind(file_);

    uint8_t head[12];
    if (fread(head, 1, sizeof head, file_) != sizeof head) { err = "short header read"; return false; }
    const uint32_t magic = (uint32_t)head[0] | ((uint32_t)head[1] << 8) |
                           ((uint32_t)head[2] << 16) | ((uint32_t)head[3] << 24);
    const uint16_t version = (uint16_t)head[4] | ((uint16_t)head[5] << 8);
    const uint32_t count = (uint32_t)head[8] | ((uint32_t)head[9] << 8) |
                           ((uint32_t)head[10] << 16) | ((uint32_t)head[11] << 24);
    if (magic != fourcc("W3DO") || version != 3) { err = "not a W3DO v3 pack"; return false; }
    if (count == 0 || count > 64) { err = "bad section count"; return false; }

    SectionRef sections[64];
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t raw[16];
        if (fread(raw, 1, sizeof raw, file_) != sizeof raw) { err = "truncated section table"; return false; }
        SectionRef s;
        s.tag = (uint32_t)raw[0] | ((uint32_t)raw[1] << 8) | ((uint32_t)raw[2] << 16) | ((uint32_t)raw[3] << 24);
        s.offset = (uint32_t)raw[4] | ((uint32_t)raw[5] << 8) | ((uint32_t)raw[6] << 16) | ((uint32_t)raw[7] << 24);
        s.size = (uint32_t)raw[8] | ((uint32_t)raw[9] << 8) | ((uint32_t)raw[10] << 16) | ((uint32_t)raw[11] << 24);
        s.codec = (uint32_t)raw[12] | ((uint32_t)raw[13] << 8) | ((uint32_t)raw[14] << 16) | ((uint32_t)raw[15] << 24);
        if (s.offset > fileSize || s.size > fileSize - s.offset) {
            err = "section points outside the file";
            return false;
        }
        sections[i] = s;
    }

    const SectionRef* ridx = nullptr;
    const SectionRef* spwn = nullptr;
    bool haveInfo = false, haveCreatures = false, haveBots = false;
    for (uint32_t i = 0; i < count; ++i) {
        const SectionRef& s = sections[i];
        if (s.tag == fourcc("RIDX")) ridx = &s;
        else if (s.tag == fourcc("SPWN")) spwn = &s;
        else if (s.tag == fourcc("INFO")) haveInfo = true;
        else if (s.tag == fourcc("CREA")) haveCreatures = true;
        else if (s.tag == fourcc("BOTS")) haveBots = true;
    }
    if (!ridx || !spwn) { err = "v3 pack has no RIDX/SPWN"; return false; }
    if (!haveInfo || !haveCreatures || !haveBots) { err = "v3 pack is missing INFO/CREA/BOTS"; return false; }

    spwnOffset_ = spwn->offset;
    spwnSize_ = spwn->size;
    for (uint32_t i = 0; i < count; ++i) {
        const SectionRef& s = sections[i];
        if (s.tag == fourcc("SPWN") || s.tag == fourcc("RIDX")) continue;
        Bytes body;
        if (!readSection(file_, s, fileSize, body)) { err = "cannot read a global section"; return false; }
        stats_.globalBytes += body.size();
        if (s.tag == fourcc("CREA") || s.tag == fourcc("ITEM") || s.tag == fourcc("LOOT") ||
            s.tag == fourcc("SPEL") || s.tag == fourcc("QUES") || s.tag == fourcc("META") ||
            s.tag == fourcc("INFO") || s.tag == fourcc("BOTS") || s.tag == fourcc("HOST") ||
            s.tag == fourcc("ATRP")) {
            if (!parseWorldSection(s.tag, body.data(), body.size(), out, err)) return false;
        }
    }

    Bytes idx;
    if (!readSection(file_, *ridx, fileSize, idx)) { err = "cannot read RIDX"; return false; }
    stats_.indexBytes = idx.size();
    if (!parseRegionIndex(idx.data(), idx.size(), spwnSize_, out, err)) return false;
    regions_ = out.regions;
    mapId_ = out.mapId;
    regionTiles_ = out.regionTiles ? out.regionTiles : 1;
    stats_.regionsInPack = (uint32_t)regions_.size();
    stats_.regionTiles = regionTiles_;
    out.streamed = true;
    out.formatVersion = 3;
    out.spawns.clear();
    const auto openEnd = std::chrono::steady_clock::now();
    stats_.openUs = (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(openEnd - openStart).count();
    err.clear();
    return true;
}

const RegionInfo* WorldPack::regionAt(uint32_t mapId, int rx, int ry) const {
    if (rx < 0 || ry < 0 || rx > 255 || ry > 255) return nullptr;
    const uint32_t id = mapId * 65536u + (uint32_t)(rx * 256 + ry);
    for (const RegionInfo& r : regions_)
        if (r.id == id) return &r;
    return nullptr;
}

const RegionInfo* WorldPack::regionForPoint(uint32_t mapId, float x, float y) const {
    const int tx = std::max(0, std::min(63, (int)std::floor(32.0f - y / 533.3333f)));
    const int ty = std::max(0, std::min(63, (int)std::floor(32.0f - x / 533.3333f)));
    return regionAt(mapId, tx / (int)regionTiles_, ty / (int)regionTiles_);
}

int WorldPack::findCached(uint32_t id) const {
    for (int i = 0; i < kMaxRegions; ++i)
        if (cache_[i].used && cache_[i].id == id) return i;
    return -1;
}

int WorldPack::pickEviction(uint32_t keepMap, uint32_t keepCenterX, uint32_t keepCenterY, int radius) const {
    int best = -1;
    uint32_t oldest = std::numeric_limits<uint32_t>::max();
    for (int i = 0; i < kMaxRegions; ++i) {
        if (!cache_[i].used) continue;
        const RegionInfo* r = nullptr;
        for (const RegionInfo& ri : regions_) if (ri.id == cache_[i].id) { r = &ri; break; }
        if (r && r->mapId == keepMap) {
            const uint32_t rx = r->id % 65536u / 256, ry = r->id % 256;
            const int cx = (int)keepCenterX, cy = (int)keepCenterY;
            const int dx = (int)rx - cx, dy = (int)ry - cy;
            if (dx >= -radius && dx <= radius && dy >= -radius && dy <= radius) continue;  // keep the wanted ring
        }
        if (cache_[i].lastUse < oldest) { oldest = cache_[i].lastUse; best = i; }
    }
    return best;
}

bool WorldPack::readRegionBlock(const RegionInfo& region, std::vector<Spawn>& out, std::string& err) {
    const auto t0 = std::chrono::steady_clock::now();
    Bytes stored;
    if (!readAt(file_, spwnOffset_ + region.bodyOffset, region.bodySize, stored)) {
        err = "region read failed";
        return false;
    }
    stats_.readBytes += stored.size();
    Bytes body;
    if (region.codec == 0) body.swap(stored);
    else if (!zlibInflate(stored.data(), stored.size(), body, 0, kWorldDataMaxBytes)) {
        err = "region inflate failed";
        return false;
    }
    if (body.size() < 4) { err = "region block is short"; return false; }
    const uint32_t n = (uint32_t)body[0] | ((uint32_t)body[1] << 8) |
                       ((uint32_t)body[2] << 16) | ((uint32_t)body[3] << 24);
    if (n != region.spawnCount || body.size() != 4 + (size_t)n * 32) {
        err = "region block size mismatch";
        return false;
    }
    out.clear();
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t* p = body.data() + 4 + (size_t)i * 32;
        Spawn s;
        auto u32 = [](const uint8_t* q) {
            return (uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
        };
        auto f32 = [](const uint8_t* q) {
            union { uint32_t u; float f; } v; v.u = (uint32_t)q[0] | ((uint32_t)q[1] << 8) |
                                                            ((uint32_t)q[2] << 16) | ((uint32_t)q[3] << 24);
            return v.f;
        };
        s.guid = u32(p);
        s.entry = u32(p + 4);
        s.x = f32(p + 8); s.y = f32(p + 12); s.z = f32(p + 16); s.o = f32(p + 20);
        s.respawnMs = u32(p + 24);
        s.elite = p[28];
        out.push_back(s);
    }
    const auto t1 = std::chrono::steady_clock::now();
    const uint32_t us = (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    stats_.lastReadUs = us;
    stats_.maxReadUs = std::max(stats_.maxReadUs, us);
    stats_.totalReadUs += us;
    ++stats_.regionLoads;
    return true;
}

bool WorldPack::loadRegion(uint32_t id, std::string& err) {
    if (findCached(id) >= 0) return true;
    const RegionInfo* region = nullptr;
    for (const RegionInfo& r : regions_) if (r.id == id) { region = &r; break; }
    if (!region) { err = "region is not in the pack"; return false; }
    int slot = -1;
    for (int i = 0; i < kMaxRegions; ++i) if (!cache_[i].used) { slot = i; break; }
    if (slot < 0) {
        slot = pickEviction(region->mapId, 0, 0, -1);
        if (slot < 0) slot = 0;
        stats_.evictions += cache_[slot].used ? 1 : 0;
        cache_[slot] = Cached();
    }
    cache_[slot].used = true;
    cache_[slot].id = id;
    cache_[slot].mapId = region->mapId;
    cache_[slot].lastUse = ++clock_;
    if (!readRegionBlock(*region, cache_[slot].spawns, err)) {
        cache_[slot] = Cached();
        return false;
    }
    refreshResidentStats();
    return true;
}

bool WorldPack::ensureAround(uint32_t mapId, float x, float y, int radiusRegions, std::string& err) {
    if (radiusRegions < 0) radiusRegions = 0;
    const int tx = std::max(0, std::min(63, (int)std::floor(32.0f - y / 533.3333f)));
    const int ty = std::max(0, std::min(63, (int)std::floor(32.0f - x / 533.3333f)));
    const int cx = tx / (int)regionTiles_, cy = ty / (int)regionTiles_;
    for (int dy = -radiusRegions; dy <= radiusRegions; ++dy) {
        for (int dx = -radiusRegions; dx <= radiusRegions; ++dx) {
            const RegionInfo* r = regionAt(mapId, cx + dx, cy + dy);
            if (!r) continue;
            if (findCached(r->id) >= 0) { cache_[findCached(r->id)].lastUse = ++clock_; continue; }
            int slot = -1;
            for (int i = 0; i < kMaxRegions; ++i) if (!cache_[i].used) { slot = i; break; }
            if (slot < 0) {
                slot = pickEviction(mapId, (uint32_t)cx, (uint32_t)cy, radiusRegions);
                if (slot < 0) slot = 0;
                stats_.evictions += cache_[slot].used ? 1 : 0;
                cache_[slot] = Cached();
            }
            cache_[slot].used = true;
            cache_[slot].id = r->id;
            cache_[slot].mapId = mapId;
            cache_[slot].lastUse = ++clock_;
            if (!readRegionBlock(*r, cache_[slot].spawns, err)) {
                cache_[slot] = Cached();
                return false;
            }
        }
    }
    refreshResidentStats();
    return true;
}

void WorldPack::collectSpawns(uint32_t mapId, std::vector<Spawn>& out) const {
    out.clear();
    for (const Cached& c : cache_)
        if (c.used && c.mapId == mapId) out.insert(out.end(), c.spawns.begin(), c.spawns.end());
}

void WorldPack::evictFar(float x, float y, float maxDistance) {
    for (Cached& c : cache_) {
        if (!c.used) continue;
        const RegionInfo* r = nullptr;
        for (const RegionInfo& ri : regions_) if (ri.id == c.id) { r = &ri; break; }
        if (!r) { c = Cached(); continue; }
        const float dx = std::max(std::max(r->minX - x, 0.0f), x - r->maxX);
        const float dy = std::max(std::max(r->minY - y, 0.0f), y - r->maxY);
        if (std::sqrt(dx * dx + dy * dy) > maxDistance) {
            ++stats_.evictions;
            c = Cached();
        }
    }
    refreshResidentStats();
}

void WorldPack::refreshResidentStats() {
    uint32_t regions = 0, spawns = 0, bytes = 0;
    for (const Cached& c : cache_) {
        if (!c.used) continue;
        ++regions;
        spawns += (uint32_t)c.spawns.size();
        bytes += (uint32_t)(c.spawns.capacity() * sizeof(Spawn));
    }
    stats_.residentRegions = regions;
    stats_.residentSpawns = spawns;
    stats_.residentBytes = bytes;
}

size_t WorldPack::residentBytes() const {
    size_t bytes = sizeof(*this);
    for (const Cached& c : cache_) bytes += c.spawns.capacity() * sizeof(Spawn);
    return bytes;
}

}  // namespace offline
}  // namespace w3n
