// companion_memory.cpp — journaled memory archive with tail recovery and indexed retrieval.
#include "companion_memory.hpp"

#include <cstring>
#include <vector>

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kMagic = 0x4D4D3357u;   // 'W3MM'
constexpr uint16_t kVersion = 1;
constexpr uint16_t kHeaderSize = 32;
constexpr uint16_t kFlags = 0;
constexpr long kScanLimit = 1024 * 1024;   // load at most the last 1 MB of the archive

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

uint32_t fnv(const uint8_t* data, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

void encodeHeader(uint8_t h[kHeaderSize], uint32_t profileHash, uint32_t records) {
    std::memset(h, 0, kHeaderSize);
    wr32(h + 0, kMagic);
    wr16(h + 4, kVersion);
    wr16(h + 6, kHeaderSize);
    wr16(h + 8, kMemoryRecordSize);
    wr16(h + 10, kFlags);
    wr32(h + 12, profileHash);
    wr32(h + 16, records);
    wr32(h + 20, 0);
    wr32(h + 20, fnv(h, kHeaderSize));
}

bool decodeHeader(const uint8_t h[kHeaderSize], uint32_t* profileHash, uint32_t* records) {
    if (rd32(h) != kMagic || rd16(h + 4) != kVersion || rd16(h + 6) != kHeaderSize ||
        rd16(h + 8) != kMemoryRecordSize)
        return false;
    uint8_t copy[kHeaderSize];
    std::memcpy(copy, h, kHeaderSize);
    const uint32_t want = rd32(copy + 20);
    wr32(copy + 20, 0);
    if (fnv(copy, kHeaderSize) != want) {
        // A torn header update must not discard the archive: the records carry their own CRCs.
        if (profileHash) *profileHash = rd32(h + 12);
        if (records) *records = rd32(h + 16);
        return true;
    }
    if (profileHash) *profileHash = rd32(h + 12);
    if (records) *records = rd32(h + 16);
    return true;
}

void encodeRecord(const MemoryRecord& r, uint8_t out[kMemoryRecordSize]) {
    std::memset(out, 0, kMemoryRecordSize);
    wr32(out + 0, r.seq);
    wr32(out + 4, r.timeMs);
    out[8] = r.kind;
    out[9] = r.who;
    out[10] = r.importance;
    out[11] = r.participants;
    wr32(out + 12, r.tag);
    std::strncpy((char*)out + 16, r.text, kMemoryText - 1);
    wr32(out + 112, fnv(out, 112));
}

bool decodeRecord(const uint8_t in[kMemoryRecordSize], MemoryRecord* out) {
    if (rd32(in + 112) != fnv(in, 112)) return false;
    out->seq = rd32(in + 0);
    out->timeMs = rd32(in + 4);
    out->kind = in[8];
    out->who = in[9];
    out->importance = in[10];
    out->participants = in[11];
    out->tag = rd32(in + 12);
    std::memcpy(out->text, in + 16, kMemoryText);
    out->text[kMemoryText - 1] = '\0';
    return out->kind < MemoryKindCount;
}

}  // namespace

uint32_t memoryTag(const char* keywords) { return aiHash(keywords); }

bool CompanionMemory::begin(const char* savePath, uint32_t profileHash, std::string* err) {
    end();
    path_ = std::string(savePath ? savePath : "offline_profile.w3d") + ".aimem";
    lastError_.clear();
    profileHash_ = profileHash;
    records_ = recovered_ = dropped_ = 0;
    std::memset(counts_, 0, sizeof counts_);
    recentCount_ = recentHead_ = 0;

    std::FILE* f = std::fopen(path_.c_str(), "rb");
    if (!f) return createFresh(err);

    uint8_t header[kHeaderSize];
    if (std::fread(header, 1, sizeof header, f) != sizeof header) {
        std::fclose(f);
        return createFresh(err);
    }
    uint32_t storedProfile = 0, storedRecords = 0;
    if (!decodeHeader(header, &storedProfile, &storedRecords)) {
        std::fclose(f);
        const std::string corrupt = path_ + ".corrupt";
        std::remove(corrupt.c_str());
        std::rename(path_.c_str(), corrupt.c_str());
        lastError_ = "memory header invalid; archive moved to .corrupt";
        return createFresh(err);
    }
    if (storedProfile != profileHash_) {
        std::fclose(f);
        // Never mix Vanilla and Turtle archives, even if a save path was copied by hand.
        const std::string corrupt = path_ + ".corrupt";
        std::remove(corrupt.c_str());
        std::rename(path_.c_str(), corrupt.c_str());
        lastError_ = "memory archive belongs to another profile; moved to .corrupt";
        return createFresh(err);
    }

    const long fileSize = [&] {
        std::fseek(f, 0, SEEK_END);
        return std::ftell(f);
    }();
    long scanAt = kHeaderSize;
    if (fileSize > (long)kHeaderSize + kScanLimit) {
        scanAt = fileSize - kScanLimit;
        scanAt = kHeaderSize + ((scanAt - kHeaderSize) / kMemoryRecordSize) * kMemoryRecordSize;
    }
    std::fseek(f, scanAt, SEEK_SET);

    long validEnd = scanAt;
    uint32_t lastSeq = 0;
    bool damaged = false;
    uint8_t raw[kMemoryRecordSize];
    while (std::fread(raw, 1, sizeof raw, f) == sizeof raw) {
        MemoryRecord r;
        if (!decodeRecord(raw, &r) || (lastSeq && r.seq <= lastSeq)) {
            damaged = true;
            break;
        }
        lastSeq = r.seq;
        validEnd += kMemoryRecordSize;
        if (r.who < 4) ++counts_[r.kind];
        remember(r);
    }
    if (std::ftell(f) != validEnd) damaged = true;   // a partial trailing record
    std::fclose(f);

    // Older records before the scan window are still valid; count them from the header when it
    // was written cleanly, otherwise keep the conservative scanned count.
    records_ = lastSeq ? lastSeq : storedRecords;
    if (!lastSeq) records_ = storedRecords;

    if (damaged) {
        const uint32_t before = records_;
        if (compact(validEnd, lastSeq, err)) {
            recovered_ = before >= lastSeq ? before - lastSeq : 0;
        } else {
            dropped_ = before >= lastSeq ? before - lastSeq : 0;
        }
    }

    file_ = std::fopen(path_.c_str(), "rb+");
    if (!file_) {
        lastError_ = "cannot open memory archive for append";
        if (err) *err = lastError_;
        return false;
    }
    return true;
}

bool CompanionMemory::createFresh(std::string* err) {
    if (file_) std::fclose(file_);
    file_ = std::fopen(path_.c_str(), "wb+");
    if (!file_) {
        lastError_ = "cannot create memory archive";
        if (err) *err = lastError_;
        return false;
    }
    uint8_t header[kHeaderSize];
    encodeHeader(header, profileHash_, 0);
    if (std::fwrite(header, 1, sizeof header, file_) != sizeof header || std::fflush(file_) != 0) {
        std::fclose(file_);
        file_ = nullptr;
        lastError_ = "cannot write memory header";
        if (err) *err = lastError_;
        return false;
    }
    records_ = 0;
    return true;
}

bool CompanionMemory::compact(long validEnd, uint32_t records, std::string* err) {
    const std::string tmp = path_ + ".tmp";
    std::FILE* in = std::fopen(path_.c_str(), "rb");
    std::FILE* out = std::fopen(tmp.c_str(), "wb");
    if (!in || !out) {
        if (in) std::fclose(in);
        if (out) std::fclose(out);
        if (err) *err = "cannot compact memory archive";
        return false;
    }
    uint8_t header[kHeaderSize];
    encodeHeader(header, profileHash_, records);
    bool ok = std::fwrite(header, 1, sizeof header, out) == sizeof header;
    std::fseek(in, kHeaderSize, SEEK_SET);
    // Bounded load-time buffer: the copy itself never lives in RAM as one block.
    std::vector<uint8_t> buf(8192);
    long left = validEnd - kHeaderSize;
    while (ok && left > 0) {
        const size_t want = (size_t)(left < (long)buf.size() ? left : (long)buf.size());
        const size_t got = std::fread(buf.data(), 1, want, in);
        if (got != want) { ok = false; break; }
        ok = std::fwrite(buf.data(), 1, got, out) == got;
        left -= (long)got;
    }
    std::fflush(out);
    std::fclose(in);
    std::fclose(out);
    if (!ok) {
        std::remove(tmp.c_str());
        if (err) *err = "memory compaction failed";
        return false;
    }
    std::remove(path_.c_str());
    if (std::rename(tmp.c_str(), path_.c_str()) != 0) {
        if (err) *err = "memory compaction rename failed";
        return false;
    }
    return true;
}

void CompanionMemory::end() {
    if (!file_) return;
    uint8_t header[kHeaderSize];
    encodeHeader(header, profileHash_, records_);
    std::fseek(file_, 0, SEEK_SET);
    std::fwrite(header, 1, sizeof header, file_);
    std::fflush(file_);
    std::fclose(file_);
    file_ = nullptr;
}

void CompanionMemory::remember(const MemoryRecord& r) {
    recent_[recentHead_] = r;
    recentHead_ = (recentHead_ + 1) % kMemoryRecent;
    if (recentCount_ < kMemoryRecent) ++recentCount_;
}

bool CompanionMemory::append(MemoryKind kind, int who, uint8_t participants, uint32_t tag,
                             const char* text, uint8_t importance, uint32_t nowMs) {
    if (!file_ || kind >= MemoryKindCount) return false;
    MemoryRecord r;
    r.seq = ++records_;
    r.timeMs = nowMs;
    r.kind = (uint8_t)kind;
    r.who = (uint8_t)(who < 0 || who > 3 ? 255 : who);
    r.importance = importance;
    r.participants = participants;
    r.tag = tag;
    if (text) {
        std::strncpy(r.text, text, kMemoryText - 1);
        r.text[kMemoryText - 1] = '\0';
    }
    uint8_t raw[kMemoryRecordSize];
    encodeRecord(r, raw);
    std::fseek(file_, 0, SEEK_END);
    if (std::fwrite(raw, 1, sizeof raw, file_) != sizeof raw) {
        lastError_ = "memory append failed";
        --records_;
        return false;
    }
    std::fflush(file_);
    ++counts_[kind];
    remember(r);
    // Refresh the header periodically so a crash loses at most a few byte counters, not records.
    if ((records_ & 31u) == 0) {
        uint8_t header[kHeaderSize];
        encodeHeader(header, profileHash_, records_);
        const long at = std::ftell(file_);
        std::fseek(file_, 0, SEEK_SET);
        std::fwrite(header, 1, sizeof header, file_);
        std::fflush(file_);
        std::fseek(file_, at, SEEK_SET);
    }
    return true;
}

int CompanionMemory::recent(int who, MemoryRecord* out, int max) const {
    if (!out || max <= 0) return 0;
    int n = 0;
    for (int i = 1; i <= recentCount_ && n < max; ++i) {
        const int at = (recentHead_ - i + kMemoryRecent) % kMemoryRecent;
        const MemoryRecord& r = recent_[at];
        if (who >= 0 && r.who != (uint8_t)who && r.who != 255) continue;
        out[n++] = r;
    }
    return n;
}

int CompanionMemory::retrieve(int who, MemoryKind kind, uint32_t tag, int max,
                              MemoryRecord* out) const {
    if (!out || max <= 0) return 0;
    // Recent ring first (no I/O), then a bounded backward scan of the archive tail.
    int n = 0;
    for (int i = 1; i <= recentCount_ && n < max; ++i) {
        const int at = (recentHead_ - i + kMemoryRecent) % kMemoryRecent;
        const MemoryRecord& r = recent_[at];
        if (r.kind != (uint8_t)kind) continue;
        if (who >= 0 && r.who != (uint8_t)who && r.who != 255) continue;
        if (tag && r.tag != tag) continue;
        out[n++] = r;
    }
    if (n >= max || path_.empty()) return n;
    std::FILE* f = std::fopen(path_.c_str(), "rb");
    if (!f) return n;
    std::fseek(f, 0, SEEK_END);
    long at = std::ftell(f);
    int scanned = 0;
    uint8_t raw[kMemoryRecordSize];
    while (at - kMemoryRecordSize >= (long)kHeaderSize && scanned < kMemoryScanWindow && n < max) {
        at -= kMemoryRecordSize;
        ++scanned;
        std::fseek(f, at, SEEK_SET);
        if (std::fread(raw, 1, sizeof raw, f) != sizeof raw) continue;
        MemoryRecord r;
        if (!decodeRecord(raw, &r)) continue;
        if (r.kind != (uint8_t)kind) continue;
        if (who >= 0 && r.who != (uint8_t)who && r.who != 255) continue;
        if (tag && r.tag != tag) continue;
        bool duplicate = false;
        for (int i = 0; i < n; ++i) if (out[i].seq == r.seq) { duplicate = true; break; }
        if (!duplicate) out[n++] = r;
    }
    std::fclose(f);
    return n;
}

int CompanionMemory::retrieveAnyKind(int who, uint32_t tag, int max, MemoryRecord* out) const {
    if (!out || max <= 0) return 0;
    int n = retrieve(who, MemoryEpisode, tag, max, out);
    if (n < max) {
        MemoryRecord tmp[4];
        int want = max - n;
        if (want > 4) want = 4;
        const int m = retrieve(who, MemoryRelationship, tag, want, tmp);
        for (int i = 0; i < m; ++i) out[n + i] = tmp[i];
        n += m;
    }
    return n;
}

uint32_t CompanionMemory::count(MemoryKind kind) const {
    return kind < MemoryKindCount ? counts_[kind] : 0;
}

int buildMemoryContext(const CompanionMemory& mem, int who, uint32_t keywordTag, uint32_t nowMs,
                       MemoryContext* out) {
    if (!out) return 0;
    out->count = 0;
    out->tagCount = 0;
    (void)nowMs;

    MemoryRecord rec[6];
    // 1. The three most recent conversation turns for this companion.
    const int conv = mem.recent(who, rec, 3);
    for (int i = 0; i < conv && out->count < 6; ++i) {
        if (!rec[i].text[0]) continue;
        std::snprintf(out->lines[out->count], sizeof out->lines[0], "%s", rec[i].text);
        if (out->tagCount < 6) out->tags[out->tagCount++] = rec[i].tag;
        ++out->count;
    }
    // 2. The most important shared/personal episodes matching the current keyword tag.
    MemoryRecord cand[6];
    const int cn = mem.retrieveAnyKind(who, keywordTag, 6, cand);
    int order[6];
    for (int i = 0; i < cn; ++i) order[i] = i;
    // Selection sort by importance, then recency (higher sequence first).
    for (int i = 0; i < cn; ++i)
        for (int j = i + 1; j < cn; ++j) {
            const MemoryRecord& a = cand[order[i]];
            const MemoryRecord& b = cand[order[j]];
            if (b.importance > a.importance || (b.importance == a.importance && b.seq > a.seq)) {
                const int t = order[i];
                order[i] = order[j];
                order[j] = t;
            }
        }
    for (int i = 0; i < cn && i < 2 && out->count < 6; ++i) {
        const MemoryRecord& r = cand[order[i]];
        if (!r.text[0]) continue;
        std::snprintf(out->lines[out->count], sizeof out->lines[0], "Memory: %s", r.text);
        if (out->tagCount < 6) out->tags[out->tagCount++] = r.tag;
        ++out->count;
    }
    return out->count;
}

}  // namespace offline
}  // namespace w3n
