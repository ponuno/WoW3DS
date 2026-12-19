// offline_bots.hpp — the Party Director: exactly four companions (tank, healer, two damage dealers),
// their deterministic Utility AI (the "teacher" of the imitation-learning pipeline) and the legal-action
// mask that always guards the optional neural policy.
//
// The bots never write game state directly. They call the same World actions a player does
// (startAttack / tryCast / moveEntity), so threat, cooldowns, range and resources are enforced by the
// authoritative simulation in exactly one place.
#pragma once

#include <cstdint>

#include "offline_core.hpp"

namespace w3n {
namespace offline {

enum class TacticalAction : uint8_t {
    BasicAttack = 0,    // auto-attack / primary damage filler
    HighPriority = 1,   // the role's main ability (Heroic Strike, Eviscerate, Fire Blast ...)
    Defensive = 2,      // Taunt / Battle Shout / Power Word: Fortitude
    HealSupport = 3,    // a heal on the most hurt ally
    InterruptCc = 4,    // Kick an enemy cast
    Reposition = 5,     // close to the target or the formation slot
    Retreat = 6,        // break off, recover, avoid a pull
    Hold = 7,           // conserve resources / no legal action
};
constexpr int kActionCount = 8;
// 64 tactical features. Indices 0..23 are the original W3NN v1 contract and are passed verbatim
// to that model, so an installed W3NN file keeps working. Indices 24..63 are GRU-only context.
// Feature 20 is scaled by 127/3 and feature 21 by 127/11.
constexpr int kFeatureCount = 64;
constexpr int kLegacyFeatureCount = 24;
constexpr int kFeatureLayoutVersion = 2;

// The feature contract, for the trainer and the documentation:
//   0 own hp | 1 own power | 2 tank hp | 3 lowest ally hp | 4 injured allies/4
//   5 target hp | 6 target distance/40 | 7 own threat share | 8 hostiles near/5
//   9 party members in combat/4 | 10 target casting | 11 interrupt available
//   12 defensive tool available | 13 main ability available | 14 line of sight (always 1)
//   15 out of range | 16 healer attacked | 17 target on healer / low | 18 crowd control (0)
//   19 command mode/3 | 20 role/3 | 21 class/11 | 22 recent damage taken | 23 last action/7
//   24 healer hp | 25 mage hp | 26 hunter/rogue hp | 27 party alive/5
//   28 healer power | 29 target cast progress | 30 target rank/3 | 31 target max hp/2000
//   32 hostiles near the healer/5 | 33 healer incoming damage | 34 player incoming damage
//   35 player hp | 36 target-to-healer distance/40 | 37 own-to-player distance/40
//   38 mana user | 39 rage user | 40 energy user
//   41 tank role | 42 healer role | 43 dps role | 44 caster role
//   45 warrior | 46 priest | 47 mage | 48 hunter | 49 rogue | 50 other class
//   51 has heal | 52 has interrupt | 53 has taunt | 54 has buff
//   55 in combat | 56 recovering | 57 allies within 30 yd/4
//   58 enemies attacking the party/5 | 59 formation error/20 | 60 facing target
//   61 target threat on the healer share | 62 target is own victim | 63 level/60

struct TacticalFeatures {
    int8_t v[kFeatureCount] = {};
    // The legacy W3NN view. Returns the first 24 bytes, which the W3NN loader expects.
    const int8_t* legacy() const { return v; }
    void set(int i, float f01) {
        if (i < 0 || i >= kFeatureCount) return;
        if (!(f01 > 0.0f)) f01 = 0.0f;
        if (f01 > 1.0f) f01 = 1.0f;
        v[i] = (int8_t)(f01 * 127.0f + 0.5f);
    }
};

// Fill the fixed feature contract from the current world state. 'bot' must be alive.
void buildFeatures(const World& w, const Entity& bot, TacticalFeatures& out, uint32_t nowMs);

// Which of the eight categories are currently legal for this bot (bit i = TacticalAction i).
uint32_t legalActionMask(const World& w, const Entity& bot, uint32_t nowMs);

// The deterministic teacher: scores the legal actions and returns the best one.
TacticalAction utilityChoose(const World& w, const Entity& bot, uint32_t legalMask, uint32_t nowMs);

// One tactical decision + the actions it implies. Called by World::tickBot every 200 ms.
void botThink(World& w, Entity& bot, uint32_t nowMs);

// Director helpers used by the world/server: formation offsets and command mapping.
void formationSlot(const World& w, const Entity& bot, float* x, float* y);
const char* actionName(TacticalAction a);

// Role/class classification shared by the movement controller and the feature builder. A hunter
// (class 3) or any unit whose damaging spells reach beyond melee is treated as ranged even when
// its Role is the generic Dps.
bool isRangedCombatant(const World& w, const Entity& bot);
float preferredCombatRange(const World& w, const Entity& bot);

}  // namespace offline
}  // namespace w3n
