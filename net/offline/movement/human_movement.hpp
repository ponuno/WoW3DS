// human_movement.hpp — HumanMovementController: the bridge between high-level tactical intent
// and physical movement.
//
// The GRU/Utility AI chooses *what* to do (attack, heal, reposition, retreat). This controller
// chooses *where to stand* and *how to get there*: role distances, formation, strafing, kiting,
// safe regrouping and smooth facing. It only calls World::moveEntity, so the authoritative
// simulation still owns position, terrain and movement speed.
//
// There is no random jitter. Variation is a deterministic function of the companion index and
// the simulation clock, which keeps tests reproducible and replays identical.
#pragma once

#include <cstdint>

namespace w3n {
namespace offline {

class World;
struct Entity;

enum class MovementState : uint8_t {
    Idle = 0,
    Follow,
    Approach,
    MaintainRange,
    Strafe,
    Kite,
    Retreat,
    Regroup,
    ProtectAlly,
    Count
};

const char* movementStateName(MovementState s);

struct MovementProfile {
    uint8_t reactionMs = 90;      // extra per-companion decision latency (deterministic)
    float followDistance = 4.0f;
    float preferredRange = 3.6f;
    float kiteDistance = 1.4f;    // how far below preferred range triggers a kite
    float arriveBias = 0.0f;      // small deterministic stop-radius variation
    int8_t orbitSign = 1;         // strafing direction
};

// Per-companion state is bounded (four entries), reset by a session start/profile switch.
class HumanMovementController {
public:
    static void reset();
    static void resetBot(int botIndex);

    // Apply one high-level intent. 'target' is a GUID (0 = none). Safe to call at 5 Hz.
    static void apply(World& w, Entity& bot, MovementState state, uint64_t target, uint32_t nowMs,
                      bool urgent = false);

    // Called every simulation step (50 ms) by World::tickBot: smooth facing, stuck detection.
    static void tick(World& w, Entity& bot, uint32_t nowMs);

    static MovementProfile profileFor(const World& w, const Entity& bot);
    static MovementState stateOf(int botIndex);
    static const char* stateName(int botIndex);
    static uint32_t stuckCount(int botIndex);

private:
    struct Runtime {
        MovementState state = MovementState::Idle;
        uint64_t target = 0;
        uint64_t faceGuid = 0;
        uint32_t nextDecisionMs = 0;
        uint32_t lastProgressMs = 0;
        uint32_t strafeFlipMs = 0;
        float lastX = 0, lastY = 0;
        uint8_t stuck = 0;
        int8_t sign = 1;
        bool initialized = false;
    };
    static Runtime rt_[4];
};

}  // namespace offline
}  // namespace w3n
