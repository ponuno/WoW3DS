// world_event.cpp — bounded event ring and the event metadata used by the AI layers.
#include "world_event.hpp"

#include <cstring>

namespace w3n {
namespace offline {

uint32_t aiHashN(const char* text, size_t n) {
    uint32_t h = 2166136261u;
    if (!text) return 0;
    for (size_t i = 0; i < n && text[i]; ++i) {
        h ^= (uint8_t)text[i];
        h *= 16777619u;
    }
    return h;
}

uint32_t aiHash(const char* text) {
    return text ? aiHashN(text, 0xFFFFFFFFu) : 0;
}

const char* aiEventName(uint8_t type) {
    switch (type) {
        case AiCombatStarted: return "combat_start";
        case AiCombatEnded: return "combat_end";
        case AiDamageDealt: return "damage_dealt";
        case AiDamageTaken: return "damage_taken";
        case AiHeal: return "heal";
        case AiRescue: return "rescue";
        case AiProtected: return "protected";
        case AiBotDied: return "bot_died";
        case AiAllyDied: return "ally_died";
        case AiPlayerDied: return "player_died";
        case AiResurrected: return "resurrect";
        case AiLoot: return "loot";
        case AiEquipped: return "equip";
        case AiQuestAccepted: return "quest_accept";
        case AiQuestCompleted: return "quest_complete";
        case AiLevelUp: return "level_up";
        case AiBossDefeated: return "boss_defeated";
        case AiPlayerChat: return "player_chat";
        case AiCommand: return "command";
        case AiCompanionSpoke: return "companion_spoke";
        case AiEmote: return "emote";
        case AiEncounterTransition: return "encounter_transition";
        case AiCompanionChanged: return "companion_changed";
        default: return "none";
    }
}

uint8_t aiEventImportance(uint8_t type) {
    switch (type) {
        case AiBossDefeated:
        case AiPlayerDied:
            return AiImportCritical;
        case AiBotDied:
        case AiAllyDied:
        case AiRescue:
        case AiQuestCompleted:
        case AiLevelUp:
        case AiCombatEnded:
        case AiEncounterTransition:
            return AiImportMajor;
        case AiCombatStarted:
        case AiHeal:
        case AiProtected:
        case AiLoot:
        case AiEquipped:
        case AiQuestAccepted:
        case AiPlayerChat:
        case AiCommand:
        case AiCompanionSpoke:
            return AiImportNormal;
        case AiDamageDealt:
        case AiDamageTaken:
        case AiEmote:
            return AiImportMinor;
        case AiCompanionChanged:
            return AiImportNormal;
        default:
            return AiImportTrivial;
    }
}

void WorldEventBus::reset() {
    head_ = 0;
    count_ = 0;
    seq_ = 0;
    published_ = 0;
    dropped_ = 0;
}

uint32_t WorldEventBus::publish(uint8_t type, uint64_t source, uint64_t target, int32_t value,
                                uint32_t data, const char* text, uint8_t importance) {
    WorldEvent e;
    e.seq = ++seq_;
    e.timeMs = time_;
    e.type = type;
    e.importance = importance == 255 ? aiEventImportance(type) : importance;
    e.profile = profile_;
    e.source = source;
    e.target = target;
    e.value = value;
    e.data = data;
    e.tag = aiHash(text);
    if (text) {
        std::strncpy(e.text, text, sizeof(e.text) - 1);
        e.text[sizeof(e.text) - 1] = '\0';
    }
    if (count_ == kAiEventQueue) {
        // Drop the oldest event; the ring size is the hard bound on AI event memory.
        head_ = (head_ + 1) % kAiEventQueue;
        --count_;
        ++dropped_;
    }
    ring_[head_] = e;
    head_ = (head_ + 1) % kAiEventQueue;
    ++count_;
    ++published_;
    return e.seq;
}

bool WorldEventBus::poll(WorldEvent& out) {
    if (count_ <= 0) return false;
    const int oldest = (head_ - count_ + kAiEventQueue) % kAiEventQueue;
    out = ring_[oldest];
    --count_;
    return true;
}

}  // namespace offline
}  // namespace w3n
