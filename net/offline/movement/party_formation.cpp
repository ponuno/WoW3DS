// party_formation.cpp — deterministic role slots, bounded variation and ally avoidance.
#include "party_formation.hpp"

#include <cmath>

#include "../offline_bots.hpp"

namespace w3n {
namespace offline {

namespace {

float dist2d(float ax, float ay, float bx, float by) {
    const float dx = ax - bx, dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

// A deterministic, slow per-companion phase. No RNG, no wall clock: the same simulation time
// always yields the same offset, which keeps the PC acceptance test reproducible.
float slowPhase(int botIndex, uint32_t nowMs, float periodMs) {
    return std::sin(6.2831853f * (float)nowMs / periodMs + (float)botIndex * 1.7f);
}

}  // namespace

FormationPoint partyFormationSlot(const World& w, const Entity& bot, uint32_t nowMs) {
    FormationPoint p;
    const Entity* player = w.player();
    if (!player) {
        p.x = bot.x;
        p.y = bot.y;
        p.arrive = 0.2f;
        p.ranged = isRangedCombatant(w, bot);
        return p;
    }

    // Base slots behind the player, in the player's facing frame.
    float back = 5.0f, side = 0.0f;
    if (bot.botRole == (uint8_t)Role::Tank) {
        back = -2.6f;               // slightly ahead: the frontline
        side = 0.0f;
        p.spacing = 1.8f;
    } else if (bot.botRole == (uint8_t)Role::Healer) {
        back = 7.0f;
        side = 2.0f;
        p.spacing = 1.6f;
    } else if (isRangedCombatant(w, bot)) {
        back = 6.2f;
        side = bot.botIndex == 2 ? -3.0f : 3.0f;
        p.spacing = 1.5f;
    } else {
        back = 4.2f;
        side = bot.botIndex == 2 ? -2.2f : 2.2f;
        p.spacing = 1.3f;
    }
    p.ranged = isRangedCombatant(w, bot);

    // Bounded variation: +/-0.55 yd laterally for ranged, +/-0.35 for melee. The tank moves the
    // least because the party reads its position as the pull line.
    const float amp = bot.botRole == (uint8_t)Role::Tank ? 0.18f : (p.ranged ? 0.55f : 0.35f);
    side += slowPhase((int)bot.botIndex, nowMs, 7100.0f) * amp;
    back += slowPhase((int)bot.botIndex + 2, nowMs, 9300.0f) * amp * 0.45f;

    const float c = std::cos(player->o), s = std::sin(player->o);
    float x = player->x - c * back - s * side;
    float y = player->y - s * back + c * side;

    // Ally avoidance: push the slot away from any other companion already standing there. One
    // pass is enough at party scale and keeps the result deterministic.
    for (int i = 0; i < kMaxParty; ++i) {
        const Entity* other = w.bot(i);
        if (!other || other == &bot || !other->alive()) continue;
        const float d = dist2d(x, y, other->x, other->y);
        if (d < p.spacing && d > 0.01f) {
            const float push = (p.spacing - d) * 0.5f;
            x += (x - other->x) / d * push;
            y += (y - other->y) / d * push;
        } else if (d <= 0.01f) {
            x += 0.7f;
            y -= 0.7f;
        }
    }
    p.x = x;
    p.y = y;
    p.arrive = 0.35f;
    return p;
}

float formationCombatDistance(const World& w, const Entity& bot) {
    if (!isRangedCombatant(w, bot)) return 4.2f;   // the legacy melee approach threshold
    const float preferred = preferredCombatRange(w, bot);
    // Stay a little inside the spell's reach so a target step does not break the cast.
    return preferred > 6.0f ? preferred - 2.0f : 6.0f;
}

}  // namespace offline
}  // namespace w3n
