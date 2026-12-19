// party_formation.hpp — dynamic, role-aware party formation slots.
//
// The slot is a *suggestion*: HumanMovementController turns it into a move order. The variation
// is deterministic per companion (index + slow time phase), so a replay produces identical
// positions while the four companions still look like four people instead of a rigid grid.
#pragma once

#include <cstdint>

namespace w3n {
namespace offline {

class World;
struct Entity;

struct FormationPoint {
    float x = 0, y = 0;
    float arrive = 0.35f;      // arrival radius for World::moveEntity
    float spacing = 1.4f;      // minimum distance to another ally
    bool ranged = false;
};

// Role/class slot around the player, with bounded per-character variation and a simple
// ally-avoidance push. 'nowMs' only drives the slow phase (period ~7 s).
FormationPoint partyFormationSlot(const World& w, const Entity& bot, uint32_t nowMs);

// Distance the party should keep from its current combat target (yards).
float formationCombatDistance(const World& w, const Entity& bot);

}  // namespace offline
}  // namespace w3n
