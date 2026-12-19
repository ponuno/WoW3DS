// companion_memory.hpp — four persistent memory categories on the SD card.
//
//   * Conversation  — every player/companion turn;
//   * Episode       — bosses, deaths, rescues, quests, levels, discoveries;
//   * Relationship  — the verified interaction that changed a relationship;
//   * Preference    — long-term habits (e.g. a companion that keeps saving the healer).
//
// The archive is append-only and lives on SD. RAM holds only a bounded recent ring and a compact
// index built by scanning the tail of the file, so the archive can grow far beyond the 32 MB AI
// budget. Each record carries its own checksum; a power loss can only damage the last record,
// which is detected and dropped on the next load (the file is then compacted atomically).
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "../events/world_event.hpp"

namespace w3n {
namespace offline {

enum MemoryKind : uint8_t {
    MemoryConversation = 0,
    MemoryEpisode = 1,
    MemoryRelationship = 2,
    MemoryPreference = 3,
    MemoryKindCount
};

constexpr int kMemoryText = 96;
constexpr int kMemoryRecordSize = 128;
constexpr int kMemoryRecent = 64;
constexpr int kMemoryScanWindow = 256;   // records inspected by indexed retrieval

struct MemoryRecord {
    uint32_t seq = 0;
    uint32_t timeMs = 0;
    uint8_t kind = MemoryConversation;
    uint8_t who = 0;              // 0..3 companion, 255 = party
    uint8_t importance = 0;
    uint8_t participants = 0;     // bit 0 player, bits 1..4 companions
    uint32_t tag = 0;
    char text[kMemoryText] = {};
};

class CompanionMemory {
public:
    bool begin(const char* savePath, uint32_t profileHash, std::string* err = nullptr);
    void end();                    // flush and close
    bool active() const { return file_ != nullptr; }

    bool append(MemoryKind kind, int who, uint8_t participants, uint32_t tag, const char* text,
                uint8_t importance, uint32_t nowMs);

    // Newest first. `who` = -1 for the whole party.
    int recent(int who, MemoryRecord* out, int max) const;
    // Indexed scan of the tail: kind + who + tag. Tag 0 matches any tag.
    int retrieve(int who, MemoryKind kind, uint32_t tag, int max, MemoryRecord* out) const;
    int retrieveAnyKind(int who, uint32_t tag, int max, MemoryRecord* out) const;

    uint32_t records() const { return records_; }
    uint32_t count(MemoryKind kind) const;
    uint32_t recoveredRecords() const { return recovered_; }
    uint32_t droppedRecords() const { return dropped_; }
    uint32_t profileHash() const { return profileHash_; }
    const std::string& lastError() const { return lastError_; }
    const std::string& path() const { return path_; }

private:
    bool createFresh(std::string* err);
    bool compact(long validEnd, uint32_t records, std::string* err);
    void remember(const MemoryRecord& r);

    std::FILE* file_ = nullptr;
    std::string path_, lastError_;
    uint32_t profileHash_ = 0;
    uint32_t records_ = 0, recovered_ = 0, dropped_ = 0;
    uint32_t counts_[MemoryKindCount] = {};
    MemoryRecord recent_[kMemoryRecent];
    int recentCount_ = 0, recentHead_ = 0;   // head = next write slot, newest at head-1
};

// One compact context block for the conversational layer. Fixed buffers: no allocation per turn.
struct MemoryContext {
    char lines[6][112];
    int count = 0;
    uint32_t tags[6] = {};
    int tagCount = 0;
};

// Recent conversation + the most important episodes + one relationship memory. Returns the number
// of lines (bounded by 6).
int buildMemoryContext(const CompanionMemory& mem, int who, uint32_t keywordTag, uint32_t nowMs,
                       MemoryContext* out);

// Deterministic keyword hash used as the compact memory index tag.
uint32_t memoryTag(const char* keywords);

}  // namespace offline
}  // namespace w3n
