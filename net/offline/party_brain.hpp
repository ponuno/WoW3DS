// party_brain.hpp - P7.2 deterministic command understanding, grounded replies and memory.
//
// The neural model never executes commands. `PartyBrain::parse` maps English to a fixed
// intent, `execute` validates and runs it through the authoritative World API, and only the
// flavour line is generated (with a deterministic template fallback).
#pragma once

#include <cstdint>
#include <string>

namespace w3n {
namespace offline {

class World;
class PartyLanguage;

enum class PartyIntent : uint8_t {
    Unknown = 0, Follow, Stay, Assist, Focus, Tank, HealMe, HoldDps, Release, Regroup,
    Prepare, Passive, Defensive, Aggressive, Retreat,
    GiveJunk, GiveItem, TakeItem, EquipItem, UnequipItem,
    AutoOn, AutoOff, AutoToggle, RoleTank, RoleHealer, RoleDps, RoleCaster, RoleNext,
    LootManual, LootSmart, LootAutonomous, LootRate, LootRareOn, LootRareOff,
    StatusMana, StatusHealth, StatusGear, StatusBag, Items, ExplainAttack, Ready,
    Mode, Moon,
    Greet, Thanks, Joke, Chat,
};

struct PartyParse {
    PartyIntent intent = PartyIntent::Unknown;
    int who = -1;                 // -1 = the whole party, 0..3 = companion
    uint32_t number = 0;          // loot rate
    std::string item;             // item name / "junk"
    uint32_t target = 0;          // resolved guid (0 = none)
    float confidence = 0.0f;
    bool ambiguous = false;
};

class PartyBrain {
public:
    void attach(PartyLanguage* lang) { lang_ = lang; }
    void reset();

    // Text -> intent/entities. Pure and deterministic.
    PartyParse parse(const std::string& text, const World& w) const;

    // Full turn: parse, validate, execute, then answer. Returns the speaking companion
    // (-1 = the whole party) and fills `reply` with the line to emit.
    int handle(World& w, const std::string& text, uint32_t nowMs, std::string* reply);

    // Event dialogue (loot, level-up, wipe). Rate limited and deduplicated per companion.
    bool eventLine(World& w, int who, const std::string& intent, uint32_t nowMs, std::string* reply);

    struct Turn { std::string player, bot; uint32_t ms = 0; };
    struct Memory {
        Turn turns[8];
        int count = 0, head = 0;
        std::string lastReply;
        uint32_t lastReplyMs = 0;
        uint32_t relationship = 0;   // small counter: shared fights / thanks
    };
    const Memory& memory(int who) const { return mem_[who < 0 || who >= 4 ? 0 : who]; }
    // Session-persistent sidecar: last exchange + relationship per companion. Times are not
    // serialized; a restored turn is used once as context in the next conversation.
    std::string serialize() const;
    void deserialize(const std::string& blob);

private:
    bool execute(World& w, const PartyParse& p, uint32_t nowMs, std::string* out, bool* acted);
    std::string generate(World& w, int who, const std::string& text, uint32_t nowMs, const char* scenario);
    std::string fill(const std::string& tmpl, const World& w, int who, const PartyParse& p) const;
    void remember(int who, const std::string& player, const std::string& bot, uint32_t nowMs);
    const char* personality(int who) const;
    const char* className(int who) const;
    int resolveWho(const std::string& text) const;

    PartyLanguage* lang_ = nullptr;
    Memory mem_[4];
    uint32_t eventCd_[4] = {0, 0, 0, 0};
    std::string lastEvent_[4];
};

}  // namespace offline
}  // namespace w3n
