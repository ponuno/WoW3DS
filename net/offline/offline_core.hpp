// offline_core.hpp — authoritative, server-independent world simulation for WoW3DS offline mode.
//
// This is the "server side" of the offline game:
//   * immutable world data (creature/item/spell/loot/quest/bot templates, spawns) loaded from a .w3do pack,
//   * mutable runtime state (entities, health, threat, auras, cooldowns, combat, loot, XP),
//   * a fixed 50 ms simulation step that never depends on the render rate,
//   * no network, no heap allocation during combat (fixed-size pools),
//   * deterministic integer combat maths and a seeded xorshift RNG.
//
// The net/offline_server layer turns the events produced here into the exact 1.12.1 SMSG packets that the
// existing GameSession already understands. Nothing in this file knows about packets, sockets or rendering.
//
// Supported Vanilla subset (documented in docs/OFFLINE_ARCHITECTURE.md): melee, direct damage/heal spells,
// one damage-over-time aura, taunt, interrupts, a global cooldown, per-spell cooldowns, threat, loot, XP,
// death/respawn. No line of sight, no vmaps, no pathfinding around geometry, no full spell fidelity.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../wire.hpp"
#include "events/world_event.hpp"
#include "party_brain.hpp"
#include "party_lang.hpp"

namespace w3n {
namespace offline {

constexpr uint32_t kSimStepMs = 50;          // fixed simulation tick (20 Hz), independent of rendering
constexpr int kMaxEntities = 56;             // player + 4 bots + 51 creatures
constexpr int kMaxEvents = 512;              // up to 8 catch-up steps may be buffered before dispatch
constexpr int kMaxThreat = 12;
constexpr int kMaxAuras = 8;
constexpr int kMaxCooldowns = 8;
constexpr int kMaxLoot = 4;
constexpr int kMaxParty = 4;
constexpr int kMaxSpellsPerUnit = 12;

// ---------------------------------------------------------------- deterministic RNG
struct Rng {
    uint32_t s = 0x9E3779B9u;
    void seed(uint32_t v) { s = v ? v : 0x9E3779B9u; }
    uint32_t next() {                     // xorshift32
        uint32_t x = s;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        return s = x;
    }
    // Uniform in [0, n) without modulo bias for the small ranges used here.
    uint32_t below(uint32_t n) { return n ? next() % n : 0; }
    int32_t range(int32_t lo, int32_t hi) { return hi <= lo ? lo : lo + (int32_t)below((uint32_t)(hi - lo + 1)); }
};

// ---------------------------------------------------------------- immutable world data
enum class Role : uint8_t { Tank = 0, Healer = 1, Dps = 2, Caster = 3 };

// P6-H TinyChat intents (the phrase tables live in offline_commands.cpp).
enum ChatIntent : uint8_t {
    ChatAckFollow = 0, ChatAckStay, ChatAckAssist, ChatAckRetreat, ChatAckFocus, ChatAckPrepare, ChatAckHold,
    ChatLowMana, ChatEquipped, ChatRareLoot, ChatHealerAttacked, ChatPlayerLow, ChatBotDied, ChatWipe,
    ChatReadyPull, ChatThreat, ChatLevel, ChatCount,
};

enum class SpellKind : uint8_t {
    Melee = 0,       // a weapon strike (Heroic Strike): melee range, physical school
    Damage = 1,      // direct spell damage
    Heal = 2,        // direct heal
    Dot = 3,         // damage over time (one aura per unit in this subset)
    Buff = 4,        // a stat/armour buff: tracked as an aura, no numeric effect beyond its spell entry
    Taunt = 5,       // pulls the target's attention to the caster
    Interrupt = 6,   // stops the target's cast
};

// Schools: 1 holy, 2 fire, 3 nature, 4 frost, 5 shadow, 6 arcane, 0 physical.
struct SpellDef {
    uint32_t id = 0;
    std::string name;
    SpellKind kind = SpellKind::Damage;
    uint8_t school = 0;
    uint32_t castMs = 0;              // 0 = instant
    uint32_t cooldownMs = 0;
    uint32_t category = 0, categoryCooldownMs = 0;
    float minRange = 0.0f, maxRange = 5.0f;   // yards; maxRange 0 = melee reach (5 yd)
    uint8_t powerType = 0;            // 0 mana, 1 rage, 3 energy
    uint32_t powerCost = 0;
    int32_t amountMin = 1, amountMax = 2;     // damage / heal per application
    uint32_t durationMs = 0;          // Dot / Buff
    uint32_t tickMs = 0;              // Dot
    int32_t threatBonus = 0;
    float radius = 0.0f;              // reserved: area spells are not implemented yet
    bool friendly = false;            // target must be friendly
    bool startsAutoAttack = false;    // melee abilities
};

struct CreatureTemplate {
    uint32_t entry = 0;
    std::string name, subname;
    uint32_t displayId = 0;
    uint16_t minLevel = 1, maxLevel = 1;
    uint32_t faction = 0;
    uint32_t hp = 100;
    uint32_t armor = 0;
    uint32_t xp = 50;
    uint16_t dmgMin = 4, dmgMax = 8;
    uint32_t attackMs = 2000;
    uint8_t powerType = 0;
    uint32_t power = 0;
    uint8_t rank = 0, creatureType = 7;
    uint32_t npcFlags = 0;
    float scale = 1.0f;
    float speed = 7.0f;
    float aggroRange = 12.0f;
    float combatReach = 1.5f;
    float boundingRadius = 0.5f;
    uint32_t lootId = 0;
    std::array<uint32_t, 4> abilities{};   // spell ids the creature may use
    uint8_t abilityCount = 0;
};

struct LootItem {
    uint32_t item = 0;
    uint16_t chance = 0;               // 0..10000 (10000 = always)
    uint16_t minCount = 1, maxCount = 1;
    // 0 equipment, 1 quest item, 2 crafting material, 3 consumable, 4 guaranteed / scripted
    uint8_t category = 0;
};

struct LootTable {
    uint32_t id = 0;
    uint32_t moneyMin = 0, moneyMax = 0;
    std::vector<LootItem> items;
};

struct ItemTemplate {
    uint32_t entry = 0;
    std::string name, description;
    uint32_t displayId = 0, quality = 1, inventoryType = 0, itemLevel = 1, requiredLevel = 0;
    uint32_t maxStack = 1, buyPrice = 0, sellPrice = 0, armor = 0, delayMs = 2000;
    float dmgMin = 0, dmgMax = 0;
    uint32_t cls = 2, subclass = 0;    // 2 = weapon
    // ---- P6: server-side item rules (format version 2; version 1 packs default to "no restriction")
    uint32_t requiredClassMask = 0;    // bit (class - 1); 0 = any class
    uint32_t requiredSkill = 0, requiredSkillRank = 0;
    uint32_t unique = 0;               // max simultaneously equipped; 0 = unlimited
    uint32_t bindType = 0;             // 0 none, 1 on pickup, 2 on equip
    uint32_t block = 0;                // shield block value
    std::array<int32_t, 5> stats{};    // strength, agility, stamina, intellect, spirit
    int32_t spellPower = 0;
    int32_t critPct = 0;
};

struct BotTemplate {
    std::string name;
    uint8_t race = 1, cls = 1, gender = 0;
    uint8_t skin = 1, face = 1, hairStyle = 0, hairColor = 0, facialHair = 0;
    Role role = Role::Dps;
    uint16_t level = 10;
    uint32_t hp = 200, power = 100;
    uint8_t powerType = 0;
    uint32_t displayId = 49;           // native player display id (human male 49, female 50, ...)
    std::array<uint32_t, kMaxSpellsPerUnit> spells{};
    uint8_t spellCount = 0;
    std::array<uint32_t, 19> equipment{};   // item entries per equipment slot
    float followDistance = 4.0f;
};

// A simple kill-or-collect objective. Turn-in is handled by the server layer.
struct QuestObjective {
    uint8_t kind = 0;                  // 0 = kill creature entry, 1 = collect item entry
    uint32_t target = 0;
    uint16_t count = 1;
    std::string text;
};

struct QuestDef {
    uint32_t id = 0;
    std::string title, details, completion;
    uint16_t level = 1;
    uint32_t giverCreature = 0;
    QuestObjective objective;
    uint32_t rewardXp = 0, rewardMoney = 0;
    std::array<uint32_t, 3> rewardItems{};
    std::array<uint16_t, 3> rewardCounts{};
};

struct Spawn {
    uint32_t guid = 0;                 // stable creature.guid in v3 packs
    uint32_t entry = 0;
    float x = 0, y = 0, z = 0, o = 0;
    uint32_t respawnMs = 25000;
    uint8_t elite = 0;
};

struct RegionInfo {
    uint32_t id = 0;
    uint32_t mapId = 0;
    uint32_t zoneId = 0;
    uint16_t tx0 = 0, ty0 = 0, tx1 = 0, ty1 = 0;
    float minX = 0, minY = 0, maxX = 0, maxY = 0;
    uint32_t spawnCount = 0;
    uint32_t bodyOffset = 0, bodySize = 0;
    uint8_t codec = 0;
};

struct AreaTriggerTeleport {
    uint32_t id = 0;
    uint32_t targetMap = 0;
    float x = 0, y = 0, z = 0, o = 0;
    uint16_t requiredLevel = 0;
    uint32_t requiredItem = 0, requiredItem2 = 0, requiredQuestDone = 0;
};

class WorldPack;

struct HostilePair { uint32_t a = 0, b = 0; };

struct WorldData {
    uint16_t formatVersion = 1;
    std::string name;
    uint32_t mapId = 0, zoneId = 0;
    float spawnX = 0, spawnY = 0, spawnZ = 0, spawnO = 0;
    // W3DO v2 META identity. A v1 / legacy v2 pack has no META and is unlabelled Vanilla.
    uint16_t metadataVersion = 0;
    std::string profileId, sourceCore, sourceRevision;
    uint32_t sourceFingerprint = 0, featureFlags = 0;
    bool metaPresent = false;
    std::vector<CreatureTemplate> creatures;
    std::vector<Spawn> spawns;
    std::vector<LootTable> loot;
    std::vector<ItemTemplate> items;
    std::vector<SpellDef> spells;
    std::vector<QuestDef> quests;
    std::vector<HostilePair> hostility;
    std::array<BotTemplate, kMaxParty> bots{};
    std::vector<AreaTriggerTeleport> teleports;
    // W3DO v3: spawns live in indexed region blocks on the SD card.
    bool streamed = false;
    uint32_t regionTiles = 0;
    std::vector<RegionInfo> regions;
    std::shared_ptr<WorldPack> pack;

    const CreatureTemplate* creature(uint32_t entry) const;
    const LootTable* lootTable(uint32_t id) const;
    const ItemTemplate* item(uint32_t entry) const;
    const SpellDef* spell(uint32_t id) const;
    const AreaTriggerTeleport* teleport(uint32_t triggerId) const;
    bool hostile(uint32_t a, uint32_t b) const;
    // Approximate resident bytes of the parsed catalogs and the region index.
    size_t memoryBytes() const;
    // Referential integrity report for the converter-side validator and the runtime loader.
    std::vector<std::string> validate() const;
};

// ---------------------------------------------------------------- runtime entities
struct Entity;

struct Aura {
    uint32_t spell = 0;
    uint64_t caster = 0;
    uint32_t endMs = 0, nextTickMs = 0;
    int32_t amount = 0;
    uint8_t kind = 0;                  // SpellKind
    uint8_t school = 0;
    uint8_t stacks = 1;
};

struct Cooldown { uint32_t spell = 0, endMs = 0, lengthMs = 0; };

struct LootSlotState {
    uint32_t item = 0;
    uint16_t count = 0;
    bool taken = false;
    uint64_t instanceId = 0;           // P6: created once when a unit claims it
    uint8_t category = 0;
    uint8_t quality = 0;
    bool protectedItem = false;        // rare/epic: player-only unless the policy allows otherwise
};

// Saved when a creature leaves the active entity pool. Only deliberate/mutating state is kept;
// an untouched alive creature is simply respawned from its immutable spawn record.
struct SpawnRuntimeState {
    uint32_t guid = 0;
    uint32_t respawnAtMs = 0;
    uint32_t money = 0;
    uint8_t dead = 0, looted = 0, lootCount = 0, used = 0;
    LootSlotState loot[kMaxLoot];
};

struct Entity {
    bool used = false;
    uint64_t guid = 0;
    uint32_t entry = 0;
    uint8_t objType = 3;               // ObjType: 3 unit, 4 player
    bool self = false, bot = false, playerLike = false;
    int8_t botIndex = -1;

    float x = 0, y = 0, z = 0, o = 0;
    float homeX = 0, homeY = 0, homeZ = 0, homeO = 0;
    float speed = 7.0f, combatReach = 1.5f, boundingRadius = 0.5f, scale = 1.0f;

    int32_t hp = 1, power = 0;
    uint32_t maxHp = 1, maxPower = 0;
    uint8_t powerType = 0, level = 1, rank = 0, creatureType = 7;
    uint32_t faction = 0;
    uint64_t displayId = 0;
    uint32_t npcFlags = 0;
    bool dead = false;

    uint32_t dmgMin = 1, dmgMax = 2, attackMs = 2000, armor = 0;
    int32_t attackPower = 0, spellPower = 0;
    uint8_t blockPct = 0, critPct = 5;
    uint32_t blockValue = 0;
    uint64_t focusGuid = 0;            // "/p focus" overrides target selection for this bot
    bool holdDps = false;              // "/p hold dps": no abilities until released
    uint8_t behavior = 1;              // 0 passive, 1 defensive, 2 aggressive

    uint64_t victim = 0, target = 0;
    uint32_t nextSwingMs = 0, respawnAtMs = 0;
    uint32_t lastDamageMs = 0, lastThreatMs = 0;
    uint64_t lastAttacker = 0;             // last hostile that damaged us (P7.2 retaliation)
    int32_t incomingDamage = 0;        // decayed "recent incoming damage" for features

    struct ThreatEntry { uint64_t who = 0; int32_t value = 0; } threat[kMaxThreat];
    uint8_t threatCount = 0;

    Aura auras[kMaxAuras];
    uint8_t auraCount = 0;

    Cooldown cooldowns[kMaxCooldowns];
    uint8_t cooldownCount = 0;

    uint32_t castSpell = 0, castEndMs = 0, castStartMs = 0;
    uint64_t castTarget = 0;
    uint32_t castInterruptible = 0;    // 0 = not interruptible (creature filler casts are)
    uint32_t gcdEndMs = 0;

    std::array<uint32_t, kMaxSpellsPerUnit> spells{};
    uint8_t spellCount = 0;

    LootSlotState loot[kMaxLoot];
    uint8_t lootCount = 0;
    uint32_t lootMoney = 0;
    bool looted = false;

    // Creature behaviour state.
    uint8_t aiState = 0;               // 0 idle, 1 chase, 2 combat, 3 evade, 4 dead
    uint32_t nextAbilityMs = 0;
    uint32_t stunnedUntilMs = 0;

    // Bot state (filled by offline_bots.cpp).
    uint8_t botRole = 0;
    uint8_t tacticalMode = 0;          // 0 follow, 1 assist, 2 stay, 3 retreat
    uint32_t nextDecisionMs = 0;
    uint8_t lastAction = 7;            // previous action category (feature 24)
    uint32_t moveTargetValidUntil = 0;
    float moveX = 0, moveY = 0;
    float moveStopAt = 0.4f;           // arrival radius of the current move order (chase vs formation)
    bool moving = false;
    uint32_t lastMoveSendMs = 0;
    uint8_t netMoveState = 0;          // 0 idle/unknown, 1 "moving" sent, 2 "stopped" sent
    float netO = 0;                    // the orientation the client was last told
    uint64_t netVictim = 0;            // the victim the client was last told about (combat stance)
    uint32_t recoveringUntilMs = 0;

    // Player-only profile pointer index (-1 = none).
    int8_t profileIndex = -1;

    uint32_t levelXp = 0, nextLevelXp = 0;
    uint32_t money = 0;

    bool alive() const { return !dead && hp > 0; }
    bool inCombat() const { return victim != 0; }
};

// ---------------------------------------------------------------- simulation events
struct SimEvent {
    enum Type : uint8_t {
        Damage = 0, Heal = 1, Death = 2, Respawn = 3, XpGain = 4, LevelUp = 5, LootReady = 6,
        CastStarted = 7, CastFinished = 8, CastFailed = 9, AttackStarted = 10, AttackStopped = 11,
        AuraApplied = 12, AuraRemoved = 13, AttackError = 14, Message = 15, Looted = 16,
        ThreatChanged = 17, PowerChanged = 18, ItemGained = 19, QuestProgress = 20, QuestComplete = 21,
        ItemMoved = 22, Equipped = 23, CompanionLevel = 24, Chat = 25, Emote = 26,
        ZoneChanged = 27,
    };
    uint8_t type = 0;
    uint64_t a = 0, b = 0;             // actor / target (or victim / attacker)
    uint32_t spell = 0;
    int32_t value = 0;
    uint8_t school = 0, flags = 0;
    uint8_t text[160] = {};            // short message / party chat line
};

// ---------------------------------------------------------------- character profile (persisted)
struct BagItem { uint32_t entry = 0; uint16_t count = 1; uint8_t slot = 0; };

constexpr int kBagSlots = 16;

struct CharacterProfile {
    bool used = false;
    bool isBot = false;
    uint8_t role = 2;                  // Role for bots
    uint64_t guid = 0;
    std::string name;
    uint8_t race = 1, cls = 1, gender = 0;
    uint8_t skin = 1, face = 1, hairStyle = 0, hairColor = 0, facialHair = 0;
    uint16_t level = 1;
    uint32_t xp = 0, nextXp = 400;
    int32_t hp = 100, power = 100;
    uint32_t maxHp = 100, maxPower = 100;
    uint32_t baseMaxHp = 100, baseMaxPower = 100;   // before equipment (levels up; P6)
    uint8_t powerType = 0;
    uint32_t money = 0;
    float x = 0, y = 0, z = 0, o = 0;
    uint32_t mapId = 0, zoneId = 0;
    // P6: items are instances with stable ids; the entry arrays are the display cache used by the
    // existing Character list / inventory packet code.
    std::array<uint64_t, 19> equipIds{};
    std::array<uint64_t, kBagSlots> bagIds{};
    std::array<uint32_t, 19> equipment{};
    std::array<uint32_t, kMaxSpellsPerUnit> spells{};
    uint8_t spellCount = 0;
    uint8_t skinLook[3] = {0, 0, 0};    // spare look bytes (kept for forward compatibility)
    // P6 progression / policy
    uint32_t talentPoints = 0;
    uint8_t specRank = 0;              // automatic specialization rank (manual trees are deferred)
    uint8_t lootMode = 1;              // 0 manual, 1 smart auto, 2 autonomous
    bool autoEquip = true;
    bool allowRare = false;            // may claim rare/epic items in autonomous mode
};

struct QuestLogEntry {
    uint32_t id = 0;
    uint16_t kills[4] = {0, 0, 0, 0};
    uint16_t items[4] = {0, 0, 0, 0};
    bool complete = false;
};

struct PartyCommandState {
    uint8_t tank = 1;                  // 0 follow, 1 assist, 2 stay, 3 retreat
    uint8_t healer = 1;
    uint8_t dps1 = 1;
    uint8_t dps2 = 1;
    uint8_t formation = 0;
};

// ---------------------------------------------------------------- item instances (P6)
// Every item in the offline world exists exactly once. Loot creates an instance only when a unit
// claims it; transfers move that instance (never copy an entry), so duplication is structurally
// impossible.
constexpr int kMaxItemInstances = 384;

struct ItemInstance {
    bool used = false;
    uint64_t id = 0;                   // stable, monotonically increasing
    uint32_t entry = 0;
    uint16_t count = 1;
    uint8_t owner = 0;                 // 0 = player, 1..4 = companion index
    bool equipped = false;
    uint8_t slot = 0;                  // equipment slot 0..18, else bag slot 0..kBagSlots-1
    uint32_t durability = 0, maxDurability = 0;
    uint8_t bindState = 0;             // 0 none, 1 on pickup, 2 on equip
};

struct LootSettings {
    uint16_t equipmentRatePct = 100;   // 100 = Vanilla, 150 relaxed, 200 party, 300 fast, custom 50..500
    uint8_t mode = 1;                  // 0 manual, 1 smart auto, 2 autonomous
    bool allowRare = false;            // autonomous mode may claim rare/epic equipment
};

// ---------------------------------------------------------------- the world
class World {
public:
    void setData(const WorldData* d) { data_ = d; }
    const WorldData* data() const { return data_; }

    // Rebuild the whole runtime state from the immutable data. 'nowMs' is the session clock.
    void reset(uint32_t nowMs, uint32_t seed, const CharacterProfile& player,
               const std::array<CharacterProfile, kMaxParty>& bots, bool botsEnabled);
    void step(uint32_t nowMs);
    void setGroundQuery(bool (*fn)(float, float, float, float*)) { groundFn_ = fn; }
    // Terrain/WMO floor under a point, when the platform provides one (offline 3DS).
    bool groundAt(float x, float y, float zRef, float* z) const {
        return groundFn_ && groundFn_(x, y, zRef, z);
    }

    Entity* entity(uint64_t guid);
    const Entity* entity(uint64_t guid) const;
    Entity* player() { return player_; }
    const Entity* player() const { return player_; }
    Entity* bot(int i) { return (i >= 0 && i < kMaxParty) ? bots_[i] : nullptr; }
    const Entity* bot(int i) const { return (i >= 0 && i < kMaxParty) ? bots_[i] : nullptr; }
    Entity* byIndex(int i) { return (i >= 0 && i < kMaxEntities) ? &pool_[i] : nullptr; }
    const Entity* byIndex(int i) const { return (i >= 0 && i < kMaxEntities) ? &pool_[i] : nullptr; }
    int entityCount() const { return kMaxEntities; }

    // ---- actions (also used by bots; the server layer uses the same entry points)
    bool startAttack(Entity& actor, uint64_t target, uint32_t nowMs);
    void stopAttack(Entity& actor, uint32_t nowMs);
    bool tryCast(Entity& actor, uint32_t spellId, uint64_t targetGuid, uint32_t nowMs);
    void moveEntity(Entity& e, float tx, float ty, uint32_t nowMs, float stopAt = 0.4f);
    void setPosition(Entity& e, float x, float y, float z, float o);
    void applyDamage(Entity& src, Entity& dst, int32_t amount, uint32_t spell, uint8_t school, uint32_t nowMs);
    void applyHeal(Entity& src, Entity& dst, int32_t amount, uint32_t spell, uint32_t nowMs);
    bool addThreat(Entity& target, uint64_t who, int32_t amount);
    int32_t threatOf(const Entity& target, uint64_t who) const;
    void taunt(Entity& target, uint64_t who);

    // ---- queries used by the server layer / bots
    bool inMeleeRange(const Entity& a, const Entity& b) const;
    float distance(const Entity& a, const Entity& b) const;
    bool hostileTowards(const Entity& a, const Entity& b) const;
    uint64_t highestThreatTarget(const Entity& e) const;
    uint32_t cooldownLeft(const Entity& e, uint32_t spell, uint32_t nowMs) const;
    bool knowsSpell(const Entity& e, uint32_t spell) const;
    bool hasAura(const Entity& e, uint32_t spell) const;
    int alivePartyMembers() const;
    int injuredPartyMembers(int belowPercent) const;
    float partyHealthFraction() const;
    float lowestPartyHealthFraction(uint64_t* who = nullptr) const;
    int nearbyHostileCount(const Entity& around, float range) const;
    uint64_t lowestHealthEnemy(const Entity& around, float range) const;
    uint32_t nowMs() const { return now_; }

    // ---- event drain (the server layer calls this after step()/actions)
    const SimEvent* events() const { return events_; }
    int eventCount() const { return eventCount_; }
    void clearEvents() { eventCount_ = 0; }

    // ---- semantic AI event bus (see events/world_event.hpp). Only the World publishes.
    WorldEventBus& aiEvents() { return aiEvents_; }
    const WorldEventBus& aiEvents() const { return aiEvents_; }
    // Verified in-game emote: the id must be on the client whitelist, otherwise nothing is sent.
    bool sendEmote(int botIndex, uint32_t emoteId, uint32_t nowMs);

    // ---- loot (called by the server on CMSG_LOOT / loot take)
    bool openLoot(Entity& corpse, uint32_t nowMs, std::string* why = nullptr);
    bool takeLoot(Entity& corpse, int slot, uint32_t nowMs);
    uint32_t takeLootMoney(Entity& corpse, uint32_t nowMs);
    void addItemToPlayer(uint32_t entry, uint16_t count, uint32_t nowMs);
    bool addItem(int owner, uint32_t entry, uint16_t count, uint32_t nowMs);
    void addMoneyToPlayer(uint32_t copper, uint32_t nowMs);
    // ---- P6: item instances, ownership, equipment and progression
    ItemInstance* item(uint64_t id);
    const ItemInstance* item(uint64_t id) const;
    uint64_t createItem(uint32_t entry, uint16_t count, int owner, bool equipped = false, uint8_t slot = 0);
    bool destroyItem(uint64_t id);
    bool transferItem(uint64_t id, int toOwner, uint32_t nowMs);   // bag -> bag, atomically
    bool equipFromBag(int owner, uint64_t id, uint32_t nowMs);
    bool unequipSlot(int owner, uint8_t slot, uint32_t nowMs);
    int freeBagSlot(int owner) const;
    int bagItemCount(int owner) const;
    bool canEquip(int owner, const ItemTemplate& it, uint8_t slot, std::string* why = nullptr) const;
    uint8_t equipSlotFor(const ItemTemplate& it) const;
    int32_t scoreItem(const Entity& bot, const ItemTemplate& it, const ItemTemplate* equipped) const;
    bool isUpgradeFor(const Entity& bot, const ItemTemplate& it, int32_t* margin = nullptr) const;
    void refreshProfileItems(int owner);
    void recalcStats(int owner);
    void syncCompanionLevels(uint32_t nowMs);
    void restoreQuestLog(const std::vector<QuestLogEntry>& q) { questLog_ = q; }
    void setLootSettings(const LootSettings& s) { loot_ = s; }
    const LootSettings& lootSettings() const { return loot_; }
    uint32_t zoneId() const { return zoneId_; }
    uint32_t mapId() const { return mapId_; }
    bool playerHasItem(uint32_t entry) const;
    bool questDone(uint32_t questId) const;
    // Cross-map transfer: keeps catalogs, saves old-map creature state, moves the party and clears
    // the active pool. The next streaming update activates the destination map's regions.
    void teleportTo(uint32_t mapId, float x, float y, float z, float o, uint32_t nowMs);
    struct StreamStats {
        uint32_t activeCreatures = 0, activations = 0, deactivations = 0, stateEntries = 0;
        uint32_t updates = 0, peakResidentSpawns = 0;
        uint32_t lastUpdateUs = 0, maxUpdateUs = 0;
    };
    const StreamStats& streamStats() const { return streamStats_; }
    bool claimLoot(Entity& corpse, int slot, int owner, uint32_t nowMs);   // false = no space / invalid
    int distributeLoot(Entity& corpse, uint32_t nowMs);                   // smart auto; returns claims
    uint32_t itemCount() const { return itemCount_; }
    const ItemInstance* itemAt(int index) const { return (index >= 0 && index < kMaxItemInstances) ? &items_[index] : nullptr; }
    // Save/load and first-run seeding (the session layer owns the persisted registry).
    bool restoreItem(const ItemInstance& it);
    void seedStartingGear();
    uint64_t nextItemId() const { return nextItemId_; }
    void addXp(Entity& e, uint32_t xp, uint32_t nowMs);
    // Roll a creature's loot once (public so the PC tests can exercise the economy deterministically).
    void rollLoot(Entity& e);
    // Player resurrection (corpse reclaim / spirit healer): clears combat and restores a share of HP.
    void revive(Entity& e, int32_t hpPercent, uint32_t nowMs);
    // Cancel an in-progress cast (player pressed cancel / an interrupt landed).
    void stopCast(Entity& e, uint8_t reason, uint32_t nowMs) { cancelCast(e, reason, nowMs); }

    // ---- party commands / quests
    void setPartyCommand(int botIndex, uint8_t mode, uint32_t nowMs);
    void setAllPartyCommands(uint8_t mode, uint32_t nowMs);
    // Group membership is independent of the roster: a dismissed companion still exists in the
    // world (and keeps its progression), but does not follow, fight, heal or appear in the party
    // frame. Inviting is always allowed, at any distance or combat state.
    bool companionInParty(int botIndex) const {
        return botIndex >= 0 && botIndex < kMaxParty && (partyMask_ & (1u << botIndex)) != 0;
    }
    uint8_t partyMask() const { return partyMask_; }
    void setPartyMask(uint8_t mask, uint32_t nowMs);
    bool inviteCompanion(int botIndex, uint32_t nowMs);
    bool dismissCompanion(int botIndex, uint32_t nowMs);
    // /p invite|kick|group: intercepts only the first word, so ordinary conversation is untouched.
    bool handleGroupChat(const std::string& text, uint32_t nowMs);
    void handlePartyChat(const std::string& text, uint32_t nowMs);
    // P6 canonical parser retained as a fallback/reference; P7.2 natural chat uses PartyBrain.
    void handleLegacyPartyChat(const std::string& text, uint32_t nowMs);
    void speakNow(int who, const std::string& text);
    bool loadPartyLanguage(const char* path) {
        const bool ok = language_.load(path);
        if (ok) brain_.attach(&language_);
        return ok;
    }
    PartyLanguage& language() { return language_; }
    PartyBrain& brain() { return brain_; }
    // P6-H: lightweight event-driven party dialogue (no generative model, no spam).
    void say(int botIndex, const char* text);
    void sayPhrase(int botIndex, uint8_t intent);
    void noteEquipped(int owner, uint32_t entry);
    void noteLootRare(int owner, uint32_t entry);
    // profiles_[0] = the player, profiles_[1..4] = the four companions.
    CharacterProfile& playerProfile() { return profiles_[0]; }
    const CharacterProfile& playerProfile() const { return profiles_[0]; }
    CharacterProfile& botProfile(int i) { return profiles_[1 + ((i < 0 || i >= kMaxParty) ? 0 : i)]; }
    const CharacterProfile& botProfile(int i) const { return profiles_[1 + ((i < 0 || i >= kMaxParty) ? 0 : i)]; }
    void syncProfileFromEntity(int index);   // 0 = player, 1..4 = bots
    // Quest state (accept / progress is tracked here; the packet flow lives in the server layer).
    bool acceptQuest(uint32_t questId, uint32_t nowMs);
    int questKillProgress(uint32_t questId) const;
    bool questComplete(uint32_t questId) const;
    bool turnInQuest(uint32_t questId, uint32_t nowMs);
    bool abandonQuest(uint32_t questId);
    const std::vector<QuestLogEntry>& questLog() const { return questLog_; }
    const std::vector<uint32_t>& completedQuests() const { return completedQuests_; }
    void restoreCompletedQuests(const std::vector<uint32_t>& q) { completedQuests_ = q; }

    Rng& rng() { return rng_; }
    uint32_t seed() const { return seed_; }

private:
    void spawnCreature(const Spawn& s, uint32_t nowMs, int index);
    void updateStreaming(uint32_t nowMs);
    void saveEntityState(Entity& e);
    SpawnRuntimeState* findSpawnState(uint32_t guid);
    SpawnRuntimeState& ensureSpawnState(uint32_t guid);
    void applySpawnState(Entity& e, const SpawnRuntimeState& st, uint32_t nowMs);
    Entity& allocate(uint64_t guid);
    void emit(uint8_t type, uint64_t a, uint64_t b, uint32_t spell, int32_t value, uint8_t school = 0, uint8_t flags = 0);
    void emitText(uint8_t type, uint64_t a, const char* text);
    // Publish a verified semantic event; importance 255 uses the type's default.
    void aiEvent(uint8_t type, const Entity* src, const Entity* tgt, int32_t value = 0,
                 uint32_t data = 0, const char* text = nullptr);
    void tickEntity(Entity& e, uint32_t nowMs, bool isPlayer);
    void tickCreature(Entity& e, uint32_t nowMs);
    void tickBot(Entity& e, uint32_t nowMs);
    void tickAuras(Entity& e, uint32_t nowMs);
    void tickRegen(Entity& e, uint32_t nowMs);
    void finishCast(Entity& e, uint32_t nowMs);
    void cancelCast(Entity& e, uint8_t reason, uint32_t nowMs);
    void resolveSwing(Entity& a, Entity& b, uint32_t nowMs);
    void onDeath(Entity& e, Entity& killer, uint32_t nowMs);
    void respawn(Entity& e, uint32_t nowMs);
    void updateThreatDecay(uint32_t nowMs);
    uint64_t tickCount() const { return tick_; }
    void moveToward(Entity& e, float tx, float ty, uint32_t nowMs, float stopAt);
    void applyGround(Entity& e);
    void selectCreatureTarget(Entity& e, uint32_t nowMs);
    void addAura(Entity& e, const Aura& a);
    void removeAura(Entity& e, int index);

    const WorldData* data_ = nullptr;
    Entity pool_[kMaxEntities];
    Entity* player_ = nullptr;
    Entity* bots_[kMaxParty] = {nullptr, nullptr, nullptr, nullptr};
    CharacterProfile profiles_[kMaxParty + 1];
    uint8_t partyMask_ = 0x0F;         // bit i = companion i is currently in the player's group
    ItemInstance items_[kMaxItemInstances];
    uint64_t nextItemId_ = 1;
    uint32_t itemCount_ = 0;
    LootSettings loot_;
    std::vector<QuestLogEntry> questLog_;
    std::vector<uint32_t> completedQuests_;
    PartyCommandState commands_;
    SimEvent events_[kMaxEvents];
    int eventCount_ = 0;
    bool botsEnabled_ = true;
    Rng rng_;
    uint32_t seed_ = 1;
    uint32_t now_ = 0, lastStepMs_ = 0;
    uint64_t tick_ = 0;
    uint32_t chatCd_[kMaxParty] = {0, 0, 0, 0};
    uint32_t chatGroupCd_ = 0;
    uint32_t lastChatMs_[kMaxParty] = {0, 0, 0, 0};
    char lastChatText_[kMaxParty][64] = {};
    bool (*groundFn_)(float, float, float, float*) = nullptr;
    PartyLanguage language_;
    PartyBrain brain_;
    WorldEventBus aiEvents_;
    bool partyInCombat_ = false;

    // ---- streamed world state (v3)
    struct SpawnStateSlot {
        SpawnRuntimeState state;
        uint32_t lastUse = 0;
    };
    static constexpr int kMaxSpawnStates = 1024;
    std::unique_ptr<SpawnStateSlot[]> spawnStates_;
    uint32_t spawnStateClock_ = 0;
    uint32_t zoneId_ = 0;
    uint32_t mapId_ = 0;
    uint32_t lastStreamMs_ = 0;
    float lastStreamX_ = 0, lastStreamY_ = 0;
    std::vector<Spawn> streamCandidates_;
    StreamStats streamStats_;
};

// A tiny helper shared by the data loader, the server and the tests.
inline uint32_t percentOf(uint32_t max, int pct) { return max * (uint32_t)pct / 100u; }

}  // namespace offline
}  // namespace w3n
