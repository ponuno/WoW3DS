// world_event.hpp — the shared, bounded event bus between the authoritative World and the
// companion AI subsystems (tactical memory, movement, personality, relationships, emotions,
// memory and dialogue).
//
// Rules:
//   * only the World publishes here, and only from state changes it has already applied;
//   * dialogue, personalities and language models never publish authoritative combat events;
//   * the queue is a fixed ring (no allocation); a stalled subsystem loses the oldest event
//     instead of growing memory without bound.
//
// This bus is separate from SimEvent: SimEvent is the packet stream consumed by OfflineSession
// every tick, while AiEvent is a semantic summary that the AI layers can consume at their own
// pace without disturbing the wire protocol.
#pragma once

#include <cstddef>
#include <cstdint>

namespace w3n {
namespace offline {

enum AiEventType : uint8_t {
    AiNone = 0,
    AiCombatStarted = 1,      // the party entered combat (player or companion acquired a victim)
    AiCombatEnded = 2,        // the whole party left combat
    AiDamageDealt = 3,        // a party member damaged a hostile
    AiDamageTaken = 4,        // a party member was damaged by a hostile
    AiHeal = 5,               // a party member healed an ally
    AiRescue = 6,             // a heal saved an ally below 20 % health (verified before/after)
    AiProtected = 7,          // the tank taunted a creature off the healer
    AiBotDied = 8,
    AiAllyDied = 9,
    AiPlayerDied = 10,
    AiResurrected = 11,
    AiLoot = 12,              // an item was claimed; data = item entry
    AiEquipped = 13,          // an item was equipped; data = item entry
    AiQuestAccepted = 14,
    AiQuestCompleted = 15,
    AiLevelUp = 16,
    AiBossDefeated = 17,      // a rare/elite creature died
    AiPlayerChat = 18,        // the player spoke in party chat (text is copied)
    AiCommand = 19,           // a party command was applied; value = 0 follow .. 3 retreat
    AiCompanionSpoke = 20,    // a companion emitted a chat line (text is copied)
    AiEmote = 21,             // an in-game emote was sent; data = Emotes.dbc id
    AiEncounterTransition = 22,   // major transition (death/respawn/zone style reset)
    AiCompanionChanged = 23,      // role/loadout change: reset only that companion's recurrent state
    AiTypeCount
};

// 0 = fluff, 4 = must never be lost. The memory and dialogue layers use this to decide what is
// worth storing permanently and what may be skipped under load.
enum AiImportance : uint8_t {
    AiImportTrivial = 0,
    AiImportMinor = 1,
    AiImportNormal = 2,
    AiImportMajor = 3,
    AiImportCritical = 4,
};

struct WorldEvent {
    uint32_t seq = 0;
    uint32_t timeMs = 0;
    uint8_t type = AiNone;
    uint8_t importance = AiImportNormal;
    uint16_t profile = 0;          // 0 vanilla, 1 turtle (identity guard for the AI layers)
    uint64_t source = 0;           // GUID of the acting unit (0 = the world/party as a whole)
    uint64_t target = 0;           // GUID of the affected unit (0 = none)
    int32_t value = 0;             // amount, level, command mode, ...
    uint32_t data = 0;             // item entry, spell id, emote id, ...
    uint32_t tag = 0;              // keyword hash for memory retrieval
    char text[96] = {};            // short verified line (chat or a summarised event)
};

constexpr int kAiEventQueue = 64;
constexpr int kAiEventText = 96;

// FNV-1a, shared by the memory index and the dialogue deduplicator.
uint32_t aiHash(const char* text);
uint32_t aiHashN(const char* text, size_t n);

const char* aiEventName(uint8_t type);
uint8_t aiEventImportance(uint8_t type);

class WorldEventBus {
public:
    void reset();
    void setProfile(uint16_t profile) { profile_ = profile; }
    uint16_t profile() const { return profile_; }
    void setTime(uint32_t timeMs) { time_ = timeMs; }

    // Copies the event into the ring. 'text' may be null. Returns the sequence number.
    uint32_t publish(uint8_t type, uint64_t source, uint64_t target, int32_t value = 0,
                     uint32_t data = 0, const char* text = nullptr,
                     uint8_t importance = 255);

    // Oldest event first. Returns false when the queue is empty.
    bool poll(WorldEvent& out);
    int pending() const { return count_; }
    uint32_t published() const { return published_; }
    uint32_t dropped() const { return dropped_; }
    uint32_t lastSeq() const { return seq_; }

private:
    WorldEvent ring_[kAiEventQueue];
    int head_ = 0;                 // next slot to write
    int count_ = 0;
    uint32_t seq_ = 0;
    uint32_t published_ = 0, dropped_ = 0;
    uint32_t time_ = 0;
    uint16_t profile_ = 0;
};

}  // namespace offline
}  // namespace w3n
