// offline_world.cpp — the authoritative combat / spawn / loot / progression simulation.
//
// Rules are deliberately small and explicit; every constant that matters for balance is in one place
// below. The simulation advances in fixed 50 ms steps, uses integer health/damage and a seeded
// xorshift RNG, so the same inputs (seed, positions, actions, time) produce the same result.
#include "offline_core.hpp"
#include "offline_data.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "offline_bots.hpp"
#include "movement/human_movement.hpp"
#include "emotions/emote_resolver.hpp"

namespace w3n {
namespace offline {

namespace {

constexpr float kMeleeReach = 5.0f;         // vMaNGOS ATTACK_DISTANCE
constexpr float kAggroLeash = 30.0f;        // a creature gives up beyond this from its home
constexpr float kEvadeDist = 45.0f;
constexpr uint32_t kGcdMs = 1500;
constexpr uint32_t kSwingWindupMs = 200;
constexpr int32_t kCritChancePct = 5;
constexpr int32_t kMissChancePct = 5;

float dist2d(float ax, float ay, float bx, float by) {
    const float dx = ax - bx, dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

float angleTo(float ax, float ay, float bx, float by) {
    return std::atan2(by - ay, bx - ax);
}

uint32_t xpForNextLevel(uint32_t level) {
    // A compact, readable curve. Vanilla's exact table is not needed for a level-10 demo; the
    // converter can replace it later without touching the combat code.
    if (level < 1) level = 1;
    return 400u + (level - 1) * 300u;
}

}  // namespace

// ---------------------------------------------------------------- pools and setup
Entity& World::allocate(uint64_t guid) {
    for (Entity& e : pool_)
        if (!e.used) {
            e = Entity();
            e.used = true;
            e.guid = guid;
            return e;
        }
    static Entity dummy;
    dummy = Entity();
    return dummy;
}

Entity* World::entity(uint64_t guid) {
    if (!guid) return nullptr;
    for (Entity& e : pool_)
        if (e.used && e.guid == guid) return &e;
    return nullptr;
}
const Entity* World::entity(uint64_t guid) const {
    if (!guid) return nullptr;
    for (const Entity& e : pool_)
        if (e.used && e.guid == guid) return &e;
    return nullptr;
}

void World::reset(uint32_t nowMs, uint32_t seed, const CharacterProfile& player,
                  const std::array<CharacterProfile, kMaxParty>& bots, bool botsEnabled) {
    for (Entity& e : pool_) e = Entity();
    eventCount_ = 0;
    aiEvents_.reset();
    aiEvents_.setProfile(data_ && data_->profileId == "turtle" ? 1 : 0);
    partyInCombat_ = false;
    questLog_.clear();
    completedQuests_.clear();
    player_ = nullptr;
    for (Entity*& b : bots_) b = nullptr;
    botsEnabled_ = botsEnabled;
    partyMask_ = 0x0F;
    seed_ = seed ? seed : 1;
    rng_.seed(seed_);
    now_ = lastStepMs_ = nowMs;
    tick_ = 0;
    for (ItemInstance& it : items_) it = ItemInstance();
    itemCount_ = 0;
    nextItemId_ = 1;
    if (!spawnStates_) spawnStates_ = std::make_unique<SpawnStateSlot[]>(kMaxSpawnStates);
    for (int i = 0; i < kMaxSpawnStates; ++i) spawnStates_[i] = SpawnStateSlot();
    spawnStateClock_ = 0;
    streamStats_ = StreamStats();
    zoneId_ = data_ ? data_->zoneId : 0;
    mapId_ = player.mapId ? player.mapId : (data_ ? data_->mapId : 0);
    lastStreamMs_ = 0;
    lastStreamX_ = lastStreamY_ = 0;

    profiles_[0] = player;
    profiles_[0].isBot = false;
    profiles_[0].used = true;
    if (profiles_[0].guid == 0) profiles_[0].guid = 0x0000000000000001ull;
    if (profiles_[0].maxHp == 0) profiles_[0].maxHp = 100;
    if (profiles_[0].hp <= 0) profiles_[0].hp = (int32_t)profiles_[0].maxHp;
    if (profiles_[0].nextXp == 0) profiles_[0].nextXp = xpForNextLevel(profiles_[0].level);

    // ---- the player entity
    {
        Entity& e = allocate(profiles_[0].guid);
        player_ = &e;
        e.objType = 4;
        e.self = true;
        e.playerLike = true;
        e.profileIndex = 0;
        e.level = (uint8_t)std::min<uint32_t>(profiles_[0].level, 60);
        e.faction = 1;                              // human / Alliance player faction for the offline rules
        e.displayId = 49;                           // human male; the server layer writes the real look fields
        e.hp = profiles_[0].hp;
        e.maxHp = profiles_[0].maxHp;
        e.power = profiles_[0].power;
        e.maxPower = profiles_[0].maxPower;
        e.powerType = profiles_[0].powerType;
        e.money = profiles_[0].money;
        e.levelXp = profiles_[0].xp;
        e.nextLevelXp = profiles_[0].nextXp;
        e.speed = 7.0f;
        e.combatReach = 1.5f;
        e.boundingRadius = 0.5f;
        e.x = profiles_[0].x;
        e.y = profiles_[0].y;
        e.z = profiles_[0].z;
        e.o = profiles_[0].o;
        if (e.x == 0 && e.y == 0 && data_) {
            e.x = data_->spawnX; e.y = data_->spawnY; e.z = data_->spawnZ; e.o = data_->spawnO;
        }
        e.homeX = e.x; e.homeY = e.y; e.homeZ = e.z; e.homeO = e.o;
        e.spellCount = std::min<uint8_t>(profiles_[0].spellCount, (uint8_t)e.spells.size());
        for (uint8_t i = 0; i < e.spellCount; ++i) e.spells[i] = profiles_[0].spells[i];
        e.dmgMin = 3; e.dmgMax = 6; e.attackMs = 2000;
        if (const ItemTemplate* it = data_ ? data_->item(profiles_[0].equipment[15]) : nullptr) {
            if (it->delayMs >= 500) e.attackMs = it->delayMs;
            if (it->dmgMax > 0) {
                e.dmgMin = (uint32_t)std::max(1.0f, it->dmgMin);
                e.dmgMax = (uint32_t)std::max(1.0f, it->dmgMax);
            }
        }
    }

    // ---- the four companions
    for (int i = 0; i < kMaxParty; ++i) {
        profiles_[1 + i] = bots[(size_t)i];
        profiles_[1 + i].isBot = true;
        profiles_[1 + i].used = true;
        if (profiles_[1 + i].guid == 0) profiles_[1 + i].guid = 0x0000000000000B01ull + (uint64_t)i;
        CharacterProfile& p = profiles_[1 + i];
        Entity& e = allocate(p.guid);
        e.objType = 4;
        e.playerLike = true;
        e.bot = true;
        e.botIndex = (int8_t)i;
        e.profileIndex = (int8_t)(1 + i);
        e.botRole = (uint8_t)p.role;
        e.level = (uint8_t)std::min<uint32_t>(p.level, 60);
        e.faction = 1;
        e.displayId = 49;
        e.hp = p.hp > 0 ? p.hp : (int32_t)p.maxHp;
        e.maxHp = p.maxHp ? p.maxHp : 100;
        e.power = p.power;
        e.maxPower = p.maxPower;
        e.powerType = p.powerType;
        e.speed = 7.0f;
        e.combatReach = 1.5f;
        e.boundingRadius = 0.5f;
        e.spellCount = std::min<uint8_t>(p.spellCount, (uint8_t)e.spells.size());
        for (uint8_t k = 0; k < e.spellCount; ++k) e.spells[k] = p.spells[k];
        e.dmgMin = 4; e.dmgMax = 7; e.attackMs = 2000;
        if (const ItemTemplate* it = data_ ? data_->item(p.equipment[15]) : nullptr) {
            if (it->delayMs >= 500) e.attackMs = it->delayMs;
            if (it->dmgMax > 0) { e.dmgMin = (uint32_t)it->dmgMin; e.dmgMax = (uint32_t)it->dmgMax; }
        }
        // Form up behind/around the player at the start.
        const float a = (float)i * 1.5708f + 1.2f;
        e.x = player_->x + std::cos(a) * 3.5f;
        e.y = player_->y + std::sin(a) * 3.5f;
        e.z = player_->z;
        e.o = angleTo(e.x, e.y, player_->x, player_->y);
        e.homeX = player_->x; e.homeY = player_->y; e.homeZ = player_->z; e.homeO = 0;
        e.tacticalMode = 1;   // assist
        e.nextDecisionMs = nowMs + 200 + (uint32_t)i * 50;
        bots_[(size_t)i] = &e;
        p.x = e.x; p.y = e.y; p.z = e.z; p.o = e.o;
    }

    // ---- creatures: v2 keeps the legacy first-N list; v3 activates the nearest resident spawns
    if (data_ && data_->streamed && data_->pack) {
        updateStreaming(nowMs);
    } else if (data_) {
        int idx = 0;
        for (const Spawn& s : data_->spawns) {
            if (idx >= kMaxEntities - 5) break;
            spawnCreature(s, nowMs, idx++);
        }
    }
    streamStats_.activeCreatures = 0;
    for (const Entity& e : pool_)
        if (e.used && e.objType == 3) ++streamStats_.activeCreatures;
    commands_ = PartyCommandState();
    emitText(SimEvent::Message, 0, "Offline world ready");
    applyGround(*player_);
}

void World::spawnCreature(const Spawn& s, uint32_t nowMs, int index) {
    const CreatureTemplate* t = data_ ? data_->creature(s.entry) : nullptr;
    if (!t) return;
    const uint64_t guid = s.guid
        ? (0xF130000000000000ull | (uint64_t)s.guid)
        : (0xF130000000000000ull | ((uint64_t)(t->entry & 0xFFFFFF) << 24) | (uint64_t)(uint32_t)(index + 1));
    if (entity(guid)) return;
    Entity& e = allocate(guid);
    if (!e.used) return;
    e.objType = 3;
    e.entry = t->entry;
    e.level = (uint8_t)std::max<uint16_t>(1, t->minLevel);
    e.hp = (int32_t)t->hp;
    e.maxHp = t->hp;
    e.powerType = t->powerType;
    e.power = (int32_t)t->power;
    e.maxPower = t->power;
    e.faction = t->faction;
    e.displayId = t->displayId;
    e.rank = t->rank;
    e.creatureType = t->creatureType;
    e.npcFlags = t->npcFlags;
    e.scale = t->scale;
    e.speed = t->speed;
    e.combatReach = t->combatReach;
    e.boundingRadius = t->boundingRadius;
    e.dmgMin = t->dmgMin;
    e.dmgMax = t->dmgMax;
    e.attackMs = t->attackMs;
    e.armor = t->armor;
    e.x = s.x; e.y = s.y; e.z = s.z; e.o = s.o;
    e.homeX = s.x; e.homeY = s.y; e.homeZ = s.z; e.homeO = s.o;
    e.respawnAtMs = 0;
    e.aiState = 0;
    e.spellCount = std::min<uint8_t>(t->abilityCount, (uint8_t)e.spells.size());
    for (uint8_t i = 0; i < e.spellCount; ++i) e.spells[i] = t->abilities[i];
    e.nextAbilityMs = nowMs + 1500 + rng_.below(2000);
    e.lootCount = 0;
    e.dead = false;
    applyGround(e);
}

SpawnRuntimeState* World::findSpawnState(uint32_t guid) {
    if (!spawnStates_) return nullptr;
    for (int i = 0; i < kMaxSpawnStates; ++i) {
        SpawnRuntimeState& s = spawnStates_[i].state;
        if (s.used && s.guid == guid) return &s;
    }
    return nullptr;
}

SpawnRuntimeState& World::ensureSpawnState(uint32_t guid) {
    if (!spawnStates_) spawnStates_ = std::make_unique<SpawnStateSlot[]>(kMaxSpawnStates);
    SpawnStateSlot* freeSlot = nullptr;
    SpawnStateSlot* oldest = &spawnStates_[0];
    for (int i = 0; i < kMaxSpawnStates; ++i) {
        SpawnStateSlot& slot = spawnStates_[i];
        if (slot.state.used && slot.state.guid == guid) return slot.state;
        if (!slot.state.used && !freeSlot) freeSlot = &slot;
        if (slot.lastUse < oldest->lastUse) oldest = &slot;
    }
    SpawnStateSlot& slot = freeSlot ? *freeSlot : *oldest;
    slot.state = SpawnRuntimeState();
    slot.state.guid = guid;
    slot.state.used = 1;
    slot.lastUse = ++spawnStateClock_;
    return slot.state;
}

void World::applySpawnState(Entity& e, const SpawnRuntimeState& st, uint32_t nowMs) {
    (void)nowMs;
    e.dead = st.dead != 0;
    e.looted = st.looted != 0;
    e.lootMoney = st.money;
    e.lootCount = std::min<uint8_t>(st.lootCount, kMaxLoot);
    for (int i = 0; i < e.lootCount; ++i) e.loot[i] = st.loot[(size_t)i];
    e.respawnAtMs = st.respawnAtMs;
    if (e.dead) {
        e.hp = 0;
        e.aiState = 4;
        e.victim = e.target = 0;
    }
}

void World::saveEntityState(Entity& e) {
    if (e.objType != 3 || !e.guid) return;
    const uint32_t spawnGuid = (uint32_t)(e.guid & 0xFFFFFFFFu);
    if (!spawnGuid) return;
    if (!e.dead && !e.looted && !e.lootCount && !e.respawnAtMs) {
        if (SpawnRuntimeState* st = findSpawnState(spawnGuid)) *st = SpawnRuntimeState();
        return;
    }
    SpawnRuntimeState& st = ensureSpawnState(spawnGuid);
    st.dead = e.dead ? 1 : 0;
    st.looted = e.looted ? 1 : 0;
    st.respawnAtMs = e.respawnAtMs;
    st.money = e.lootMoney;
    st.lootCount = std::min<uint8_t>(e.lootCount, kMaxLoot);
    for (int i = 0; i < st.lootCount; ++i) st.loot[(size_t)i] = e.loot[(size_t)i];
}

void World::updateStreaming(uint32_t nowMs) {
    if (!data_ || !data_->streamed || !data_->pack || !player_) return;
    Entity& p = *player_;
    const float moved = std::sqrt((p.x - lastStreamX_) * (p.x - lastStreamX_) +
                                  (p.y - lastStreamY_) * (p.y - lastStreamY_));
    if (lastStreamMs_ && nowMs - lastStreamMs_ < 250 && moved < 32.0f) return;

    const auto t0 = std::chrono::steady_clock::now();
    lastStreamMs_ = nowMs;
    lastStreamX_ = p.x;
    lastStreamY_ = p.y;
    ++streamStats_.updates;

    std::string err;
    if (!data_->pack->ensureAround(mapId_, p.x, p.y, 1, err)) return;
    data_->pack->evictFar(p.x, p.y, 3000.0f);
    data_->pack->collectSpawns(mapId_, streamCandidates_);
    streamStats_.peakResidentSpawns = std::max<uint32_t>(streamStats_.peakResidentSpawns,
                                                         (uint32_t)streamCandidates_.size());
    std::sort(streamCandidates_.begin(), streamCandidates_.end(), [&](const Spawn& a, const Spawn& b) {
        const float ax = a.x - p.x, ay = a.y - p.y;
        const float bx = b.x - p.x, by = b.y - p.y;
        return ax * ax + ay * ay < bx * bx + by * by;
    });

    constexpr uint32_t kCapacity = kMaxEntities - 5;
    constexpr float kActivateDist = 300.0f;
    constexpr float kDeactivateDist = 420.0f;

    // The desired set is the nearest spawns that can be represented by the current pool. A
    // dead+already-looted spawn is skipped until its respawn timer expires.
    std::vector<Spawn> desired;
    desired.reserve(kCapacity);
    for (const Spawn& s : streamCandidates_) {
        if (desired.size() >= kCapacity) break;
        const uint32_t sg = s.guid ? s.guid : (s.entry ^ (uint32_t)desired.size());
        const float dx = s.x - p.x, dy = s.y - p.y;
        if (dx * dx + dy * dy > kActivateDist * kActivateDist) break;
        if (SpawnRuntimeState* st = findSpawnState(sg)) {
            if (st->dead && st->looted && st->respawnAtMs > nowMs) continue;
            if (st->dead && st->respawnAtMs <= nowMs) *st = SpawnRuntimeState();
        }
        desired.push_back(s);
    }

    uint32_t active = 0;
    for (Entity& e : pool_) if (e.used && e.objType == 3) ++active;

    for (Entity& e : pool_) {
        if (!e.used || e.objType != 3) continue;
        const uint32_t sg = (uint32_t)(e.guid & 0xFFFFFFFFu);
        bool wanted = false;
        for (const Spawn& s : desired)
            if ((s.guid ? s.guid : (s.entry ^ 0)) == sg) { wanted = true; break; }
        const float dx = e.x - p.x, dy = e.y - p.y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        const bool combat = e.victim != 0 || (e.lastAttacker != 0 && nowMs - e.lastDamageMs < 5000);
        const bool far = dist > kDeactivateDist;
        const bool replace = !wanted && (active >= kCapacity || dist > kActivateDist);
        if (combat || (!far && !replace)) continue;
        saveEntityState(e);
        e = Entity();
        --active;
        ++streamStats_.deactivations;
    }

    for (const Spawn& s : desired) {
        if (active >= kCapacity) break;
        const uint32_t sg = s.guid ? s.guid : (s.entry ^ 0);
        const uint64_t guid = 0xF130000000000000ull | (uint64_t)sg;
        if (entity(guid)) continue;
        SpawnRuntimeState* st = findSpawnState(sg);
        if (st && st->dead && st->looted && st->respawnAtMs > nowMs) continue;
        spawnCreature(s, nowMs, 0);
        if (Entity* e = entity(guid)) {
            if (st) applySpawnState(*e, *st, nowMs);
            ++active;
            ++streamStats_.activations;
        }
    }

    if (const RegionInfo* region = data_->pack->regionForPoint(mapId_, p.x, p.y)) {
        if (region->zoneId && region->zoneId != zoneId_) {
            zoneId_ = region->zoneId;
            emit(SimEvent::ZoneChanged, p.guid, 0, 0, (int32_t)zoneId_);
        }
    }

    streamStats_.activeCreatures = active;
    uint32_t states = 0;
    if (spawnStates_)
        for (int i = 0; i < kMaxSpawnStates; ++i) if (spawnStates_[i].state.used) ++states;
    streamStats_.stateEntries = states;
    const auto t1 = std::chrono::steady_clock::now();
    streamStats_.lastUpdateUs = (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    streamStats_.maxUpdateUs = std::max(streamStats_.maxUpdateUs, streamStats_.lastUpdateUs);
}

// ---------------------------------------------------------------- events
void World::emit(uint8_t type, uint64_t a, uint64_t b, uint32_t spell, int32_t value, uint8_t school, uint8_t flags) {
    if (eventCount_ >= kMaxEvents) return;
    SimEvent& ev = events_[eventCount_++];
    ev = SimEvent();
    ev.type = type;
    ev.a = a;
    ev.b = b;
    ev.spell = spell;
    ev.value = value;
    ev.school = school;
    ev.flags = flags;
}

void World::emitText(uint8_t type, uint64_t a, const char* text) {
    if (eventCount_ >= kMaxEvents) return;
    SimEvent& ev = events_[eventCount_++];
    ev = SimEvent();
    ev.type = type;
    ev.a = a;
    if (text) {
        std::strncpy((char*)ev.text, text, sizeof(ev.text) - 1);
        ev.text[sizeof(ev.text) - 1] = 0;
    }
}

// ---------------------------------------------------------------- geometry / hostility
float World::distance(const Entity& a, const Entity& b) const {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool World::inMeleeRange(const Entity& a, const Entity& b) const {
    return dist2d(a.x, a.y, b.x, b.y) <= kMeleeReach + a.boundingRadius + b.boundingRadius;
}

bool World::hostileTowards(const Entity& a, const Entity& b) const {
    if (a.guid == b.guid || a.dead || b.dead) return false;
    if (a.npcFlags & 3u) return false;          // gossip / quest NPCs are never hostile in this subset
    if (b.npcFlags & 3u) return false;
    if (a.faction == 0 || b.faction == 0) return false;
    return data_ && data_->hostile(a.faction, b.faction);
}

int World::alivePartyMembers() const {
    int n = player_ && player_->alive() ? 1 : 0;
    for (int i = 0; i < kMaxParty; ++i) {
        const Entity* b = bots_[i];
        if (b && b->alive() && companionInParty(i)) ++n;
    }
    return n;
}

int World::injuredPartyMembers(int belowPercent) const {
    int n = 0;
    auto hurt = [&](const Entity* e) {
        return e && e->alive() && e->maxHp && (int)(e->hp * 100 / (int32_t)e->maxHp) < belowPercent;
    };
    if (hurt(player_)) ++n;
    for (int i = 0; i < kMaxParty; ++i)
        if (companionInParty(i) && hurt(bots_[i])) ++n;
    return n;
}

float World::partyHealthFraction() const {
    int64_t hp = 0, max = 0;
    auto add = [&](const Entity* e) {
        if (!e || !e->alive()) return;
        hp += e->hp; max += e->maxHp;
    };
    add(player_);
    for (int i = 0; i < kMaxParty; ++i)
        if (companionInParty(i)) add(bots_[i]);
    return max ? (float)hp / (float)max : 0.0f;
}

float World::lowestPartyHealthFraction(uint64_t* who) const {
    float best = 1.0f;
    uint64_t at = 0;
    auto add = [&](const Entity* e) {
        if (!e || !e->alive() || !e->maxHp) return;
        const float f = (float)e->hp / (float)e->maxHp;
        if (f < best) { best = f; at = e->guid; }
    };
    add(player_);
    for (int i = 0; i < kMaxParty; ++i)
        if (companionInParty(i)) add(bots_[i]);
    if (who) *who = at;
    return best;
}

int World::nearbyHostileCount(const Entity& around, float range) const {
    int n = 0;
    for (const Entity& e : pool_)
        if (e.used && e.objType == 3 && e.alive() && hostileTowards(around, e) &&
            dist2d(around.x, around.y, e.x, e.y) <= range)
            ++n;
    return n;
}

uint64_t World::lowestHealthEnemy(const Entity& around, float range) const {
    uint64_t bestGuid = 0;
    int32_t bestHp = 0x7FFFFFFF;
    float bestD = 1e9f;
    for (const Entity& e : pool_) {
        if (!e.used || e.objType != 3 || !e.alive() || !hostileTowards(around, e)) continue;
        const float d = dist2d(around.x, around.y, e.x, e.y);
        if (d > range) continue;
        if (e.hp < bestHp || (e.hp == bestHp && d < bestD)) { bestHp = e.hp; bestD = d; bestGuid = e.guid; }
    }
    return bestGuid;
}

// ---------------------------------------------------------------- threat
bool World::addThreat(Entity& target, uint64_t who, int32_t amount) {
    if (!who || amount <= 0 || target.dead) return false;
    for (uint8_t i = 0; i < target.threatCount; ++i)
        if (target.threat[i].who == who) {
            target.threat[i].value += amount;
            target.lastThreatMs = now_;
            return true;
        }
    if (target.threatCount < kMaxThreat) {
        target.threat[target.threatCount++] = Entity::ThreatEntry{who, amount};
        target.lastThreatMs = now_;
        return true;
    }
    // Replace the weakest entry if this one is stronger.
    uint8_t weakest = 0;
    for (uint8_t i = 1; i < target.threatCount; ++i)
        if (target.threat[i].value < target.threat[weakest].value) weakest = i;
    if (target.threat[weakest].value < amount) {
        target.threat[weakest] = Entity::ThreatEntry{who, amount};
        target.lastThreatMs = now_;
        return true;
    }
    return false;
}

int32_t World::threatOf(const Entity& target, uint64_t who) const {
    for (uint8_t i = 0; i < target.threatCount; ++i)
        if (target.threat[i].who == who) return target.threat[i].value;
    return 0;
}

void World::taunt(Entity& target, uint64_t who) {
    int32_t top = 0;
    for (uint8_t i = 0; i < target.threatCount; ++i) top = std::max(top, target.threat[i].value);
    addThreat(target, who, top + 1 - threatOf(target, who));
    const uint64_t before = target.victim;
    target.victim = who;
    target.target = who;
    emit(SimEvent::ThreatChanged, who, target.guid, 0, top + 1);
    // The tank pulled a creature off the healer: a verified protection event.
    const Entity* healer = bot(1);
    const Entity* tank = bot(0);
    if (healer && tank && before == healer->guid && who == tank->guid && healer->guid != tank->guid)
        aiEvent(AiProtected, tank, healer, (int32_t)healer->botIndex + 1, target.entry);
}

uint64_t World::highestThreatTarget(const Entity& e) const {
    uint64_t best = 0;
    int32_t bestV = -1;
    for (uint8_t i = 0; i < e.threatCount; ++i) {
        const Entity* who = entity(e.threat[i].who);
        if (!who || !who->alive()) continue;
        if (who->bot && !companionInParty(who->botIndex)) continue;
        if (e.threat[i].value > bestV) { bestV = e.threat[i].value; best = e.threat[i].who; }
    }
    return best;
}

void World::updateThreatDecay(uint32_t nowMs) {
    for (Entity& e : pool_) {
        if (!e.used || e.objType != 3) continue;
        uint8_t out = 0;
        for (uint8_t i = 0; i < e.threatCount; ++i) {
            const Entity* who = entity(e.threat[i].who);
            if (!who || !who->alive() || dist2d(e.x, e.y, who->x, who->y) > 60.0f) continue;
            if (who->bot && !companionInParty(who->botIndex)) continue;
            e.threat[out++] = e.threat[i];
        }
        e.threatCount = out;
        // A creature that has been out of combat for a while forgets its table.
        if (!e.victim && nowMs - e.lastDamageMs > 8000) e.threatCount = 0;
    }
}

// ---------------------------------------------------------------- position
void World::applyGround(Entity& e) {
    if (!groundFn_) return;
    float z = e.z;
    if (groundFn_(e.x, e.y, e.z, &z)) e.z = z;
}

void World::setPosition(Entity& e, float x, float y, float z, float o) {
    e.x = x; e.y = y; e.z = z; e.o = o;
    if (!e.self && !e.bot) { e.homeX = x; e.homeY = y; e.homeZ = z; e.homeO = o; }
}

void World::teleportTo(uint32_t mapId, float x, float y, float z, float o, uint32_t nowMs) {
    if (!player_) return;
    // Preserve killed/looted state for every old-map creature before dropping the pool.
    for (Entity& e : pool_) {
        if (e.used && e.objType == 3) {
            saveEntityState(e);
            e = Entity();
        }
    }
    mapId_ = mapId;
    zoneId_ = 0;
    lastStreamMs_ = 0;
    lastStreamX_ = lastStreamY_ = 0;
    streamCandidates_.clear();
    setPosition(*player_, x, y, z, o);
    player_->homeX = x; player_->homeY = y; player_->homeZ = z; player_->homeO = o;
    player_->victim = player_->target = 0;
    player_->castSpell = 0;
    for (int i = 0; i < kMaxParty; ++i) {
        if (!companionInParty(i)) continue;
        Entity* b = bots_[(size_t)i];
        if (!b) continue;
        const float a = (float)i * 1.5708f + 1.2f;
        setPosition(*b, x + std::cos(a) * 3.5f, y + std::sin(a) * 3.5f, z, o);
        b->homeX = b->x; b->homeY = b->y; b->homeZ = b->z;
        b->victim = b->target = 0;
        b->castSpell = 0;
    }
    streamStats_.activeCreatures = 0;
    updateStreaming(nowMs);
}

void World::moveEntity(Entity& e, float tx, float ty, uint32_t nowMs, float stopAt) {
    (void)nowMs;
    e.moveX = tx;
    e.moveY = ty;
    e.moveStopAt = stopAt;
    e.moving = true;
    e.moveTargetValidUntil = now_ + 2000;
}

void World::moveToward(Entity& e, float tx, float ty, uint32_t nowMs, float stopAt) {
    const float dx = tx - e.x, dy = ty - e.y;
    const float d = std::sqrt(dx * dx + dy * dy);
    if (d <= stopAt || d < 0.01f) { e.moving = false; return; }
    const float step = e.speed * ((float)kSimStepMs / 1000.0f);
    const float k = std::min(1.0f, step / d);
    e.x += dx * k;
    e.y += dy * k;
    e.o = angleTo(e.x, e.y, tx, ty);
    e.moving = true;
    (void)nowMs;
    applyGround(e);
}

// ---------------------------------------------------------------- combat actions
bool World::startAttack(Entity& actor, uint64_t targetGuid, uint32_t nowMs) {
    (void)nowMs;
    if (!actor.alive()) return false;
    Entity* t = entity(targetGuid);
    if (!t || !t->alive() || t->guid == actor.guid) return false;
    if (actor.bot || actor.self) {
        if (!hostileTowards(actor, *t)) return false;
    }
    actor.victim = t->guid;
    actor.target = t->guid;
    if (!actor.nextSwingMs) actor.nextSwingMs = now_ + kSwingWindupMs;
    addThreat(*t, actor.guid, 1);
    if (t->victim == 0) {
        t->victim = actor.guid;
        t->target = actor.guid;
        if (t->objType == 3) t->aiState = 1;
    }
    emit(SimEvent::AttackStarted, actor.guid, t->guid, 0, 0);
    if (actor.bot && actor.botIndex == 0) sayPhrase(0, ChatThreat);
    return true;
}

void World::stopAttack(Entity& actor, uint32_t nowMs) {
    (void)nowMs;
    if (!actor.victim) return;
    emit(SimEvent::AttackStopped, actor.guid, actor.victim, 0, 0);
    actor.victim = 0;
    actor.target = 0;
}

uint32_t World::cooldownLeft(const Entity& e, uint32_t spell, uint32_t nowMs) const {
    for (uint8_t i = 0; i < e.cooldownCount; ++i)
        if (e.cooldowns[i].spell == spell)
            return e.cooldowns[i].endMs > nowMs ? e.cooldowns[i].endMs - nowMs : 0;
    return 0;
}

bool World::knowsSpell(const Entity& e, uint32_t spell) const {
    for (uint8_t i = 0; i < e.spellCount; ++i)
        if (e.spells[i] == spell) return true;
    return false;
}

bool World::hasAura(const Entity& e, uint32_t spell) const {
    for (uint8_t i = 0; i < e.auraCount; ++i)
        if (e.auras[i].spell == spell) return true;
    return false;
}

void World::addAura(Entity& e, const Aura& a) {
    for (uint8_t i = 0; i < e.auraCount; ++i)
        if (e.auras[i].spell == a.spell) {
            e.auras[i] = a;
            emit(SimEvent::AuraApplied, e.guid, a.caster, a.spell, (int32_t)(a.endMs - now_), a.school, i);
            return;
        }
    if (e.auraCount >= kMaxAuras) e.auraCount = kMaxAuras - 1;   // replace the last one
    const uint8_t slot = e.auraCount;
    e.auras[e.auraCount++] = a;
    emit(SimEvent::AuraApplied, e.guid, a.caster, a.spell, (int32_t)(a.endMs - now_), a.school, slot);
}

void World::removeAura(Entity& e, int index) {
    if (index < 0 || index >= e.auraCount) return;
    emit(SimEvent::AuraRemoved, e.guid, 0, e.auras[index].spell, index);
    for (int i = index; i + 1 < e.auraCount; ++i) e.auras[i] = e.auras[i + 1];
    --e.auraCount;
}

bool World::tryCast(Entity& actor, uint32_t spellId, uint64_t targetGuid, uint32_t nowMs) {
    if (!data_ || !actor.alive()) return false;
    const SpellDef* s = data_->spell(spellId);
    if (!s) return false;
    if (actor.castSpell) { emit(SimEvent::CastFailed, actor.guid, 0, spellId, 0, 0, 1); return false; }
    if (actor.gcdEndMs > nowMs && s->kind != SpellKind::Melee) {
        emit(SimEvent::CastFailed, actor.guid, 0, spellId, 0, 0, 2);
        return false;
    }
    if (cooldownLeft(actor, spellId, nowMs) > 0) {
        emit(SimEvent::CastFailed, actor.guid, 0, spellId, 0, 0, 3);
        return false;
    }
    if (s->powerCost > 0) {
        if (actor.power < (int32_t)s->powerCost) {
            emit(SimEvent::CastFailed, actor.guid, 0, spellId, 0, 0, 4);
            return false;
        }
    }
    Entity* target = entity(targetGuid);
    if (s->friendly) {
        if (!target || !target->alive() || !(target->self || target->bot)) target = &actor;
        if (!target->alive()) {
            emit(SimEvent::CastFailed, actor.guid, targetGuid, spellId, 0, 0, 5);
            return false;
        }
    } else if (s->kind == SpellKind::Buff) {
        target = &actor;   // self buffs in this subset (Battle Shout): never on the selected enemy
    } else if (s->kind == SpellKind::Taunt) {
        if (!target) target = &actor;
    }
    if (!target) {
        emit(SimEvent::CastFailed, actor.guid, targetGuid, spellId, 0, 0, 6);
        return false;
    }
    const float maxRange = s->maxRange > 0 ? s->maxRange : kMeleeReach;
    const float d = dist2d(actor.x, actor.y, target->x, target->y);
    if (d > maxRange + target->boundingRadius || d < s->minRange) {
        emit(SimEvent::CastFailed, actor.guid, target->guid, spellId, 0, 0, 7);
        return false;
    }
    if (!s->friendly && s->kind != SpellKind::Buff && s->kind != SpellKind::Heal &&
        !hostileTowards(actor, *target) && !target->self && !target->bot) {
        emit(SimEvent::CastFailed, actor.guid, target->guid, spellId, 0, 0, 8);
        return false;
    }

    if (s->powerCost > 0) {
        actor.power -= (int32_t)s->powerCost;
        emit(SimEvent::PowerChanged, actor.guid, 0, 0, actor.power);
    }
    const uint32_t cd = s->cooldownMs ? s->cooldownMs : s->categoryCooldownMs;
    if (cd) {
        bool stored = false;
        for (uint8_t i = 0; i < actor.cooldownCount; ++i)
            if (actor.cooldowns[i].spell == spellId) {
                actor.cooldowns[i].endMs = nowMs + cd;
                actor.cooldowns[i].lengthMs = cd;
                stored = true;
            }
        if (!stored && actor.cooldownCount < kMaxCooldowns)
            actor.cooldowns[actor.cooldownCount++] = Cooldown{spellId, nowMs + cd, cd};
    }
    if (s->kind != SpellKind::Melee && spellId != 6603) actor.gcdEndMs = nowMs + kGcdMs;

    actor.castTarget = target->guid;
    actor.target = target->guid;
    if (s->castMs > 0) {
        actor.castSpell = spellId;
        actor.castStartMs = nowMs;
        actor.castEndMs = nowMs + s->castMs;
        actor.castInterruptible = actor.objType == 3 ? 1 : 0;
        emit(SimEvent::CastStarted, actor.guid, target->guid, spellId, (int32_t)s->castMs, s->school);
        return true;
    }
    actor.castSpell = spellId;
    actor.castStartMs = nowMs;
    actor.castEndMs = nowMs;
    finishCast(actor, nowMs);
    return true;
}

void World::cancelCast(Entity& e, uint8_t reason, uint32_t nowMs) {
    if (!e.castSpell) return;
    emit(SimEvent::CastFailed, e.guid, e.castTarget, e.castSpell, reason, 0, 0);
    e.castSpell = 0;
    e.castEndMs = e.castStartMs = 0;
    e.castTarget = 0;
    (void)nowMs;
}

void World::finishCast(Entity& e, uint32_t nowMs) {
    (void)nowMs;
    const uint32_t spellId = e.castSpell;
    const uint64_t targetGuid = e.castTarget;
    e.castSpell = 0;
    e.castEndMs = e.castStartMs = 0;
    e.castTarget = 0;
    const SpellDef* s = data_ ? data_->spell(spellId) : nullptr;
    if (!s) { emit(SimEvent::CastFailed, e.guid, 0, spellId, 0, 0, 9); return; }
    Entity* t = entity(targetGuid);
    if ((!t || !t->alive()) && s->friendly) t = &e;
    if (!t || (!t->alive() && s->kind != SpellKind::Buff)) {
        emit(SimEvent::CastFailed, e.guid, targetGuid, spellId, 0, 0, 10);
        return;
    }
    emit(SimEvent::CastFinished, e.guid, t->guid, spellId, 0, s->school);

    switch (s->kind) {
        case SpellKind::Melee:
        case SpellKind::Damage: {
            int32_t dmg = rng_.range(s->amountMin, s->amountMax);
            applyDamage(e, *t, dmg, spellId, s->school, now_);
            if (s->threatBonus) addThreat(*t, e.guid, s->threatBonus);
            if (s->startsAutoAttack) startAttack(e, t->guid, now_);
            break;
        }
        case SpellKind::Heal:
            applyHeal(e, *t, rng_.range(s->amountMin, s->amountMax), spellId, now_);
            break;
        case SpellKind::Dot: {
            Aura a;
            a.spell = spellId;
            a.caster = e.guid;
            a.kind = (uint8_t)SpellKind::Dot;
            a.school = s->school;
            a.amount = rng_.range(s->amountMin, s->amountMax);
            a.endMs = now_ + s->durationMs;
            a.nextTickMs = now_ + (s->tickMs ? s->tickMs : 2000);
            addAura(*t, a);
            break;
        }
        case SpellKind::Buff: {
            Aura a;
            a.spell = spellId;
            a.caster = e.guid;
            a.kind = (uint8_t)SpellKind::Buff;
            a.school = s->school;
            a.endMs = s->durationMs ? now_ + s->durationMs : 0;
            a.nextTickMs = 0;
            addAura(*t, a);
            break;
        }
        case SpellKind::Taunt:
            taunt(*t, e.guid);
            break;
        case SpellKind::Interrupt:
            if (t->castSpell) {
                cancelCast(*t, 35, now_);   // SPELL_FAILED_INTERRUPTED
                emit(SimEvent::Message, e.guid, t->guid, spellId, 0);
            }
            break;
    }
}

void World::applyDamage(Entity& src, Entity& dst, int32_t amount, uint32_t spell, uint8_t school, uint32_t nowMs) {
    if (!dst.alive() || amount <= 0) return;
    int32_t dmg = amount;
    if (dst.armor > 0 && school == 0) dmg = dmg - dmg * (int32_t)dst.armor / (int32_t)(dst.armor + 400);
    if (spell == 0 && dst.blockPct > 0 && (int32_t)rng_.below(100) < (int32_t)dst.blockPct)
        dmg = std::max<int32_t>(1, dmg - (int32_t)dst.blockValue);
    if (dmg < 1) dmg = 1;
    dst.hp -= dmg;
    dst.lastDamageMs = nowMs;
    if (src.objType == 3 && dst.objType != 3) dst.lastAttacker = src.guid;
    dst.incomingDamage = std::min<int32_t>(dst.incomingDamage + dmg, 100000);
    if (dst.powerType == 1 && dst.alive())   // rage from being hit
        dst.power = std::min<int32_t>(dst.power + 5, (int32_t)dst.maxPower);
    emit(SimEvent::Damage, src.guid, dst.guid, spell, dmg, school);
    // Verified damage for the AI layers. Only party-involved hits are published; the ring is
    // bounded, so a 56-entity brawl cannot grow memory.
    if (dst.bot || dst.self) aiEvent(AiDamageTaken, &src, &dst, dmg);
    else if (src.bot || src.self) aiEvent(AiDamageDealt, &src, &dst, dmg);
    if (dst.hp <= 0) { dst.hp = 0; onDeath(dst, src, nowMs); return; }
    if (dst.objType == 3 && src.guid) {
        addThreat(dst, src.guid, dmg);
        if (!dst.victim && hostileTowards(dst, src)) {
            dst.victim = src.guid;
            dst.target = src.guid;
            dst.aiState = 1;
        }
    }
    // A unit that is hit by a spell interrupts its own creature filler cast.
    if (dst.objType == 3 && dst.castSpell && dst.castInterruptible) cancelCast(dst, 35, nowMs);
}

void World::applyHeal(Entity& src, Entity& dst, int32_t amount, uint32_t spell, uint32_t nowMs) {
    if (!dst.alive() || amount <= 0) return;
    const int32_t before = dst.hp;
    dst.hp = std::min<int32_t>(dst.hp + amount, (int32_t)dst.maxHp);
    const int32_t healed = dst.hp - before;
    emit(SimEvent::Heal, src.guid, dst.guid, spell, healed, 0);
    if (healed > 0 && (src.bot || src.self)) {
        const int32_t pctBefore = dst.maxHp ? before * 100 / (int32_t)dst.maxHp : 100;
        const int32_t pctAfter = dst.maxHp ? dst.hp * 100 / (int32_t)dst.maxHp : 100;
        if (pctBefore < 20 && pctAfter >= 40) {
            const int srcIndex = src.bot ? (int)src.botIndex + 1 : 0;
            aiEvent(AiRescue, &src, &dst, srcIndex, spell);
        }
        aiEvent(AiHeal, &src, &dst, healed, spell);
    }
    // Healing threat: half of the effective heal, on every creature that already has the healed
    // unit on its threat table (the vanilla "healers pull aggro" rule, simplified).
    for (Entity& e : pool_) {
        if (!e.used || e.objType != 3 || e.dead) continue;
        if (threatOf(e, dst.guid) > 0 || e.victim == dst.guid) addThreat(e, src.guid, healed / 2 + 1);
    }
    (void)nowMs;
}

void World::resolveSwing(Entity& a, Entity& b, uint32_t nowMs) {
    if (!a.alive() || !b.alive()) { a.victim = 0; return; }
    if (!inMeleeRange(a, b)) return;
    if (a.stunnedUntilMs > nowMs) return;
    a.o = angleTo(a.x, a.y, b.x, b.y);
    a.nextSwingMs = nowMs + a.attackMs;
    if ((int32_t)rng_.below(100) < kMissChancePct) {
        emit(SimEvent::Damage, a.guid, b.guid, 0, 0, 0, 1);   // miss
        return;
    }
    int32_t dmg = rng_.range((int32_t)a.dmgMin, (int32_t)a.dmgMax);
    const bool crit = (int32_t)rng_.below(100) < (int32_t)a.critPct;
    if (crit) dmg *= 2;
    applyDamage(a, b, dmg, 0, 0, nowMs);
    if (a.powerType == 1 && a.alive())   // rage from landing a swing
        a.power = std::min<int32_t>(a.power + 12, (int32_t)a.maxPower);
    if (crit) {
        // Mark the last damage event as a critical for the HUD.
        for (int i = eventCount_ - 1; i >= 0; --i)
            if (events_[i].type == SimEvent::Damage && events_[i].a == a.guid && events_[i].b == b.guid) {
                events_[i].flags |= 2;
                break;
            }
    }
}

void World::onDeath(Entity& e, Entity& killer, uint32_t nowMs) {
    e.dead = true;
    e.hp = 0;
    e.victim = 0;
    e.target = 0;
    e.castSpell = 0;
    e.auraCount = 0;
    e.cooldownCount = 0;
    e.gcdEndMs = 0;
    e.aiState = 4;
    e.threatCount = 0;
    e.moving = false;
    if (e.netMoveState == 1) e.netMoveState = 2;   // the client gets one stop at the death spot
    emit(SimEvent::Death, e.guid, killer.guid, 0, 0);
    if (e.bot) {
        aiEvent(AiBotDied, &killer, &e);
    } else if (e.self) {
        aiEvent(AiPlayerDied, &killer, &e);
    } else if (e.objType == 3 && (killer.self || killer.bot)) {
        if (e.rank > 0 || e.maxHp >= 600) aiEvent(AiBossDefeated, &killer, &e, 0, e.entry);
    }
    if (e.objType == 3) {
        rollLoot(e);
        if (const CreatureTemplate* t = data_ ? data_->creature(e.entry) : nullptr) {
            if (killer.self || killer.bot) {
                addXp(*player_, t->xp, nowMs);
                // Quest progress for every accepted kill quest.
                for (QuestLogEntry& q : questLog_) {
                    const QuestDef* qd = nullptr;
                    for (const QuestDef& d : data_->quests) if (d.id == q.id) qd = &d;
                    if (!qd || qd->objective.kind != 0 || qd->objective.target != e.entry) continue;
                    if (q.complete) continue;
                    if (q.kills[0] < qd->objective.count) ++q.kills[0];
                    emit(SimEvent::QuestProgress, player_->guid, q.id, 0, q.kills[0]);
                    if (q.kills[0] >= qd->objective.count) {
                        q.complete = true;
                        emit(SimEvent::QuestComplete, player_->guid, q.id, 0, q.kills[0]);
                    }
                }
            }
        }
        const Spawn* spawn = nullptr;
        if (data_) {
            const uint32_t low = (uint32_t)(e.guid & 0xFFFFFF);
            if (low >= 1 && low <= data_->spawns.size()) spawn = &data_->spawns[low - 1];
        }
        e.respawnAtMs = nowMs + (spawn ? spawn->respawnMs : 30000u);
        if (e.respawnAtMs < nowMs + 5000) e.respawnAtMs = nowMs + 5000;
        // P6-D: smart/autonomous modes distribute eligible drops now; manual mode leaves everything
        // for the player's loot window. Claimed slots disappear from the window.
        if (loot_.mode != 0) distributeLoot(e, nowMs);
        int left = 0;
        for (int i = 0; i < e.lootCount; ++i) left += e.loot[(size_t)i].taken ? 0 : 1;
        emit(SimEvent::LootReady, e.guid, killer.guid, 0, left);
    } else if (e.bot) {
        e.recoveringUntilMs = nowMs + 10000;
        e.respawnAtMs = nowMs + 10000;
        if (e.botIndex >= 0) sayPhrase(e.botIndex, ChatBotDied);
    } else if (e.self) {
        e.respawnAtMs = 0;   // the player releases the spirit / reclaims the corpse
        if (alivePartyMembers() == 0) sayPhrase(1, ChatWipe);
    }
}

void World::respawn(Entity& e, uint32_t nowMs) {
    (void)nowMs;
    e.dead = false;
    e.hp = (int32_t)e.maxHp;
    e.power = (int32_t)e.maxPower;
    e.auraCount = 0;
    e.threatCount = 0;
    e.victim = e.target = 0;
    e.castSpell = 0;
    e.nextSwingMs = 0;
    e.respawnAtMs = 0;
    e.lastAttacker = 0;
    e.lootCount = 0;
    e.lootMoney = 0;
    e.looted = false;
    e.aiState = 0;
    e.x = e.homeX; e.y = e.homeY; e.z = e.homeZ; e.o = e.homeO;
    if (e.bot) {
        // Companions come back beside the player, not at the creature's spawn.
        if (player_) { e.x = player_->x - 2.0f; e.y = player_->y - 2.0f; e.z = player_->z; }
        e.recoveringUntilMs = 0;
    }
    e.netMoveState = 1;   // make the next movement update send a "stop" at the new place
    e.moving = false;
    applyGround(e);
    emit(SimEvent::Respawn, e.guid, 0, 0, 0);
    if (e.bot || e.self) aiEvent(AiResurrected, &e, nullptr);
}

void World::rollLoot(Entity& e) {
    e.lootCount = 0;
    e.lootMoney = 0;
    e.looted = false;
    const CreatureTemplate* t = data_ ? data_->creature(e.entry) : nullptr;
    if (!t || !t->lootId) return;
    const LootTable* lt = data_->lootTable(t->lootId);
    if (!lt) return;
    if (lt->moneyMax > lt->moneyMin) e.lootMoney = (uint32_t)rng_.range((int32_t)lt->moneyMin, (int32_t)lt->moneyMax);
    else e.lootMoney = lt->moneyMin;
    for (const LootItem& li : lt->items) {
        if (e.lootCount >= kMaxLoot) break;
        uint32_t chance = li.chance;
        // P6-C: the rate applies only to ordinary equipment drops. Quest items, materials,
        // consumables, guaranteed entries (10000) and scripted loot keep their original chance,
        // and a successful roll still yields exactly one item.
        if (li.category == 0 && chance > 0 && chance < 10000) {
            chance = (uint32_t)std::min<uint32_t>(10000, (uint32_t)((uint64_t)chance * loot_.equipmentRatePct / 100u));
        }
        if ((uint32_t)rng_.below(10000) >= chance) continue;
        LootSlotState& s = e.loot[e.lootCount];
        s = LootSlotState();
        s.item = li.item;
        s.count = (uint16_t)rng_.range(li.minCount, li.maxCount);
        s.category = li.category;
        if (const ItemTemplate* it = data_->item(li.item)) {
            s.quality = (uint8_t)std::min<uint32_t>(it->quality, 5);
            s.protectedItem = it->quality >= 3;   // rare/epic: player control by default
        }
        ++e.lootCount;
    }
}

// ---------------------------------------------------------------- loot / items / xp
bool World::openLoot(Entity& corpse, uint32_t nowMs, std::string* why) {
    (void)nowMs;
    if (!corpse.dead) { if (why) *why = "That creature is still alive."; return false; }
    if (corpse.looted) { if (why) *why = "There is nothing left to loot."; return false; }
    if (!player_) return false;
    // 8 yd instead of the strict 6 yd: a party fight can legitimately drag a kill two yards while
    // the companions keep it off the healer. Combat rules are unaffected.
    if (dist2d(player_->x, player_->y, corpse.x, corpse.y) > 8.0f) {
        if (why) *why = "You are too far away to loot that corpse.";
        return false;
    }
    return true;
}

bool World::takeLoot(Entity& corpse, int slot, uint32_t nowMs) {
    return claimLoot(corpse, slot, 0, nowMs);
}

uint32_t World::takeLootMoney(Entity& corpse, uint32_t nowMs) {
    const uint32_t m = corpse.lootMoney;
    corpse.lootMoney = 0;
    if (m) addMoneyToPlayer(m, nowMs);
    bool left = false;
    for (int i = 0; i < corpse.lootCount; ++i) left = left || !corpse.loot[(size_t)i].taken;
    if (!left) corpse.looted = true;
    return m;
}

void World::addMoneyToPlayer(uint32_t copper, uint32_t nowMs) {
    if (!player_ || !copper) return;
    player_->money += copper;
    profiles_[0].money = player_->money;
    emit(SimEvent::Looted, player_->guid, 0, 0, (int32_t)copper);
    (void)nowMs;
}

void World::addXp(Entity& e, uint32_t xp, uint32_t nowMs) {
    if (!e.self && !e.bot) return;
    if (!xp) return;
    e.levelXp += xp;
    emit(SimEvent::XpGain, e.guid, 0, 0, (int32_t)xp);
    bool leveled = false;
    while (e.nextLevelXp && e.levelXp >= e.nextLevelXp && e.level < 60) {
        e.levelXp -= e.nextLevelXp;
        ++e.level;
        e.nextLevelXp = xpForNextLevel(e.level);
        profiles_[0].baseMaxHp += 20;
        profiles_[0].baseMaxPower += 15;
        leveled = true;
        emit(SimEvent::LevelUp, e.guid, 0, 0, e.level);
    }
    CharacterProfile& p = profiles_[0];
    p.level = e.level;
    p.xp = e.levelXp;
    p.nextXp = e.nextLevelXp;
    if (leveled) {
        aiEvent(AiLevelUp, &e, nullptr, (int32_t)e.level);
        recalcStats(0);
        e.hp = (int32_t)e.maxHp;
        e.power = (int32_t)e.maxPower;
        syncCompanionLevels(nowMs);   // companions always share the player's level
    }
    p.maxHp = e.maxHp;
    p.maxPower = e.maxPower;
    p.hp = e.hp;
    p.power = e.power;
    (void)nowMs;
}

// ---------------------------------------------------------------- auras and regen
void World::tickAuras(Entity& e, uint32_t nowMs) {
    for (int i = 0; i < e.auraCount;) {
        Aura& a = e.auras[i];
        if (a.endMs && nowMs >= a.endMs) { removeAura(e, i); continue; }
        if (a.kind == (uint8_t)SpellKind::Dot && a.nextTickMs && nowMs >= a.nextTickMs) {
            a.nextTickMs = nowMs + 2000;
            const SpellDef* s = data_ ? data_->spell(a.spell) : nullptr;
            if (s && s->tickMs) a.nextTickMs = nowMs + s->tickMs;
            Entity* caster = entity(a.caster);
            if (caster && caster->alive()) applyDamage(*caster, e, a.amount, a.spell, a.school, nowMs);
            else if (e.alive()) {
                e.hp -= a.amount;
                emit(SimEvent::Damage, a.caster, e.guid, a.spell, a.amount, a.school);
                if (e.hp <= 0) { e.hp = 0; if (caster) onDeath(e, *caster, nowMs); else { e.dead = true; emit(SimEvent::Death, e.guid, 0, 0, 0); } }
            }
            // applyDamage may have changed auraCount through onDeath; re-check the slot.
            if (!e.alive()) return;
        }
        ++i;
    }
}

void World::tickRegen(Entity& e, uint32_t nowMs) {
    if (!e.alive()) return;
    const bool combat = e.victim != 0 || (nowMs - e.lastDamageMs < 5000);
    if (e.powerType == 0) {   // mana
        const int32_t gain = std::max<int32_t>(1, (int32_t)(e.maxPower / (combat ? 100 : 35)));
        if (e.power < (int32_t)e.maxPower) {
            e.power = std::min<int32_t>(e.power + gain, (int32_t)e.maxPower);
        }
    } else if (e.powerType == 3) {   // energy
        const int32_t gain = std::max<int32_t>(1, (int32_t)(e.maxPower / 10));
        if (e.power < (int32_t)e.maxPower) e.power = std::min<int32_t>(e.power + gain, (int32_t)e.maxPower);
    } else if (e.powerType == 1) {   // rage decays out of combat
        if (!combat && e.power > 0 && (nowMs / 2000) != ((nowMs - kSimStepMs) / 2000)) --e.power;
    }
    if (!combat && e.hp < (int32_t)e.maxHp) {
        const int32_t gain = std::max<int32_t>(1, (int32_t)(e.maxHp / 200));
        e.hp = std::min<int32_t>(e.hp + gain, (int32_t)e.maxHp);
    }
    if (e.incomingDamage > 0 && (nowMs % 1000) < kSimStepMs) e.incomingDamage = e.incomingDamage * 3 / 4;
}

// ---------------------------------------------------------------- creature AI
void World::selectCreatureTarget(Entity& e, uint32_t nowMs) {
    const uint64_t top = highestThreatTarget(e);
    if (top) {
        Entity* t = entity(top);
        if (t && t->alive()) { e.victim = top; e.target = top; return; }
    }
    // No threat: look for the nearest hostile party member inside the aggro radius.
    const CreatureTemplate* c = data_ ? data_->creature(e.entry) : nullptr;
    const float aggro = c ? std::max(4.0f, c->aggroRange) : 10.0f;
    Entity* best = nullptr;
    float bestD = aggro;
    auto consider = [&](Entity* p) {
        if (!p || !p->alive() || !hostileTowards(e, *p)) return;
        const float d = dist2d(e.x, e.y, p->x, p->y);
        if (d < bestD) { bestD = d; best = p; }
    };
    consider(player_);
    for (int i = 0; i < kMaxParty; ++i)
        if (companionInParty(i)) consider(bots_[i]);
    if (best) {
        e.victim = best->guid;
        e.target = best->guid;
        addThreat(e, best->guid, 10);
    }
    (void)nowMs;
}

void World::tickCreature(Entity& e, uint32_t nowMs) {
    if (e.dead) {
        if (e.respawnAtMs && nowMs >= e.respawnAtMs) respawn(e, nowMs);
        return;
    }
    // Evade: too far from home, or the target is unreachable for too long.
    if (e.victim) {
        Entity* t = entity(e.victim);
        if (!t || !t->alive()) { e.victim = e.target = 0; e.threatCount = 0; }
        else if (dist2d(e.x, e.y, e.homeX, e.homeY) > kEvadeDist ||
                 (dist2d(e.x, e.y, t->x, t->y) > kAggroLeash && nowMs - e.lastDamageMs > 5000)) {
            e.victim = e.target = 0;
            e.threatCount = 0;
            e.hp = (int32_t)e.maxHp;
            e.auraCount = 0;
            e.x = e.homeX; e.y = e.homeY; e.z = e.homeZ; e.o = e.homeO;
            e.aiState = 0;
            emit(SimEvent::ThreatChanged, e.guid, 0, 0, 0);
        }
    }
    if (!e.victim) selectCreatureTarget(e, nowMs);
    if (!e.victim) {
        // wander home slowly if displaced
        if (dist2d(e.x, e.y, e.homeX, e.homeY) > 1.0f) moveToward(e, e.homeX, e.homeY, nowMs, 0.5f);
        return;
    }
    Entity* t = entity(e.victim);
    if (!t || !t->alive()) { e.victim = e.target = 0; return; }
    e.o = angleTo(e.x, e.y, t->x, t->y);
    if (!inMeleeRange(e, *t)) {
        moveToward(e, t->x, t->y, nowMs, kMeleeReach * 0.9f);
        if (e.castSpell) cancelCast(e, 35, nowMs);
        return;
    }
    // In reach: use a creature ability occasionally (damage spells only in the sample data).
    if (e.nextAbilityMs && nowMs >= e.nextAbilityMs && e.spellCount && !e.castSpell) {
        const uint32_t sp = e.spells[(uint32_t)rng_.below(e.spellCount)];
        if (data_ && data_->spell(sp)) {
            const SpellDef* sd = data_->spell(sp);
            if (sd->kind == SpellKind::Damage || sd->kind == SpellKind::Dot || sd->kind == SpellKind::Melee)
                tryCast(e, sp, t->guid, nowMs);
        }
        e.nextAbilityMs = nowMs + 6000 + rng_.below(4000);
    }
}

// ---------------------------------------------------------------- step
void World::tickEntity(Entity& e, uint32_t nowMs, bool isPlayer) {
    if (!e.used) return;
    if (e.incomingDamage && (nowMs % 1000) < kSimStepMs) e.incomingDamage = e.incomingDamage * 3 / 4;
    tickAuras(e, nowMs);
    if (!e.used) return;
    if (!e.alive()) {
        if (e.objType == 3) tickCreature(e, nowMs);
        else if (e.bot && e.respawnAtMs && nowMs >= e.respawnAtMs) respawn(e, nowMs);
        return;
    }
    tickRegen(e, nowMs);
    if (e.castSpell && nowMs >= e.castEndMs) finishCast(e, nowMs);
    if (e.objType == 3) {
        tickCreature(e, nowMs);
    } else if (e.bot) {
        tickBot(e, nowMs);
        if (e.moving) moveToward(e, e.moveX, e.moveY, nowMs, e.moveStopAt);
    }
    // Auto-attack
    if (e.victim && e.alive()) {
        Entity* t = entity(e.victim);
        if (!t || !t->alive()) { e.victim = e.target = 0; }
        else if (nowMs >= e.nextSwingMs) resolveSwing(e, *t, nowMs);
    }
    (void)isPlayer;
}

void World::step(uint32_t nowMs) {
    if (data_ && data_->streamed && data_->pack && player_) updateStreaming(nowMs);
    if (!lastStepMs_) lastStepMs_ = nowMs;
    if (nowMs < lastStepMs_) lastStepMs_ = nowMs;   // a clock reset must not stall the world
    uint32_t steps = 0;
    while (nowMs - lastStepMs_ >= kSimStepMs && steps < 8) {
        lastStepMs_ += kSimStepMs;
        now_ = lastStepMs_;
        ++tick_;
        // Deterministic pool order: index order.
        for (Entity& e : pool_) tickEntity(e, now_, e.self);
        updateThreatDecay(now_);
        ++steps;
    }
    // Too far behind (a long loading screen): drop the backlog rather than run a burst of catch-up.
    if (nowMs - lastStepMs_ > 8 * kSimStepMs) lastStepMs_ = nowMs;
    now_ = nowMs;

    // Verified party-combat transition. This is a World fact, not a model guess.
    bool inCombat = player_ && player_->victim != 0;
    for (int i = 0; i < kMaxParty && !inCombat; ++i)
        if (companionInParty(i) && bots_[i] && bots_[i]->alive() && bots_[i]->victim) inCombat = true;
    if (inCombat != partyInCombat_) {
        partyInCombat_ = inCombat;
        aiEvent(inCombat ? AiCombatStarted : AiCombatEnded, player_, nullptr);
    }
}

// ---------------------------------------------------------------- semantic AI events
void World::aiEvent(uint8_t type, const Entity* src, const Entity* tgt, int32_t value,
                    uint32_t data, const char* text) {
    aiEvents_.setTime(now_);
    aiEvents_.publish(type, src ? src->guid : 0, tgt ? tgt->guid : 0, value, data, text);
}

bool World::sendEmote(int botIndex, uint32_t emoteId, uint32_t nowMs) {
    if (botIndex < 0 || botIndex >= kMaxParty) return false;
    Entity* b = bot(botIndex);
    if (!b || !b->alive()) return false;
    // Hard gate: only ids that this client can map to an animation (see emote_resolver).
    if (!isVerifiedEmote(emoteId)) return false;
    aiEvent(AiEmote, b, nullptr, 0, emoteId);
    emit(SimEvent::Emote, b->guid, 0, emoteId, 0);
    (void)nowMs;
    return true;
}

// ---------------------------------------------------------------- bots helpers used by the director
void World::tickBot(Entity& e, uint32_t nowMs) {
    if (!botsEnabled_ || !e.bot) return;
    // A dismissed companion is a world entity but not a party member: it stays put and does not
    // acquire targets, heal or follow. Inviting it back resumes the normal Director behaviour.
    if (!companionInParty(e.botIndex)) {
        e.victim = e.target = 0;
        e.moving = false;
        return;
    }
    HumanMovementController::tick(*this, e, nowMs);
    if (e.recoveringUntilMs && nowMs < e.recoveringUntilMs) {
        // Retreat: fall back toward the player, away from the fight, while the recovery runs.
        HumanMovementController::apply(*this, e, MovementState::Retreat, 0, nowMs);
        return;
    }
    if (e.nextDecisionMs > nowMs) return;
    e.nextDecisionMs = nowMs + 200;
    botThink(*this, e, nowMs);
    if (e.botRole == (uint8_t)Role::Healer && e.powerType == 0 && e.maxPower && e.power * 100 < (int)e.maxPower * 20)
        sayPhrase(1, ChatLowMana);
    // Rejoin if the party has been left far behind: run faster first, teleport only when it is really lost.
    if (player_) {
        const float d = dist2d(e.x, e.y, player_->x, player_->y);
        e.speed = (d > 28.0f && !e.victim) ? 8.0f : 7.0f;
        if (d > 90.0f) {
            e.x = player_->x + 2.0f;
            e.y = player_->y + 2.0f;
            e.z = player_->z;
            e.moving = false;
            e.netMoveState = 1;   // the next movement update sends one stop at the new place
            applyGround(e);
            emit(SimEvent::Message, e.guid, 0, 0, 0);
        }
    }
}

void World::setPartyCommand(int botIndex, uint8_t mode, uint32_t nowMs) {
    Entity* b = bot(botIndex);
    if (!b) return;
    b->tacticalMode = mode > 3 ? 1 : mode;
    b->nextDecisionMs = nowMs;
    if (mode == 3) b->recoveringUntilMs = nowMs + 6000;   // retreat: break off for six seconds
    else b->recoveringUntilMs = 0;
    if (mode == 2 || mode == 3) { b->victim = 0; b->target = 0; }
    emit(SimEvent::Message, b->guid, 0, 0, mode);
    aiEvent(AiCommand, player_, b, mode);
}

void World::setAllPartyCommands(uint8_t mode, uint32_t nowMs) {
    for (int i = 0; i < kMaxParty; ++i)
        if (companionInParty(i)) setPartyCommand(i, mode, nowMs);
}

// ---------------------------------------------------------------- dynamic group membership
void World::setPartyMask(uint8_t mask, uint32_t nowMs) {
    for (int i = 0; i < kMaxParty; ++i) {
        const bool want = (mask & (1u << i)) != 0;
        if (want && !companionInParty(i)) inviteCompanion(i, nowMs);
        else if (!want && companionInParty(i)) dismissCompanion(i, nowMs);
    }
}

bool World::inviteCompanion(int botIndex, uint32_t nowMs) {
    if (botIndex < 0 || botIndex >= kMaxParty) return false;
    Entity* b = bot(botIndex);
    if (!b) return false;
    const bool added = !companionInParty(botIndex);
    partyMask_ = (uint8_t)(partyMask_ | (1u << botIndex));
    if (!added) return true;
    // The whole point of the offline group is convenience: an invited companion is always
    // available, regardless of distance or what it was doing while dismissed.
    b->behavior = 1;               // defensive
    b->tacticalMode = 1;           // assist
    b->focusGuid = 0;
    b->holdDps = false;
    b->recoveringUntilMs = 0;
    b->nextDecisionMs = nowMs;
    b->victim = b->target = 0;
    b->moving = false;
    if (player_) {
        const float a = (float)botIndex * 1.5708f + 1.2f;
        const float tx = player_->x + std::cos(a) * 3.5f;
        const float ty = player_->y + std::sin(a) * 3.5f;
        if (dist2d(b->x, b->y, tx, ty) > 12.0f) {
            setPosition(*b, tx, ty, player_->z, angleTo(tx, ty, player_->x, player_->y));
            b->homeX = player_->x; b->homeY = player_->y; b->homeZ = player_->z; b->homeO = 0;
        }
    }
    emit(SimEvent::Message, b->guid, 0, 0, 1);
    aiEvent(AiCommand, player_, b, 1);
    return true;
}

bool World::dismissCompanion(int botIndex, uint32_t nowMs) {
    if (botIndex < 0 || botIndex >= kMaxParty) return false;
    if (!companionInParty(botIndex)) return false;
    partyMask_ = (uint8_t)(partyMask_ & ~(1u << botIndex));
    Entity* b = bot(botIndex);
    if (b) {
        stopAttack(*b, nowMs);
        cancelCast(*b, 0, nowMs);
        b->behavior = 0;           // passive while out of the group
        b->tacticalMode = 2;       // stay where it was dismissed
        b->focusGuid = 0;
        b->holdDps = false;
        b->recoveringUntilMs = 0;
        b->moving = false;
        b->victim = b->target = 0;
        b->homeX = b->x; b->homeY = b->y; b->homeZ = b->z; b->homeO = b->o;
        // It is no longer part of the fight: creatures forget it and stop chasing it.
        for (Entity& e : pool_) {
            if (!e.used || e.objType != 3) continue;
            uint8_t out = 0;
            for (uint8_t i = 0; i < e.threatCount; ++i)
                if (e.threat[i].who != b->guid) e.threat[out++] = e.threat[i];
            e.threatCount = out;
            if (e.victim == b->guid) { e.victim = e.target = 0; e.aiState = 0; }
        }
        emit(SimEvent::Message, b->guid, 0, 0, 2);
    }
    aiEvent(AiCommand, player_, b, 2);
    return true;
}

// ---------------------------------------------------------------- resurrection
void World::revive(Entity& e, int32_t hpPercent, uint32_t nowMs) {
    if (e.alive()) return;
    e.dead = false;
    e.hp = (int32_t)std::max<int32_t>(1, (int32_t)e.maxHp * std::max<int32_t>(1, std::min<int32_t>(100, hpPercent)) / 100);
    e.power = (int32_t)e.maxPower;
    e.victim = 0;
    e.target = 0;
    e.castSpell = 0;
    e.auraCount = 0;
    e.threatCount = 0;
    e.nextSwingMs = 0;
    e.respawnAtMs = 0;
    e.aiState = 0;
    if (!e.self && !e.bot) { e.x = e.homeX; e.y = e.homeY; e.z = e.homeZ; }
    emit(SimEvent::Respawn, e.guid, 0, 0, hpPercent);
    (void)nowMs;
}

// ---------------------------------------------------------------- quests
bool World::acceptQuest(uint32_t questId, uint32_t nowMs) {    if (!data_) return false;
    const QuestDef* q = nullptr;
    for (const QuestDef& d : data_->quests) if (d.id == questId) q = &d;
    if (!q) return false;
    for (const QuestLogEntry& e : questLog_) if (e.id == questId) return true;
    if (questLog_.size() >= 20) return false;
    QuestLogEntry e;
    e.id = questId;
    questLog_.push_back(e);
    emit(SimEvent::QuestProgress, player_ ? player_->guid : 0, questId, 0, 0);
    aiEvent(AiQuestAccepted, player_, nullptr, 0, questId);
    (void)nowMs;
    return true;
}

bool World::abandonQuest(uint32_t questId) {
    for (size_t i = 0; i < questLog_.size(); ++i)
        if (questLog_[i].id == questId) {
            questLog_.erase(questLog_.begin() + (long)i);
            emit(SimEvent::QuestProgress, player_ ? player_->guid : 0, questId, 0, -1);
            return true;
        }
    return false;
}

int World::questKillProgress(uint32_t questId) const {
    for (const QuestLogEntry& e : questLog_)
        if (e.id == questId) return e.kills[0];
    return 0;
}

bool World::questComplete(uint32_t questId) const {
    for (const QuestLogEntry& e : questLog_)
        if (e.id == questId) return e.complete;
    return false;
}

bool World::questDone(uint32_t questId) const {
    for (uint32_t id : completedQuests_)
        if (id == questId) return true;
    return false;
}

bool World::playerHasItem(uint32_t entry) const {
    if (!entry || !data_) return false;
    const CharacterProfile& p = profiles_[0];
    for (uint32_t e : p.equipment) if (e == entry) return true;
    for (uint64_t id : p.equipIds)
        if (id) {
            const ItemInstance* it = item(id);
            if (it && it->used && it->entry == entry) return true;
        }
    for (uint64_t id : p.bagIds)
        if (id) {
            const ItemInstance* it = item(id);
            if (it && it->used && it->entry == entry) return true;
        }
    return false;
}

bool World::turnInQuest(uint32_t questId, uint32_t nowMs) {
    if (!data_ || !player_) return false;
    const QuestDef* q = nullptr;
    for (const QuestDef& d : data_->quests) if (d.id == questId) q = &d;
    if (!q) return false;
    bool found = false;
    for (size_t i = 0; i < questLog_.size(); ++i)
        if (questLog_[i].id == questId) {
            if (!questLog_[i].complete) return false;
            questLog_.erase(questLog_.begin() + (long)i);
            found = true;
            break;
        }
    if (!found) return false;
    if (std::find(completedQuests_.begin(), completedQuests_.end(), questId) == completedQuests_.end())
        completedQuests_.push_back(questId);
    addXp(*player_, q->rewardXp, nowMs);
    if (q->rewardMoney) addMoneyToPlayer(q->rewardMoney, nowMs);
    for (int i = 0; i < 3; ++i)
        if (q->rewardItems[(size_t)i]) addItemToPlayer(q->rewardItems[(size_t)i], q->rewardCounts[(size_t)i] ? q->rewardCounts[(size_t)i] : 1, nowMs);
    emit(SimEvent::QuestComplete, player_->guid, questId, 0, 1);
    aiEvent(AiQuestCompleted, player_, nullptr, 0, questId);
    return true;
}

// ---------------------------------------------------------------- profiles
void World::syncProfileFromEntity(int index) {
    Entity* e = index == 0 ? player_ : bot(index - 1);
    if (!e) return;
    CharacterProfile& p = (index == 0) ? profiles_[0] : profiles_[1 + (index - 1)];
    p.level = e->level;
    p.xp = e->levelXp;
    p.nextXp = e->nextLevelXp;
    p.hp = e->hp;
    p.maxHp = e->maxHp;
    p.power = e->power;
    p.maxPower = e->maxPower;
    p.powerType = e->powerType;
    p.x = e->x; p.y = e->y; p.z = e->z; p.o = e->o;
    p.money = e->money;
    if (index == 0 && zoneId_) p.zoneId = zoneId_;
    if (index == 0) p.mapId = mapId_;
    p.used = true;
}

}  // namespace offline
}  // namespace w3n
