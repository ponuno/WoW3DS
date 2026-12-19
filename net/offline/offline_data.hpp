// offline_data.hpp — loader for the versioned, indexable .w3do offline world pack.
//
// The pack is produced on the PC by tools/offline_data/export_offline_data.py (see
// docs/OFFLINE_DATA_FORMAT.md). It holds only immutable, server-authoritative data: creature
// templates, spawns, loot, items, a small spell subset, quests, faction hostility and the four
// PartyBot templates. Mutable progression lives in the save file (offline_save.hpp).
//
// The loader is defensive: every count is bounded, the section table is validated, strings are
// length-capped and the total unpacked size is limited, so a corrupt SD-card file cannot make the
// 3DS allocate or read out of bounds.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "offline_core.hpp"

namespace w3n {
namespace offline {

constexpr uint32_t kWorldDataMaxBytes = 64u << 20;   // v2 whole-file cap; v3 regions are read in slices
constexpr uint16_t kWorldDataVersion = 3;

// Loads 'path'. On failure returns false and fills 'err'; 'out' is left empty.
// v1/v2 packs are read whole (legacy). v3 packs load only the global catalogs + region index and
// leave the spawn blocks on the SD card through WorldPack.
bool loadWorldData(const char* path, WorldData& out, std::string& err);
bool loadWorldDataBuffer(const uint8_t* data, size_t size, WorldData& out, std::string& err);

// Parse one v3 global section body. Exposed for WorldPack; v3 uses the v2 body layouts.
bool parseWorldSection(uint32_t tag, const uint8_t* data, size_t size, WorldData& out, std::string& err);
bool parseRegionIndex(const uint8_t* data, size_t size, uint32_t spwnSize, WorldData& out, std::string& err);

// A built-in fallback used by tests and by `Offline` when no pack is on the SD card yet: the same
// data the sample exporter writes, in C++. It keeps M1..M5 playable without a PC conversion.
bool buildSampleWorldData(WorldData& out);

// Streaming reader for a W3DO v3 pack. It owns the file handle and a bounded LRU region cache.
class WorldPack {
public:
    struct Stats {
        uint64_t globalBytes = 0, indexBytes = 0, readBytes = 0;
        uint32_t regionLoads = 0, evictions = 0, residentRegions = 0, residentSpawns = 0;
        uint32_t residentBytes = 0, lastReadUs = 0, maxReadUs = 0;
        uint64_t totalReadUs = 0;
        uint32_t regionsInPack = 0, regionTiles = 0;
        uint32_t openUs = 0;
    };

    ~WorldPack();
    bool open(const char* path, WorldData& out, std::string& err);
    bool loadRegion(uint32_t id, std::string& err);
    bool ensureAround(uint32_t mapId, float x, float y, int radiusRegions, std::string& err);
    void collectSpawns(uint32_t mapId, std::vector<Spawn>& out) const;
    const RegionInfo* regionForPoint(uint32_t mapId, float x, float y) const;
    const RegionInfo* regionAt(uint32_t mapId, int rx, int ry) const;
    void evictFar(float x, float y, float maxDistance);
    const Stats& stats() const { return stats_; }
    size_t residentBytes() const;
    bool opened() const { return file_ != nullptr; }

private:
    struct Cached {
        uint32_t id = 0;
        uint32_t mapId = 0;
        uint32_t lastUse = 0;
        std::vector<Spawn> spawns;
        bool used = false;
    };
    static constexpr int kMaxRegions = 16;
    bool readRegionBlock(const RegionInfo& region, std::vector<Spawn>& out, std::string& err);
    int findCached(uint32_t id) const;
    int pickEviction(uint32_t keepMap, uint32_t keepCenterX, uint32_t keepCenterY, int radius) const;
    void refreshResidentStats();

    FILE* file_ = nullptr;
    uint32_t mapId_ = 0, regionTiles_ = 0;
    uint32_t spwnOffset_ = 0, spwnSize_ = 0;
    std::vector<RegionInfo> regions_;
    std::vector<uint8_t> readBuf_;
    Cached cache_[kMaxRegions];
    uint32_t clock_ = 0;
    Stats stats_;
};

}  // namespace offline
}  // namespace w3n
