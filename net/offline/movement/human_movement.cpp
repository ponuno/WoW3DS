// human_movement.cpp — role movement, formation following, kiting and smooth facing.
#include "human_movement.hpp"

#include <cmath>

#include "party_formation.hpp"
#include "../offline_bots.hpp"

namespace w3n {
namespace offline {

namespace {

constexpr float kPi = 3.14159265f;

float dist2d(float ax, float ay, float bx, float by) {
    const float dx = ax - bx, dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

float wrapAngle(float a) {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

// Deterministic per-companion sign; no RNG.
int8_t signFor(int index) {
    const uint32_t h = (uint32_t)(index + 1) * 2654435761u;
    return ((h >> 24) & 1u) ? 1 : -1;
}

const Entity* findHostileOn(const World& w, uint64_t who, float range) {
    const Entity* self = w.entity(who);
    if (!self) return nullptr;
    const Entity* best = nullptr;
    float bestD = range;
    for (int i = 0; i < kMaxEntities; ++i) {
        const Entity* e = w.byIndex(i);
        if (!e || !e->used || e->objType != 3 || !e->alive()) continue;
        if (!w.hostileTowards(*self, *e)) continue;
        if (e->victim != who && w.threatOf(*e, who) <= 0) continue;
        const float d = dist2d(self->x, self->y, e->x, e->y);
        if (d <= bestD) { bestD = d; best = e; }
    }
    return best;
}

void moveAway(World& w, Entity& bot, const Entity& threat, float desired, uint32_t nowMs,
              float stopAt, int8_t sign) {
    const float dx = bot.x - threat.x, dy = bot.y - threat.y;
    const float d = std::sqrt(dx * dx + dy * dy);
    const float nx = d > 0.01f ? dx / d : 1.0f;
    const float ny = d > 0.01f ? dy / d : 0.0f;
    // A little lateral component so retreats and kites are curves, not straight lines.
    const float tx = -ny * (float)sign, ty = nx * (float)sign;
    const float x = bot.x + nx * desired + tx * desired * 0.35f;
    const float y = bot.y + ny * desired + ty * desired * 0.35f;
    w.moveEntity(bot, x, y, nowMs, stopAt);
}

}  // namespace

HumanMovementController::Runtime HumanMovementController::rt_[4];

const char* movementStateName(MovementState s) {
    switch (s) {
        case MovementState::Idle: return "idle";
        case MovementState::Follow: return "follow";
        case MovementState::Approach: return "approach";
        case MovementState::MaintainRange: return "maintain_range";
        case MovementState::Strafe: return "strafe";
        case MovementState::Kite: return "kite";
        case MovementState::Retreat: return "retreat";
        case MovementState::Regroup: return "regroup";
        case MovementState::ProtectAlly: return "protect_ally";
        default: return "?";
    }
}

void HumanMovementController::reset() {
    for (int i = 0; i < 4; ++i) {
        rt_[i] = Runtime();
        rt_[i].sign = signFor(i);
    }
}

void HumanMovementController::resetBot(int botIndex) {
    if (botIndex < 0 || botIndex >= 4) return;
    rt_[botIndex] = Runtime();
    rt_[botIndex].sign = signFor(botIndex);
}

MovementProfile HumanMovementController::profileFor(const World& w, const Entity& bot) {
    MovementProfile p;
    const uint32_t h = (uint32_t)((int)bot.botIndex + 1) * 2246822519u;
    p.reactionMs = (uint8_t)(60 + (h >> 27) % 90);              // 60..149 ms
    p.arriveBias = ((float)((h >> 19) & 7u) - 3.5f) * 0.02f;    // +/-0.07 yd
    p.orbitSign = signFor((int)bot.botIndex);
    p.preferredRange = preferredCombatRange(w, bot);
    p.followDistance = p.preferredRange;
    p.kiteDistance = p.preferredRange * 0.30f + 1.0f;
    if (bot.botRole == (uint8_t)Role::Tank) {
        p.reactionMs = (uint8_t)(40 + (h >> 27) % 50);           // the tank reacts first
        p.followDistance = 3.2f;
    } else if (bot.botRole == (uint8_t)Role::Healer) {
        p.reactionMs = (uint8_t)(90 + (h >> 27) % 80);           // the healer reads the fight
        p.followDistance = 5.0f;
    }
    return p;
}

void HumanMovementController::apply(World& w, Entity& bot, MovementState state, uint64_t targetGuid,
                                    uint32_t nowMs, bool urgent) {
    if (!bot.alive() || bot.botIndex < 0 || bot.botIndex >= 4) return;
    Runtime& rt = rt_[bot.botIndex];
    if (!rt.initialized) {
        rt.initialized = true;
        rt.sign = signFor((int)bot.botIndex);
        rt.lastX = bot.x;
        rt.lastY = bot.y;
    }
    const MovementProfile prof = profileFor(w, bot);
    const Entity* target = targetGuid ? w.entity(targetGuid) : nullptr;
    if (!urgent && rt.state == state && rt.target == targetGuid && nowMs < rt.nextDecisionMs) return;
    rt.state = state;
    rt.target = targetGuid;
    rt.nextDecisionMs = nowMs + prof.reactionMs;

    // Stuck detection: if the last order made no progress, offset the destination sideways
    // instead of repeating it forever.
    const float progress = dist2d(bot.x, bot.y, rt.lastX, rt.lastY);
    if (bot.moving && progress < 0.12f) {
        if (rt.stuck < 255) ++rt.stuck;
    } else if (progress > 0.4f) {
        rt.stuck = 0;
    }
    rt.lastX = bot.x;
    rt.lastY = bot.y;
    const float detour = rt.stuck >= 2 ? 2.0f * (float)rt.sign : 0.0f;

    const float arrive = std::max(0.18f, prof.arriveBias + (state == MovementState::Follow ? 0.30f : 0.25f));

    switch (state) {
        case MovementState::Idle: {
            bot.moving = false;
            rt.faceGuid = targetGuid;
            break;
        }
        case MovementState::Follow:
        case MovementState::Regroup: {
            const FormationPoint slot = partyFormationSlot(w, bot, nowMs);
            float x = slot.x, y = slot.y;
            if (state == MovementState::Regroup) {
                // Regrouping is urgent: cut straight to the slot when far behind.
                const float d = dist2d(bot.x, bot.y, x, y);
                if (d > 22.0f) { x = slot.x; y = slot.y; }
            }
            if (detour != 0.0f) { x += detour; y -= detour * 0.4f; }
            const float d = dist2d(bot.x, bot.y, x, y);
            const float threshold = state == MovementState::Regroup ? 1.15f : 2.4f;
            if (d > threshold || (bot.moving && d > arrive * 1.5f)) w.moveEntity(bot, x, y, nowMs, arrive);
            else bot.moving = false;
            rt.faceGuid = targetGuid;
            break;
        }
        case MovementState::Approach: {
            if (!target) { apply(w, bot, MovementState::Follow, 0, nowMs, urgent); return; }
            const bool ranged = isRangedCombatant(w, bot);
            const float d = dist2d(bot.x, bot.y, target->x, target->y);
            const float want = formationCombatDistance(w, bot);
            const float margin = ranged ? 1.0f : 0.0f;
            if (d > want + margin) {
                w.moveEntity(bot, target->x, target->y, nowMs,
                             std::max(2.6f, want - (ranged ? 0.6f : 0.4f)));
            } else {
                bot.moving = false;
            }
            rt.faceGuid = target->guid;
            break;
        }
        case MovementState::MaintainRange:
        case MovementState::Strafe: {
            if (!target) { apply(w, bot, MovementState::Follow, 0, nowMs, urgent); return; }
            rt.faceGuid = target->guid;
            const bool ranged = isRangedCombatant(w, bot);
            const float want = formationCombatDistance(w, bot);
            const float d = dist2d(bot.x, bot.y, target->x, target->y);
            if (d > want + 4.0f) {
                w.moveEntity(bot, target->x, target->y, nowMs, std::max(2.6f, want - 0.5f));
                break;
            }
            if (ranged && d < want - prof.kiteDistance) {
                moveAway(w, bot, *target, (want - d) + 0.8f, nowMs, 0.35f, prof.orbitSign);
                break;
            }
            if (!ranged) {
                // Melee stays inside swing reach; walking around the target would break the
                // swing timer. It only shifts a lane when the target moved far.
                bot.moving = false;
                break;
            }
            // Ranged strafe: orbit at the edge of the preferred range. The direction flips every
            // ~3.8 s so the pattern is readable but not a treadmill.
            if (nowMs - rt.strafeFlipMs > 3800) {
                rt.strafeFlipMs = nowMs;
                rt.sign = (int8_t)-rt.sign;
            }
            const float angle = std::atan2(bot.y - target->y, bot.x - target->x) +
                                (float)rt.sign * 0.42f;
            const float x = target->x + std::cos(angle) * want;
            const float y = target->y + std::sin(angle) * want;
            if (detour != 0.0f) { /* the orbit already changes the path */ }
            w.moveEntity(bot, x, y, nowMs, 0.45f);
            break;
        }
        case MovementState::Kite: {
            if (!target) { apply(w, bot, MovementState::Follow, 0, nowMs, urgent); return; }
            rt.faceGuid = target->guid;
            const float want = formationCombatDistance(w, bot);
            const float d = dist2d(bot.x, bot.y, target->x, target->y);
            if (d < want + 2.0f) {
                moveAway(w, bot, *target, std::min(6.0f, (want + 2.0f) - d + 1.0f), nowMs, 0.5f,
                         (int8_t)-prof.orbitSign);
            } else {
                bot.moving = false;
            }
            break;
        }
        case MovementState::Retreat: {
            const Entity* threat = findHostileOn(w, bot.guid, 30.0f);
            const Entity* player = w.player();
            if (threat) {
                // Fall back toward the player, not into another pack: the destination is the
                // player's position offset away from the threat.
                float bx = bot.x, by = bot.y;
                if (player) { bx = player->x; by = player->y; }
                const float dx = bx - threat->x, dy = by - threat->y;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float nx = d > 0.01f ? dx / d : 1.0f;
                const float ny = d > 0.01f ? dy / d : 0.0f;
                w.moveEntity(bot, bx + nx * 2.0f, by + ny * 2.0f, nowMs, 0.5f);
            } else if (player) {
                w.moveEntity(bot, player->x, player->y, nowMs, 1.6f);
            }
            rt.faceGuid = threat ? threat->guid : 0;
            break;
        }
        case MovementState::ProtectAlly: {
            const Entity* healer = w.bot(1);
            const Entity* threat = healer ? findHostileOn(w, healer->guid, 30.0f) : nullptr;
            if (healer && threat) {
                // Stand between the healer and the attacker.
                const float dx = threat->x - healer->x, dy = threat->y - healer->y;
                const float d = std::sqrt(dx * dx + dy * dy);
                const float k = d > 0.01f ? std::min(2.2f, d * 0.5f) / d : 0.0f;
                w.moveEntity(bot, healer->x + dx * k, healer->y + dy * k, nowMs, 0.6f);
                rt.faceGuid = threat->guid;
            } else if (healer) {
                w.moveEntity(bot, healer->x, healer->y, nowMs, 1.8f);
                rt.faceGuid = healer->guid;
            } else {
                apply(w, bot, MovementState::Follow, 0, nowMs, urgent);
            }
            break;
        }
        default:
            break;
    }
}

void HumanMovementController::tick(World& w, Entity& bot, uint32_t nowMs) {
    if (bot.botIndex < 0 || bot.botIndex >= 4) return;
    Runtime& rt = rt_[bot.botIndex];
    if (!rt.initialized) return;

    // Smooth facing while standing still: up to ~4 rad/s, so a companion turns like a unit
    // instead of snapping to its target.
    if (!bot.moving && rt.faceGuid) {
        const Entity* f = w.entity(rt.faceGuid);
        if (f && f->alive()) {
            const float want = std::atan2(f->y - bot.y, f->x - bot.x);
            const float diff = wrapAngle(want - bot.o);
            const float maxStep = 0.20f;   // 50 ms tick
            if (diff > maxStep) bot.o += maxStep;
            else if (diff < -maxStep) bot.o -= maxStep;
            else bot.o = want;
        } else {
            rt.faceGuid = 0;
        }
    }

    // Stuck watchdog: a target that stays unreachable for ~1.2 s gets a lateral detour on the
    // next decision (see apply).
    if (bot.moving) {
        if (nowMs - rt.lastProgressMs > 600) {
            const float moved = dist2d(bot.x, bot.y, rt.lastX, rt.lastY);
            if (moved < 0.15f && rt.stuck < 255) ++rt.stuck;
            rt.lastX = bot.x;
            rt.lastY = bot.y;
            rt.lastProgressMs = nowMs;
        }
    } else {
        rt.lastX = bot.x;
        rt.lastY = bot.y;
        rt.lastProgressMs = nowMs;
    }
}

MovementState HumanMovementController::stateOf(int botIndex) {
    return (botIndex >= 0 && botIndex < 4) ? rt_[botIndex].state : MovementState::Idle;
}

const char* HumanMovementController::stateName(int botIndex) {
    return movementStateName(stateOf(botIndex));
}

uint32_t HumanMovementController::stuckCount(int botIndex) {
    return (botIndex >= 0 && botIndex < 4) ? rt_[botIndex].stuck : 0;
}

}  // namespace offline
}  // namespace w3n
