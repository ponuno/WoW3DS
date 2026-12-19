// offline_bots.cpp — Party Director + deterministic Utility AI (teacher) + neural policy arbitration.
#include "offline_bots.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "offline_nn.hpp"
#include "tactical_gru.hpp"
#include "movement/human_movement.hpp"
#include "movement/party_formation.hpp"

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kDecisionMs = 200;      // 5 tactical decisions per second per bot
constexpr float kPi = 3.14159265f;

const Entity* botAt(const World& w, int i) { return w.companionInParty(i) ? w.bot(i) : nullptr; }
const Entity* tankOf(const World& w) { return w.companionInParty(0) ? w.bot(0) : nullptr; }
const Entity* healerOf(const World& w) { return w.companionInParty(1) ? w.bot(1) : nullptr; }

float dist2d(float ax, float ay, float bx, float by) {
    const float dx = ax - bx, dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

int classOf(const World& w, const Entity& bot) {
    const WorldData* d = w.data();
    if (!d || bot.botIndex < 0 || bot.botIndex >= kMaxParty) return 1;
    return d->bots[(size_t)bot.botIndex].cls;
}

const SpellDef* defOf(const World& w, uint32_t id) {
    return w.data() ? w.data()->spell(id) : nullptr;
}

bool knows(const Entity& e, uint32_t id) {
    for (uint8_t i = 0; i < e.spellCount; ++i)
        if (e.spells[i] == id) return true;
    return false;
}

bool canUse(const World& w, const Entity& bot, const SpellDef& s, const Entity* target, uint32_t nowMs) {
    if (!knows(bot, s.id)) return false;
    if (w.cooldownLeft(bot, s.id, nowMs) > 0) return false;
    if (s.powerCost > (uint32_t)std::max<int32_t>(0, bot.power)) return false;
    if (target) {
        const float maxR = s.maxRange > 0 ? s.maxRange : 5.0f;
        if (dist2d(bot.x, bot.y, target->x, target->y) > maxR + target->boundingRadius) return false;
    }
    return true;
}

// The first spell of a kind this bot can use right now (skipping the Attack filler 6603).
const SpellDef* readySpell(const World& w, const Entity& bot, SpellKind kind, const Entity* target, uint32_t nowMs,
                           uint32_t skip = 6603) {
    for (uint8_t i = 0; i < bot.spellCount; ++i) {
        const uint32_t id = bot.spells[i];
        if (id == skip) continue;
        const SpellDef* s = defOf(w, id);
        if (!s || s->kind != kind) continue;
        if (canUse(w, bot, *s, target, nowMs)) return s;
    }
    return nullptr;
}

const SpellDef* mainAbility(const World& w, const Entity& bot, const Entity* target, uint32_t nowMs) {
    const SpellDef* s = readySpell(w, bot, SpellKind::Melee, target, nowMs);
    if (s) return s;
    s = readySpell(w, bot, SpellKind::Damage, target, nowMs);
    if (s && bot.botRole == (uint8_t)Role::Healer && bot.power * 100 < (int)bot.maxPower * 55) return nullptr;   // keep mana for heals
    return s;
}

const SpellDef* healSpell(const World& w, const Entity& bot, uint32_t nowMs) {
    const SpellDef* big = readySpell(w, bot, SpellKind::Heal, nullptr, nowMs);
    if (big) return big;
    return nullptr;
}

const Entity* lowestAliveAlly(const World& w, const Entity& except) {
    const Entity* best = nullptr;
    float bestF = 1.01f;
    auto consider = [&](const Entity* e) {
        if (!e || !e->alive() || e->guid == except.guid || !e->maxHp) return;
        const float f = (float)e->hp / (float)e->maxHp;
        if (f < bestF) { bestF = f; best = e; }
    };
    consider(w.player());
    for (int i = 0; i < kMaxParty; ++i) consider(botAt(w, i));
    return best;
}

bool healerUnderAttack(const World& w) {
    const Entity* h = healerOf(w);
    if (!h || !h->alive()) return false;
    if (h->victim) return true;
    for (int i = 0; i < kMaxEntities; ++i) {
        const Entity* e = w.byIndex(i);
        if (!e || !e->used || e->objType != 3 || !e->alive()) continue;
        if (w.threatOf(*e, h->guid) > 0) return true;
    }
    return false;
}

// Pick what this bot should be fighting. Never starts a voluntary fight while the player is out of
// combat unless the creature has already engaged the party (the "avoid unintended pulls" rule).
uint64_t chooseTarget(const World& w, const Entity& bot, uint32_t nowMs) {
    if (bot.behavior == 0) return 0;   // passive: never acquires a target (the tick stops attacks)
    if (bot.focusGuid) {
        const Entity* f = w.entity(bot.focusGuid);
        if (f && f->alive() && w.hostileTowards(bot, *f)) return f->guid;
    }
    if (bot.holdDps && (bot.botRole == (uint8_t)Role::Dps || bot.botRole == (uint8_t)Role::Caster)) return 0;
    if (bot.victim) {
        const Entity* t = w.entity(bot.victim);
        if (t && t->alive()) return t->guid;
    }
    // P7.2 retaliation: anything that hits a companion or the player is a valid target, even when
    // the party was following/staying and nobody has started a fight yet. Passive and hold-DPS were
    // handled above, so an explicit command still wins.
    constexpr uint32_t kRetaliateMs = 6000;
    auto recentHit = [&](const Entity* p) {
        return p && p->lastAttacker && p->lastDamageMs && nowMs >= p->lastDamageMs &&
               nowMs - p->lastDamageMs < kRetaliateMs;
    };
    auto attackerOf = [&](const Entity* p) -> uint64_t {
        if (!recentHit(p)) return 0;
        const Entity* a = w.entity(p->lastAttacker);
        if (a && a->alive() && w.hostileTowards(bot, *a)) return a->guid;
        return 0;
    };
    if (uint64_t a = attackerOf(&bot)) return a;
    if (const Entity* p = w.player()) if (uint64_t a = attackerOf(p)) return a;
    for (int i = 0; i < kMaxParty; ++i)
        if (const Entity* ally = botAt(w, i)) if (uint64_t a = attackerOf(ally)) return a;
    if (bot.behavior == 1) {
        // Defensive: hold until the player or the tank is already fighting something.
        const Entity* p = w.player();
        const Entity* tank = tankOf(w);
        if ((!p || !p->victim) && (!tank || !tank->victim)) return 0;
    }
    const bool assist = bot.tacticalMode == 1;
    if (!assist) return 0;
    if (const Entity* p = w.player()) {
        if (p->victim) {
            const Entity* t = w.entity(p->victim);
            if (t && t->alive() && w.hostileTowards(bot, *t)) return t->guid;
        }
    }
    // The tank leads; the others assist the tank's target.
    if (bot.botRole != (uint8_t)Role::Tank) {
        if (const Entity* t = tankOf(w)) {
            if (t->victim) {
                const Entity* v = w.entity(t->victim);
                if (v && v->alive() && w.hostileTowards(bot, *v)) return v->guid;
            }
        }
    }
    const bool playerInCombat = w.player() && w.player()->victim != 0;
    const float reach = bot.botRole == (uint8_t)Role::Tank ? 14.0f : 24.0f;
    uint64_t best = 0;
    float bestD = reach;
    for (int i = 0; i < kMaxEntities; ++i) {
        const Entity* e = w.byIndex(i);
        if (!e || !e->used || e->objType != 3 || !e->alive()) continue;
        if (!w.hostileTowards(bot, *e)) continue;
        const float d = dist2d(bot.x, bot.y, e->x, e->y);
        if (d >= bestD) continue;
        // Pull discipline: do not grab a fresh pack unless it is the only one nearby and the party
        // is already fighting (or it is already close to the player).
        if (!playerInCombat) {
            const Entity* p = w.player();
            if (p && w.nearbyHostileCount(*e, 9.0f) > 2 && dist2d(p->x, p->y, e->x, e->y) > 10.0f) continue;
        }
        bestD = d;
        best = e->guid;
    }
    return best;
}

}  // namespace

const char* actionName(TacticalAction a) {
    switch (a) {
        case TacticalAction::BasicAttack: return "attack";
        case TacticalAction::HighPriority: return "ability";
        case TacticalAction::Defensive: return "defensive";
        case TacticalAction::HealSupport: return "heal";
        case TacticalAction::InterruptCc: return "interrupt";
        case TacticalAction::Reposition: return "reposition";
        case TacticalAction::Retreat: return "retreat";
        case TacticalAction::Hold: return "hold";
    }
    return "?";
}

void formationSlot(const World& w, const Entity& bot, float* x, float* y) {
    const Entity* p = w.player();
    if (!p) { *x = bot.x; *y = bot.y; return; }
    const int role = bot.botRole;
    float back = 5.0f, side = 0.0f;
    if (role == (uint8_t)Role::Tank) { back = -2.0f; side = 0.0f; }          // ahead
    else if (role == (uint8_t)Role::Healer) { back = 6.5f; side = 1.5f; }
    else if (bot.botIndex == 2) { back = 5.0f; side = -2.5f; }
    else { back = 5.0f; side = 2.5f; }
    const float c = std::cos(p->o), s = std::sin(p->o);
    *x = p->x - c * back - s * side;
    *y = p->y - s * back + c * side;
}

void buildFeatures(const World& w, const Entity& bot, TacticalFeatures& f, uint32_t nowMs) {
    const Entity* target = w.entity(chooseTarget(w, bot, nowMs));
    const Entity* tank = tankOf(w);
    const Entity* healer = healerOf(w);
    const float hpF = bot.maxHp ? (float)bot.hp / (float)bot.maxHp : 0.0f;
    const float powF = bot.maxPower ? (float)bot.power / (float)bot.maxPower : 0.0f;
    uint64_t lowWho = 0;
    const float lowAlly = w.lowestPartyHealthFraction(&lowWho);
    const float targetHp = target && target->maxHp ? (float)target->hp / (float)target->maxHp : 0.0f;
    const float distT = target ? dist2d(bot.x, bot.y, target->x, target->y) : 40.0f;
    const int32_t topThreat = target ? [&] {
        int32_t t = 0;
        for (int i = 0; i < kMaxEntities; ++i) {
            const Entity* e = w.byIndex(i);
            if (!e || !e->used) continue;
            t = std::max(t, w.threatOf(*target, e->guid));
        }
        return t;
    }() : 0;
    const int32_t myThreat = target ? w.threatOf(*target, bot.guid) : 0;
    const bool interruptReady = [] {
        return true;   // refined below by legalActionMask; the feature says "a tool exists"
    }();
    const SpellDef* main = target ? mainAbility(w, bot, target, nowMs) : nullptr;
    const SpellDef* heal = healSpell(w, bot, nowMs);
    const bool enemyCasting = target && target->castSpell != 0;

    f.set(0, hpF);
    f.set(1, powF);
    f.set(2, tank && tank->maxHp ? (float)tank->hp / (float)tank->maxHp : 0.0f);
    f.set(3, lowAlly);
    f.set(4, (float)w.injuredPartyMembers(80) / 4.0f);
    f.set(5, targetHp);
    f.set(6, distT / 40.0f);
    f.set(7, topThreat > 0 ? (float)myThreat / (float)(topThreat + 1) : 0.0f);
    f.set(8, (float)w.nearbyHostileCount(bot, 12.0f) / 5.0f);
    f.set(9, (float)[&] {
        int n = 0;
        if (w.player() && w.player()->victim) ++n;
        for (int i = 0; i < kMaxParty; ++i) { const Entity* b = botAt(w, i); if (b && b->alive() && b->victim) ++n; }
        return n;
    }() / 4.0f);
    f.set(10, enemyCasting ? 1.0f : 0.0f);
    f.set(11, (interruptReady && enemyCasting && readySpell(w, bot, SpellKind::Interrupt, target, nowMs)) ? 1.0f : 0.0f);
    f.set(12, (heal || readySpell(w, bot, SpellKind::Taunt, target, nowMs)) ? 1.0f : 0.0f);
    f.set(13, main ? 1.0f : 0.0f);
    f.set(14, 1.0f);   // line of sight is not simulated offline (see docs); the client still renders walls
    f.set(15, (target && distT > (bot.botRole == (uint8_t)Role::Tank ? 4.5f : 24.0f)) ? 1.0f : 0.0f);
    f.set(16, healerUnderAttack(w) ? 1.0f : 0.0f);
    f.set(17, (target && (target->victim == (healer ? healer->guid : 0) || targetHp < 0.35f)) ? 1.0f : 0.0f);
    f.set(18, 0.0f);   // crowd-control restrictions: not implemented in the first subset
    f.set(19, (float)bot.tacticalMode / 3.0f);
    f.set(20, (float)bot.botRole / 3.0f);
    f.set(21, (float)classOf(w, bot) / 11.0f);
    f.set(22, std::min(1.0f, (float)bot.incomingDamage / 100.0f));
    f.set(23, (float)bot.lastAction / 7.0f);

    // ---- W3GR-only context (indices 24..63). Kept in the same fixed contract so the trainer and
    // the runtime cannot drift apart.
    const Entity* p = w.player();
    const Entity* mage = botAt(w, 2);
    const Entity* hunter = botAt(w, 3);
    auto fracHp = [](const Entity* e) {
        return e && e->maxHp ? (float)std::max<int32_t>(0, e->hp) / (float)e->maxHp : 0.0f;
    };
    auto fracPower = [](const Entity* e) {
        return e && e->maxPower ? (float)std::max<int32_t>(0, e->power) / (float)e->maxPower : 0.0f;
    };
    const float castProgress = (target && target->castSpell && target->castEndMs > target->castStartMs)
        ? std::min(1.0f, (float)(nowMs - target->castStartMs) /
                              (float)(target->castEndMs - target->castStartMs))
        : 0.0f;
    int hostilesNearHealer = 0;
    int enemiesOnParty = 0;
    for (int i = 0; i < kMaxEntities; ++i) {
        const Entity* e = w.byIndex(i);
        if (!e || !e->used || e->objType != 3 || !e->alive()) continue;
        if (healer && dist2d(e->x, e->y, healer->x, healer->y) <= 12.0f) ++hostilesNearHealer;
        if (e->victim) {
            const Entity* v = w.entity(e->victim);
            if (v && (v->self || v->bot)) ++enemiesOnParty;
        }
    }
    int cohesive = 0;
    auto countNear = [&](const Entity* e) {
        if (!e || e == &bot || !e->alive()) return;
        if (dist2d(bot.x, bot.y, e->x, e->y) <= 30.0f) ++cohesive;
    };
    countNear(p);
    for (int i = 0; i < kMaxParty; ++i) countNear(botAt(w, i));
    float slotX = bot.x, slotY = bot.y;
    formationSlot(w, bot, &slotX, &slotY);
    const float slotErr = target ? 0.0f : dist2d(bot.x, bot.y, slotX, slotY);
    float facing = 0.0f;
    if (target) {
        const float dx = target->x - bot.x, dy = target->y - bot.y;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d > 0.01f) facing = std::max(0.0f, (std::cos(bot.o) * dx + std::sin(bot.o) * dy) / d);
    }
    const int cls = classOf(w, bot);
    const bool hasHeal = readySpell(w, bot, SpellKind::Heal, nullptr, nowMs) != nullptr;
    const bool hasInterrupt = readySpell(w, bot, SpellKind::Interrupt, target, nowMs) != nullptr;
    const bool hasTaunt = readySpell(w, bot, SpellKind::Taunt, target, nowMs) != nullptr;
    const bool hasBuff = readySpell(w, bot, SpellKind::Buff, &bot, nowMs) != nullptr;

    f.set(24, fracHp(healer));
    f.set(25, fracHp(mage));
    f.set(26, fracHp(hunter));
    f.set(27, (float)w.alivePartyMembers() / 5.0f);
    f.set(28, fracPower(healer));
    f.set(29, castProgress);
    f.set(30, target ? (float)std::min<uint32_t>(3, target->rank) / 3.0f : 0.0f);
    f.set(31, target ? std::min(1.0f, (float)target->maxHp / 2000.0f) : 0.0f);
    f.set(32, (float)hostilesNearHealer / 5.0f);
    f.set(33, healer ? std::min(1.0f, (float)healer->incomingDamage / 100.0f) : 0.0f);
    f.set(34, p ? std::min(1.0f, (float)p->incomingDamage / 100.0f) : 0.0f);
    f.set(35, fracHp(p));
    f.set(36, (target && healer) ? dist2d(target->x, target->y, healer->x, healer->y) / 40.0f : 0.0f);
    f.set(37, p ? dist2d(bot.x, bot.y, p->x, p->y) / 40.0f : 0.0f);
    f.set(38, bot.powerType == 0 ? 1.0f : 0.0f);
    f.set(39, bot.powerType == 1 ? 1.0f : 0.0f);
    f.set(40, bot.powerType == 3 ? 1.0f : 0.0f);
    f.set(41, bot.botRole == (uint8_t)Role::Tank ? 1.0f : 0.0f);
    f.set(42, bot.botRole == (uint8_t)Role::Healer ? 1.0f : 0.0f);
    f.set(43, bot.botRole == (uint8_t)Role::Dps ? 1.0f : 0.0f);
    f.set(44, bot.botRole == (uint8_t)Role::Caster ? 1.0f : 0.0f);
    f.set(45, cls == 1 ? 1.0f : 0.0f);
    f.set(46, cls == 5 ? 1.0f : 0.0f);
    f.set(47, cls == 8 ? 1.0f : 0.0f);
    f.set(48, cls == 3 ? 1.0f : 0.0f);
    f.set(49, cls == 4 ? 1.0f : 0.0f);
    f.set(50, (cls != 1 && cls != 3 && cls != 4 && cls != 5 && cls != 8) ? 1.0f : 0.0f);
    f.set(51, hasHeal ? 1.0f : 0.0f);
    f.set(52, hasInterrupt ? 1.0f : 0.0f);
    f.set(53, hasTaunt ? 1.0f : 0.0f);
    f.set(54, hasBuff ? 1.0f : 0.0f);
    f.set(55, bot.victim ? 1.0f : 0.0f);
    f.set(56, (bot.recoveringUntilMs && nowMs < bot.recoveringUntilMs) ? 1.0f : 0.0f);
    f.set(57, (float)cohesive / 4.0f);
    f.set(58, (float)enemiesOnParty / 5.0f);
    f.set(59, std::min(1.0f, slotErr / 20.0f));
    f.set(60, facing);
    f.set(61, (target && healer && topThreat > 0)
                  ? std::min(1.0f, (float)w.threatOf(*target, healer->guid) / (float)topThreat)
                  : 0.0f);
    f.set(62, (target && bot.victim == target->guid) ? 1.0f : 0.0f);
    f.set(63, (float)bot.level / 60.0f);
}

bool isRangedCombatant(const World& w, const Entity& bot) {
    if (bot.botRole == (uint8_t)Role::Caster || bot.botRole == (uint8_t)Role::Healer) return true;
    const int cls = classOf(w, bot);
    if (cls == 3 || cls == 8 || cls == 9 || cls == 11) return true;   // hunter, mage, warlock, druid
    if (cls == 4 || cls == 1) return false;                            // rogue, warrior
    // Data-driven fallback: a damaging spell with a real ranged reach means a ranged kit.
    for (uint8_t i = 0; i < bot.spellCount; ++i) {
        const SpellDef* s = defOf(w, bot.spells[i]);
        if (s && (s->kind == SpellKind::Damage || s->kind == SpellKind::Dot) && s->maxRange >= 15.0f)
            return true;
    }
    return false;
}

float preferredCombatRange(const World& w, const Entity& bot) {
    if (!isRangedCombatant(w, bot)) return 3.6f;
    float best = 20.0f;
    for (uint8_t i = 0; i < bot.spellCount; ++i) {
        const SpellDef* s = defOf(w, bot.spells[i]);
        if (!s || (s->kind != SpellKind::Damage && s->kind != SpellKind::Dot)) continue;
        if (s->maxRange >= 15.0f) best = std::max(best, s->maxRange * 0.75f);
    }
    if (best > 28.0f) best = 28.0f;
    return best;
}

uint32_t legalActionMask(const World& w, const Entity& bot, uint32_t nowMs) {
    uint32_t m = 0;
    const Entity* target = w.entity(chooseTarget(w, bot, nowMs));
    const bool alive = bot.alive();
    if (!alive) return 1u << (uint32_t)TacticalAction::Hold;
    const bool assist = bot.tacticalMode == 1 || bot.victim != 0;
    if (target && assist) {
        m |= 1u << (uint32_t)TacticalAction::BasicAttack;
        if (mainAbility(w, bot, target, nowMs)) m |= 1u << (uint32_t)TacticalAction::HighPriority;
        if (readySpell(w, bot, SpellKind::Taunt, target, nowMs) || readySpell(w, bot, SpellKind::Buff, &bot, nowMs))
            m |= 1u << (uint32_t)TacticalAction::Defensive;
        if (target->castSpell && readySpell(w, bot, SpellKind::Interrupt, target, nowMs))
            m |= 1u << (uint32_t)TacticalAction::InterruptCc;
    }
    if (healSpell(w, bot, nowMs)) {
        const Entity* hurt = lowestAliveAlly(w, bot);
        if (hurt && hurt->maxHp && hurt->hp < (int32_t)(hurt->maxHp * 95 / 100) &&
            dist2d(bot.x, bot.y, hurt->x, hurt->y) <= 40.0f)
            m |= 1u << (uint32_t)TacticalAction::HealSupport;
    }
    m |= 1u << (uint32_t)TacticalAction::Reposition;
    if (bot.hp * 100 < (int)bot.maxHp * 35 || (bot.powerType == 0 && bot.power * 100 < (int)bot.maxPower * 10 && w.injuredPartyMembers(60) > 2))
        m |= 1u << (uint32_t)TacticalAction::Retreat;
    m |= 1u << (uint32_t)TacticalAction::Hold;
    return m;
}

TacticalAction utilityChoose(const World& w, const Entity& bot, uint32_t legalMask, uint32_t nowMs) {
    const Entity* target = w.entity(chooseTarget(w, bot, nowMs));
    const int32_t hpPct = bot.maxHp ? (int)bot.hp * 100 / (int)bot.maxHp : 0;
    const float lowAlly = w.lowestPartyHealthFraction();
    int bestScore = -1000;
    TacticalAction best = TacticalAction::Hold;
    auto consider = [&](TacticalAction a, int score) {
        if (!(legalMask & (1u << (uint32_t)a))) return;
        if (score > bestScore) { bestScore = score; best = a; }
    };
    const bool isHealer = bot.botRole == (uint8_t)Role::Healer;
    const bool isTank = bot.botRole == (uint8_t)Role::Tank;

    consider(TacticalAction::Retreat, hpPct < 25 ? 140 : 100);
    if (isHealer) {
        consider(TacticalAction::HealSupport, lowAlly < 0.35f ? 130 : lowAlly < 0.6f ? 100 : lowAlly < 0.85f ? 60 : 15);
        // A healer only spends damage mana when everyone is comfortable.
        consider(TacticalAction::HighPriority, lowAlly > 0.75f && bot.power * 100 > (int)bot.maxPower * 60 ? 35 : 0);
    } else {
        consider(TacticalAction::HighPriority, 70);
    }
    consider(TacticalAction::Defensive, isTank && healerUnderAttack(w) ? 110 : 20);
    consider(TacticalAction::InterruptCc, 95);
    if (target) {
        const int32_t top = [&] {
            int32_t t = 0;
            for (int i = 0; i < kMaxEntities; ++i) { const Entity* e = w.byIndex(i); if (e && e->used) t = std::max(t, w.threatOf(*target, e->guid)); }
            return t;
        }();
        // DPS respect the tank's threat: at 80% they hold instead of pulling aggro.
        const bool threatCapped = !isTank && !isHealer && top > 0 && w.threatOf(*target, bot.guid) * 100 > top * 80;
        if (!threatCapped) consider(TacticalAction::BasicAttack, 50);
        else consider(TacticalAction::Hold, 45);
        consider(TacticalAction::Reposition, 30);
    } else {
        consider(TacticalAction::Reposition, 40);
    }
    consider(TacticalAction::Hold, 5);
    return best;
}

namespace {

void followSlot(World& w, Entity& bot, uint32_t nowMs) {
    HumanMovementController::apply(w, bot, MovementState::Follow, bot.victim, nowMs);
}

void orderMoveToTarget(World& w, Entity& bot, const Entity* target, uint32_t nowMs) {
    if (!target) {
        HumanMovementController::apply(w, bot, MovementState::Follow, 0, nowMs);
        return;
    }
    const float d = dist2d(bot.x, bot.y, target->x, target->y);
    const bool ranged = isRangedCombatant(w, bot);
    const float want = formationCombatDistance(w, bot);
    MovementState state = MovementState::Approach;
    if (ranged) {
        if (d < want * 0.62f) state = MovementState::Kite;
        else if (d <= want + 4.0f) state = (bot.victim || bot.castSpell) ? MovementState::Strafe
                                                                       : MovementState::MaintainRange;
        else state = MovementState::Approach;
    } else {
        state = d > 4.2f ? MovementState::Approach : MovementState::MaintainRange;
    }
    HumanMovementController::apply(w, bot, state, target->guid, nowMs);
}

bool castAt(World& w, Entity& bot, const SpellDef* s, const Entity* target, uint32_t nowMs) {
    if (!s || !target) return false;
    if (w.tryCast(bot, s->id, target->guid, nowMs)) {
        bot.lastAction = (uint8_t)(s->kind == SpellKind::Heal ? TacticalAction::HealSupport
                                  : s->kind == SpellKind::Interrupt ? TacticalAction::InterruptCc
                                  : s->kind == SpellKind::Taunt ? TacticalAction::Defensive
                                  : TacticalAction::HighPriority);
        return true;
    }
    return false;
}

void executeAction(World& w, Entity& bot, TacticalAction action, uint32_t nowMs) {
    const Entity* target = w.entity(chooseTarget(w, bot, nowMs));
    const bool isMelee = bot.botRole == (uint8_t)Role::Tank || bot.botRole == (uint8_t)Role::Dps;
    switch (action) {
        case TacticalAction::BasicAttack:
            if (!target) { bot.moving = false; break; }
            if (isMelee) {
                if (!bot.victim) w.startAttack(bot, target->guid, nowMs);
                orderMoveToTarget(w, bot, target, nowMs);
                bot.lastAction = (uint8_t)action;
            } else {
                const SpellDef* s = readySpell(w, bot, SpellKind::Damage, target, nowMs);
                if (!castAt(w, bot, s, target, nowMs)) {
                    // No damage spell: step in and swing (a healer out of mana still defends itself).
                    if (!bot.victim) w.startAttack(bot, target->guid, nowMs);
                    orderMoveToTarget(w, bot, target, nowMs);
                } else if (bot.victim) {
                    w.stopAttack(bot, nowMs);
                }
            }
            break;
        case TacticalAction::HighPriority: {
            const SpellDef* s = mainAbility(w, bot, target, nowMs);
            if (s && target) {
                castAt(w, bot, s, target, nowMs);
                if (s->startsAutoAttack && !bot.victim) w.startAttack(bot, target->guid, nowMs);
            }
            orderMoveToTarget(w, bot, target, nowMs);
            break;
        }
        case TacticalAction::Defensive: {
            const SpellDef* taunt = readySpell(w, bot, SpellKind::Taunt, target, nowMs);
            if (taunt && target) castAt(w, bot, taunt, target, nowMs);
            else {
                const SpellDef* buff = readySpell(w, bot, SpellKind::Buff, &bot, nowMs);
                if (buff) castAt(w, bot, buff, &bot, nowMs);
            }
            // The tank physically places itself between the healer and the attacker.
            if (bot.botRole == (uint8_t)Role::Tank && healerUnderAttack(w))
                HumanMovementController::apply(w, bot, MovementState::ProtectAlly,
                                               target ? target->guid : 0, nowMs, true);
            bot.lastAction = (uint8_t)action;
            break;
        }
        case TacticalAction::HealSupport: {
            const SpellDef* heal = healSpell(w, bot, nowMs);
            const Entity* hurt = lowestAliveAlly(w, bot);
            if (heal && hurt && hurt->alive()) {
                if (bot.victim) w.stopAttack(bot, nowMs);
                castAt(w, bot, heal, hurt, nowMs);
            }
            break;
        }
        case TacticalAction::InterruptCc: {
            const SpellDef* kick = readySpell(w, bot, SpellKind::Interrupt, target, nowMs);
            if (kick && target) castAt(w, bot, kick, target, nowMs);
            break;
        }
        case TacticalAction::Reposition: {
            if (target) {
                orderMoveToTarget(w, bot, target, nowMs);
            } else {
                followSlot(w, bot, nowMs);
            }
            bot.lastAction = (uint8_t)action;
            break;
        }
        case TacticalAction::Retreat:
            bot.recoveringUntilMs = nowMs + 5000;
            if (bot.victim) w.stopAttack(bot, nowMs);
            HumanMovementController::apply(w, bot, MovementState::Retreat,
                                           target ? target->guid : 0, nowMs, true);
            bot.lastAction = (uint8_t)action;
            break;
        case TacticalAction::Hold:
            if (bot.victim && bot.botRole == (uint8_t)Role::Healer) w.stopAttack(bot, nowMs);
            HumanMovementController::apply(w, bot, MovementState::Idle,
                                           target ? target->guid : 0, nowMs);
            bot.lastAction = (uint8_t)action;
            break;
    }
}

}  // namespace

void botThink(World& w, Entity& bot, uint32_t nowMs) {
    if (!bot.alive() || !w.data()) return;
    if (bot.behavior == 0) {   // passive: stop fighting and stay with the group
        if (bot.victim) w.stopAttack(bot, nowMs);
        followSlot(w, bot, nowMs);
        bot.lastAction = (uint8_t)TacticalAction::Hold;
        return;
    }
    if (bot.holdDps && (bot.botRole == (uint8_t)Role::Dps || bot.botRole == (uint8_t)Role::Caster)) {
        if (bot.victim) w.stopAttack(bot, nowMs);
        followSlot(w, bot, nowMs);
        bot.lastAction = (uint8_t)TacticalAction::Hold;
        return;
    }
    if (bot.tacticalMode == 0 || bot.tacticalMode == 2) {
        // Follow / stay: defend only when a creature has already engaged this bot.
        if (!bot.victim) {
            if (bot.tacticalMode == 0) {
                followSlot(w, bot, nowMs);
            } else {
                bot.moving = false;
            }
            bot.lastAction = (uint8_t)TacticalAction::Hold;
            return;
        }
    }
    if (bot.tacticalMode == 3) { bot.moving = false; bot.lastAction = (uint8_t)TacticalAction::Retreat; return; }

    const Entity* target = w.entity(chooseTarget(w, bot, nowMs));
    if (bot.victim && !target) w.stopAttack(bot, nowMs);

    // ---- emergency rules: deterministic, always ahead of every learned policy (never bypassed)
    TacticalAction action = TacticalAction::Hold;
    const float lowAlly = w.lowestPartyHealthFraction();
    const bool isHealer = bot.botRole == (uint8_t)Role::Healer;
    const uint32_t legal = legalActionMask(w, bot, nowMs);
    if (isHealer && lowAlly < 0.30f && (legal & (1u << (uint32_t)TacticalAction::HealSupport))) {
        action = TacticalAction::HealSupport;
    } else if (bot.botRole == (uint8_t)Role::Tank && healerUnderAttack(w) &&
               (legal & (1u << (uint32_t)TacticalAction::Defensive))) {
        action = TacticalAction::Defensive;
    } else if (bot.hp * 100 < (int)bot.maxHp * 20 && (legal & (1u << (uint32_t)TacticalAction::Retreat))) {
        action = TacticalAction::Retreat;
    } else {
        TacticalFeatures features;
        buildFeatures(w, bot, features, nowMs);

        // ---- preferred learned policy: the shared GRU with this companion's own hidden state.
        // A low-confidence or illegal answer falls through instead of being clamped to something
        // the model did not choose.
        int chosen = -1;
        TacticalPolicy* gru = tacticalPolicy();
        if (gru && gru->ready() && bot.botIndex >= 0) {
            int16_t scores[kActionCount];
            int32_t margin = 0;
            const int a = gru->infer((int)bot.botIndex, features.v, scores, &margin);
            constexpr int32_t kMinMargin = 64;   // 0.4 % of the Q14 score range
            if (a >= 0 && a < kActionCount && margin >= kMinMargin && (legal & (1u << (uint32_t)a)))
                chosen = a;
        }
        // ---- W3NN v1 compatibility fallback (24-feature legacy view)
        if (chosen < 0) {
            NeuralPolicy* nn = neuralPolicy();
            if (nn && nn->ready()) {
                const int a = nn->infer(features.legacy());
                if (a >= 0 && a < kActionCount && (legal & (1u << (uint32_t)a))) chosen = a;
            }
        }
        if (chosen >= 0 && chosen < kActionCount)
            action = (TacticalAction)chosen;
        else
            action = utilityChoose(w, bot, legal, nowMs);
    }
    executeAction(w, bot, action, nowMs);
    if (action != TacticalAction::Reposition) {
        // Keep following the group when there is nothing to fight.
        if (!target && !bot.victim) followSlot(w, bot, nowMs);
    }
}

}  // namespace offline
}  // namespace w3n
