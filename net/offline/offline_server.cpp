// offline_server.cpp — the server-equivalent packet layer of offline mode.
//
// Every SMSG here is the exact 1.12.1 layout the existing GameSession already parses; every CMSG is
// the packet GameSession already sends. The placeholders of the online path (realm, SRP, sockets,
// header cipher) are absent because there is nothing to authenticate against.
#include "offline_server.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "../game.hpp"
#include "../movement.hpp"
#include "offline_bots.hpp"
#include "offline_data.hpp"

namespace w3n {
namespace offline {

namespace {

enum : uint16_t {
    SMSG_NEW_WORLD = 0x03E, SMSG_TRANSFER_PENDING = 0x03F,
    SMSG_LOGIN_SETTIMESPEED = 0x042,
    CMSG_AREATRIGGER = 0x0B4,
    CMSG_NAME_QUERY = 0x050, SMSG_NAME_QUERY_RESPONSE = 0x051,
    CMSG_ITEM_QUERY_SINGLE = 0x056, SMSG_ITEM_QUERY_SINGLE_RESPONSE = 0x058,
    CMSG_GAMEOBJECT_QUERY = 0x05E, SMSG_GAMEOBJECT_QUERY_RESPONSE = 0x05F,
    CMSG_CREATURE_QUERY = 0x060, SMSG_CREATURE_QUERY_RESPONSE = 0x061,
    CMSG_GROUP_INVITE = 0x06E, CMSG_GROUP_ACCEPT = 0x072, CMSG_GROUP_DECLINE = 0x073,
    CMSG_GROUP_UNINVITE = 0x075, CMSG_GROUP_SET_LEADER = 0x078, CMSG_GROUP_DISBAND = 0x07B,
    SMSG_GROUP_LIST = 0x07D, SMSG_PARTY_MEMBER_STATS = 0x07E, SMSG_PARTY_COMMAND_RESULT = 0x07F,
    CMSG_MESSAGECHAT = 0x095, SMSG_MESSAGECHAT = 0x096,
    CMSG_INITIATE_TRADE = 0x116, CMSG_BEGIN_TRADE = 0x117, CMSG_BUSY_TRADE = 0x118,
    CMSG_ACCEPT_TRADE = 0x11A, CMSG_UNACCEPT_TRADE = 0x11B, CMSG_CANCEL_TRADE = 0x11C,
    CMSG_SET_TRADE_ITEM = 0x11D, CMSG_CLEAR_TRADE_ITEM = 0x11E, CMSG_SET_TRADE_GOLD = 0x11F,
    SMSG_TRADE_STATUS = 0x120, SMSG_TRADE_STATUS_EXTENDED = 0x121,
    SMSG_EMOTE = 0x103,
    SMSG_UPDATE_OBJECT = 0x0A9,
    SMSG_ACTION_BUTTONS = 0x129, SMSG_INITIAL_SPELLS = 0x12A,
    CMSG_CAST_SPELL = 0x12E, CMSG_CANCEL_CAST = 0x12F, SMSG_CAST_FAILED = 0x130,
    SMSG_SPELL_START = 0x131, SMSG_SPELL_GO = 0x132, SMSG_SPELL_FAILURE = 0x133,
    SMSG_UPDATE_AURA_DURATION = 0x137,
    CMSG_SET_SELECTION = 0x13D,
    CMSG_ATTACKSWING = 0x141, CMSG_ATTACKSTOP = 0x142, SMSG_ATTACKSTART = 0x143, SMSG_ATTACKSTOP = 0x144,
    SMSG_ATTACKSWING_NOTINRANGE = 0x145, SMSG_ATTACKSWING_BADFACING = 0x146, SMSG_ATTACKSWING_DEADTARGET = 0x148,
    SMSG_ATTACKSWING_CANT_ATTACK = 0x149, SMSG_ATTACKERSTATEUPDATE = 0x14A,
    SMSG_SPELLHEALLOG = 0x150,
    SMSG_LOOT_RESPONSE = 0x160, SMSG_LOOT_RELEASE_RESPONSE = 0x161, SMSG_LOOT_REMOVED = 0x162,
    SMSG_LOOT_MONEY_NOTIFY = 0x163, SMSG_LOOT_CLEAR_MONEY = 0x165,
    CMSG_LOOT = 0x15D, CMSG_LOOT_MONEY = 0x15E, CMSG_LOOT_RELEASE = 0x15F,
    CMSG_AUTOSTORE_LOOT_ITEM = 0x108,
    CMSG_AUTOEQUIP_ITEM = 0x10A, CMSG_AUTOSTORE_BAG_ITEM = 0x10B, CMSG_DESTROYITEM = 0x111,
    CMSG_INSPECT = 0x114, SMSG_INSPECT = 0x115,
    CMSG_REPOP_REQUEST = 0x15A, CMSG_RECLAIM_CORPSE = 0x1D2,
    SMSG_LOG_XPGAIN = 0x1D0,
    MSG_CORPSE_QUERY = 0x216,
    CMSG_SET_ACTIVE_MOVER = 0x26A,
    CMSG_REQUEST_PARTY_MEMBER_STATS = 0x27F,
    SMSG_SPELLNONMELEEDAMAGELOG = 0x250,
    SMSG_PARTY_MEMBER_STATS_FULL = 0x2F2,
    SMSG_CORPSE_RECLAIM_DELAY = 0x269,
    CMSG_LOGOUT_REQUEST = 0x04B,
    CMSG_QUEST_QUERY = 0x05C, SMSG_QUEST_QUERY_RESPONSE = 0x05D,
    CMSG_QUESTGIVER_STATUS_QUERY = 0x182, SMSG_QUESTGIVER_STATUS = 0x183,
    CMSG_QUESTGIVER_HELLO = 0x184, SMSG_QUESTGIVER_QUEST_LIST = 0x185,
    CMSG_QUESTGIVER_QUERY_QUEST = 0x186, SMSG_QUESTGIVER_QUEST_DETAILS = 0x188,
    CMSG_QUESTGIVER_ACCEPT_QUEST = 0x189, CMSG_QUESTGIVER_COMPLETE_QUEST = 0x18A,
    SMSG_QUESTGIVER_REQUEST_ITEMS = 0x18B, CMSG_QUESTGIVER_REQUEST_REWARD = 0x18C,
    SMSG_QUESTGIVER_OFFER_REWARD = 0x18D, CMSG_QUESTGIVER_CHOOSE_REWARD = 0x18E,
    SMSG_QUESTGIVER_QUEST_INVALID = 0x18F, SMSG_QUESTGIVER_QUEST_COMPLETE = 0x191,
    CMSG_QUESTLOG_REMOVE_QUEST = 0x194, SMSG_QUESTLOG_FULL = 0x195,
    SMSG_QUESTUPDATE_COMPLETE = 0x198, SMSG_QUESTUPDATE_ADD_KILL = 0x199,
    CMSG_LIST_INVENTORY = 0x19E, SMSG_LIST_INVENTORY = 0x19F,
    CMSG_SELL_ITEM = 0x1A0, SMSG_SELL_ITEM = 0x1A1, CMSG_BUY_ITEM = 0x1A2,
    SMSG_BUY_ITEM = 0x1A4, SMSG_BUY_FAILED = 0x1A5,
};

constexpr uint8_t kUpdateValues = 0, kUpdateMovement = 1, kUpdateCreate2 = 3;
constexpr uint8_t kUfSelf = 0x01, kUfTransport = 0x02, kUfMelee = 0x04, kUfHighGuid = 0x08, kUfAll = 0x10,
                  kUfLiving = 0x20, kUfPosition = 0x40;

// ---------------------------------------------------------------- update-field builder
struct FieldSet {
    uint16_t idx[128];
    uint32_t val[128];
    uint8_t n = 0;
    void set(uint16_t i, uint32_t v) {
        for (uint8_t k = 0; k < n; ++k)
            if (idx[k] == i) { val[k] = v; return; }
        if (n < 128) { idx[n] = i; val[n] = v; ++n; }
    }
};

void writeFields(Writer& w, const FieldSet& f) {
    if (!f.n) { w.u8(0); return; }
    uint16_t top = 0;
    for (uint8_t k = 0; k < f.n; ++k) top = std::max<uint16_t>(top, f.idx[k]);
    const uint8_t blocks = (uint8_t)(top / 32 + 1);
    w.u8(blocks);
    for (uint8_t b = 0; b < blocks; ++b) {
        uint32_t mask = 0;
        for (uint8_t k = 0; k < f.n; ++k)
            if (f.idx[k] / 32 == b) mask |= 1u << (f.idx[k] % 32);
        w.u32(mask);
    }
    for (uint8_t b = 0; b < blocks; ++b)
        for (int bit = 0; bit < 32; ++bit)
            for (uint8_t k = 0; k < f.n; ++k)
                if (f.idx[k] == b * 32 + bit) w.u32(f.val[k]);
}

struct UpdateBuilder {
    Writer body;
    uint32_t blocks = 0;
    void raw(const Bytes& b) { body.raw(b); ++blocks; }
    Bytes finish() const {
        Writer w;
        w.u32(blocks);
        w.u8(0);
        w.raw(body.b);
        return w.b;
    }
};

void addCreate(UpdateBuilder& u, uint64_t guid, uint8_t objType, uint8_t uflags, float x, float y, float z, float o,
               const FieldSet& fields) {
    Writer b;
    b.u8(kUpdateCreate2);
    b.packedGuid(guid);
    b.u8(objType);
    b.u8((uint8_t)(uflags | kUfLiving));
    b.u32(0);          // movement flags
    b.u32(0);          // time
    b.f32(x); b.f32(y); b.f32(z); b.f32(o);
    b.u32(0);          // fall time
    b.f32(2.5f); b.f32(7.0f); b.f32(4.5f); b.f32(4.722222f); b.f32(2.5f); b.f32(3.141594f);
    if (uflags & kUfHighGuid) b.u32(0);
    if (uflags & kUfAll) b.u32(1);
    writeFields(b, fields);
    u.raw(b.b);
}

void addValues(UpdateBuilder& u, uint64_t guid, const FieldSet& fields) {
    Writer b;
    b.u8(kUpdateValues);
    b.packedGuid(guid);
    writeFields(b, fields);
    u.raw(b.b);
}

// Items have no position and no LIVING block (the stock 1.12 create block for them is just
// UPDATEFLAG_ALL plus the fields).
void addCreateItem(UpdateBuilder& u, uint64_t guid, const FieldSet& fields) {
    Writer b;
    b.u8(kUpdateCreate2);
    b.packedGuid(guid);
    b.u8(1);          // object type: item
    b.u8(kUfAll);
    b.u32(1);
    writeFields(b, fields);
    u.raw(b.b);
}

bool caseInsensitiveEqual(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
    }
    return true;
}

uint32_t wirePower(const Entity& e) {
    // Rage is sent as tenths on the 1.12 wire (UNIT_FIELD_POWER1 / POWER2).
    return (uint32_t)std::max<int32_t>(0, e.powerType == 1 ? e.power * 10 : e.power);
}

bool hordeRace(uint8_t race) {
    return race == 2 || race == 5 || race == 6 || race == 8 || race == 9;   // orc, undead, tauren, troll, goblin
}

// The Horde counterpart of the built-in Alliance squad. Classes and roles are deliberately the
// same as the pack templates: equipment, spells and progression stay valid when a Horde character
// takes over an existing save.
struct HordeCompanion { const char* name; uint8_t race, gender; };
const HordeCompanion& hordeCompanion(int i) {
    static const HordeCompanion squad[kMaxParty] = {
        {"Grak", 2, 0},     // orc warrior, tank
        {"Zuli", 8, 1},     // troll priest, healer
        {"Morwen", 5, 1},   // undead mage, caster
        {"Zekk", 8, 0},     // troll rogue, damage
    };
    return squad[i < 0 || i >= kMaxParty ? 0 : i];
}

uint32_t nativeDisplay(uint8_t race, uint8_t gender) {
    switch (race) {
        case 1: return 49u + gender;   // human
        case 2: return 63u + gender;   // orc
        case 3: return 51u + gender;   // dwarf
        case 4: return 53u + gender;   // night elf
        case 5: return 55u + gender;   // undead
        case 6: return 57u + gender;   // tauren
        case 7: return 59u + gender;   // gnome
        case 8: return 61u + gender;   // troll
        default: return 49u;
    }
}

// The class's starting spells, filtered by what the pack actually defines.
uint8_t fillClassSpells(const WorldData* data, uint8_t cls, std::array<uint32_t, kMaxSpellsPerUnit>& out) {
    static const uint32_t warrior[] = {6603, 78, 6673, 355};
    static const uint32_t rogue[] = {6603, 1752, 2098, 1766};
    static const uint32_t mage[] = {133, 116, 2136};
    static const uint32_t priest[] = {585, 2050, 2061, 1243};
    const uint32_t* list = warrior;
    int n = 4;
    if (cls == 4) { list = rogue; n = 4; }
    else if (cls == 8) { list = mage; n = 3; }
    else if (cls == 5) { list = priest; n = 4; }
    uint8_t count = 0;
    for (int i = 0; i < n && count < out.size(); ++i)
        if (!data || data->spell(list[i])) out[count++] = list[i];
    return count;
}

}  // namespace

// ---------------------------------------------------------------- setup
OfflineSession::~OfflineSession() {
    // Never leave a dangling process-wide policy pointer or an open memory archive behind.
    if (tacticalPolicy() == &tactical_) setTacticalPolicy(nullptr);
    if (ai_.active()) ai_.end(world_);
}

void OfflineSession::setup(const WorldData* data, const char* savePath, const char* profileKey) {
    // A profile switch must never leave the previous world's AI or save path open.
    if (inWorld_) leaveWorld();
    data_ = data;
    savePath_ = savePath ? savePath : "";
    profileKey_ = profileKey && *profileKey ? profileKey : "vanilla";
    world_.setData(data);
    opened_ = false;
    inWorld_ = false;
}

void OfflineSession::defaultPlayer() {
    CharacterProfile& p = save_.player;
    p = CharacterProfile();
    p.used = true;
    p.guid = 0x0000000000000001ull;
    p.name = "Recruit";
    p.race = 1; p.cls = 1; p.gender = 0;
    p.skin = 1; p.face = 1; p.hairStyle = 0; p.hairColor = 0; p.facialHair = 0;
    p.level = 1;
    p.xp = 0;
    p.nextXp = 400;
    p.maxHp = 120;
    p.hp = 120;
    p.baseMaxHp = 120;
    p.powerType = 1;          // warrior: rage
    p.maxPower = 100;
    p.baseMaxPower = 100;
    p.power = 0;
    p.money = 0;
    p.equipment[15] = 25;     // Worn Shortsword
    p.equipment[3] = 38;      // Recruit's Shirt
    p.spellCount = fillClassSpells(data_, p.cls, p.spells);
    p.mapId = data_ ? data_->mapId : 0;
    p.zoneId = data_ ? data_->zoneId : 0;
    p.x = data_ ? data_->spawnX : 0;
    p.y = data_ ? data_->spawnY : 0;
    p.z = data_ ? data_->spawnZ : 0;
    p.o = data_ ? data_->spawnO : 0;
}

void OfflineSession::applyCompanionSquad() {
    if (!data_) return;
    const bool horde = hordeRace(save_.player.race);
    for (int i = 0; i < kMaxParty; ++i) {
        CharacterProfile& b = save_.bots[(size_t)i];
        const BotTemplate& t = data_->bots[(size_t)i];
        if (horde) {
            const HordeCompanion& h = hordeCompanion(i);
            b.name = h.name;
            b.race = h.race;
            b.gender = h.gender;
        } else {
            b.name = t.name;
            b.race = t.race;
            b.gender = t.gender;
        }
        b.used = true;
        b.isBot = true;
        b.role = (uint8_t)t.role;
    }
}

bool OfflineSession::open(std::string& err) {
    if (!data_) { err = "no offline world data"; return false; }
    save_ = OfflineSaveData();
    std::string loadErr;
    bool loadedSave = false;
    if (offlineSaveExists(savePath_.c_str())) {
        loadedSave = true;
        if (!loadOffline(savePath_.c_str(), save_, loadErr)) {
            lastError_ = loadErr;
            err = "the offline save could not be read: " + loadErr;
            return false;
        }
        if (!save_.rosterCount || !save_.roster[0].used) {
            defaultPlayer();
            save_.roster[0] = save_.player;
            save_.rosterCount = 1;
            save_.active = 0;
        }
    } else {
        defaultPlayer();
        save_.roster[0] = save_.player;
        save_.rosterCount = 1;
        save_.active = 0;
        save_.seed = 0x57334F46u;
    }
    // Phase 2: a save belongs to one offline profile. Legacy v1/v2 saves have no identity and may
    // migrate only into Vanilla; Turtle must fail closed before character selection.
    if (!save_.profileId.empty() && save_.profileId != profileKey_) {
        err = "the save belongs to offline profile '" + save_.profileId + "', not '" + profileKey_ + "'";
        lastError_ = err;
        return false;
    }
    if (save_.profileId.empty()) {
        if (profileKey_ == "turtle" && loadedSave) {
            err = "legacy save has no profile identity; Turtle requires a Turtle-created save";
            lastError_ = err;
            return false;
        }
        save_.profileId = profileKey_;
    }
    // Refresh the four companion templates (names/roles/equipment may come from a newer pack) while
    // keeping the progression the player earned.
    for (int i = 0; i < kMaxParty; ++i) {
        CharacterProfile& b = save_.bots[(size_t)i];
        const BotTemplate& t = data_->bots[(size_t)i];
        const bool fresh = !b.used;
        if (fresh) {
            b = CharacterProfile();
            b.used = true;
            b.isBot = true;
            b.guid = 0x0000000000000B01ull + (uint64_t)i;
            b.level = t.level;
            b.maxHp = t.hp;
            b.hp = (int32_t)t.hp;
            b.maxPower = t.power;
            b.power = (int32_t)t.power;
        }
        b.name = t.name;
        b.race = t.race; b.cls = t.cls; b.gender = t.gender;
        b.skin = t.skin; b.face = t.face; b.hairStyle = t.hairStyle; b.hairColor = t.hairColor; b.facialHair = t.facialHair;
        b.role = (uint8_t)t.role;
        if (!b.level) b.level = t.level;
        if (!b.maxHp) { b.maxHp = t.hp; b.hp = (int32_t)t.hp; }
        if (!b.maxPower) { b.maxPower = t.power; b.power = (int32_t)t.power; }
        b.powerType = t.powerType;
        b.equipment = t.equipment;
        b.spellCount = t.spellCount;
        for (uint8_t k = 0; k < t.spellCount; ++k) b.spells[k] = t.spells[k];
        b.mapId = data_->mapId;
        b.zoneId = world_.zoneId() ? world_.zoneId() : data_->zoneId;
        if (b.x == 0 && b.y == 0) {
            b.x = data_->spawnX + 2.0f + (float)i;
            b.y = data_->spawnY + 2.0f;
            b.z = data_->spawnZ;
        }
    }
    applyCompanionSquad();
    refreshCharacters();
    opened_ = true;
    err.clear();
    return true;
}

void OfflineSession::refreshCharacters() {
    chars_.clear();
    for (uint8_t i = 0; i < save_.rosterCount && i < 4; ++i) {
        const CharacterProfile& p = save_.roster[i];
        if (!p.used) continue;
        Character c;
        c.guid = p.guid;
        c.name = p.name;
        c.race = p.race; c.cls = p.cls; c.gender = p.gender;
        c.skin = p.skin; c.face = p.face; c.hairStyle = p.hairStyle; c.hairColor = p.hairColor; c.facialHair = p.facialHair;
        c.level = (uint8_t)std::min<uint16_t>(p.level, 60);
        c.zone = p.zoneId;
        c.map = p.mapId;
        c.x = p.x; c.y = p.y; c.z = p.z;
        c.firstLogin = false;
        for (int k = 0; k < 20; ++k) {
            const uint32_t entry = k < 19 ? p.equipment[(size_t)k] : 0;
            c.equipDisplay[k] = 0;
            c.equipInv[k] = 0;
            if (!entry) continue;
            if (const ItemTemplate* it = data_ ? data_->item(entry) : nullptr) {
                c.equipDisplay[k] = it->displayId;
                c.equipInv[k] = (uint8_t)it->inventoryType;
            }
        }
        chars_.push_back(std::move(c));
    }
}

int OfflineSession::createCharacter(const CharCreateInfo& ci) {
    if (save_.rosterCount >= 4) return 0x35;   // too many characters
    if (ci.name.size() < 2) return 0x46;       // name too short
    if (ci.name.size() > 12) return 0x47;      // name too long
    for (char ch : ci.name)
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))) return 0x48;
    for (uint8_t i = 0; i < save_.rosterCount; ++i)
        if (save_.roster[i].used && caseInsensitiveEqual(save_.roster[i].name, ci.name)) return 0x31;   // name in use
    CharacterProfile p;
    p.used = true;
    p.guid = 0x0000000000000100ull + (uint64_t)save_.rosterCount;
    p.name = ci.name;
    p.race = ci.race; p.cls = ci.cls; p.gender = ci.gender;
    p.skin = ci.skin; p.face = ci.face; p.hairStyle = ci.hairStyle; p.hairColor = ci.hairColor; p.facialHair = ci.facialHair;
    p.level = 1;
    p.nextXp = 400;
    p.maxHp = 120;
    p.hp = 120;
    p.baseMaxHp = 120;
    p.powerType = ci.cls == 1 ? 1 : (ci.cls == 4 ? 3 : 0);
    p.maxPower = ci.cls == 1 ? 100 : (ci.cls == 4 ? 100 : 120);
    p.baseMaxPower = p.maxPower;
    p.power = p.powerType == 1 ? 0 : (int32_t)p.maxPower;
    p.spellCount = fillClassSpells(data_, ci.cls, p.spells);
    p.mapId = data_ ? data_->mapId : 0;
    p.zoneId = data_ ? data_->zoneId : 0;
    if (data_) { p.x = data_->spawnX; p.y = data_->spawnY; p.z = data_->spawnZ; p.o = data_->spawnO; }
    save_.roster[(size_t)save_.rosterCount] = p;   // append: the roster never has gaps
    ++save_.rosterCount;
    refreshCharacters();
    return CHAR_CREATE_SUCCESS;
}

int OfflineSession::deleteCharacter(uint64_t guid) {
    if (save_.rosterCount <= 1) return 0x3A;   // cannot delete the only character
    for (uint8_t i = 0; i < save_.rosterCount; ++i) {
        if (!save_.roster[i].used || save_.roster[i].guid != guid) continue;
        for (uint8_t k = i; k + 1 < save_.rosterCount; ++k) save_.roster[(size_t)k] = save_.roster[(size_t)k + 1];
        save_.roster[(size_t)(save_.rosterCount - 1)] = CharacterProfile();
        --save_.rosterCount;
        if (i < save_.active) --save_.active;
        if (save_.active >= save_.rosterCount) save_.active = 0;
        refreshCharacters();
        return CHAR_DELETE_SUCCESS;
    }
    return 0x3A;
}

bool OfflineSession::enterWorld(uint64_t guid, uint32_t nowMs, float pos[3], float* orient) {
    if (!opened_ || !data_) return false;
    int active = -1;
    for (uint8_t i = 0; i < save_.rosterCount; ++i)
        if (save_.roster[i].used && save_.roster[i].guid == guid) active = i;
    if (active < 0) return false;
    save_.active = (uint8_t)active;
    save_.player = save_.roster[(size_t)active];
    if (save_.player.x == 0 && save_.player.y == 0 && data_) {
        save_.player.x = data_->spawnX; save_.player.y = data_->spawnY; save_.player.z = data_->spawnZ;
        save_.player.o = data_->spawnO;
    }
    if (save_.player.maxHp == 0) { save_.player.maxHp = 120; save_.player.hp = 120; }
    if (save_.player.hp <= 0) save_.player.hp = (int32_t)save_.player.maxHp;
    playerGuid_ = guid;
    playerName_ = save_.player.name;
    mapId_ = save_.player.mapId ? save_.player.mapId : data_->mapId;
    target_ = 0;
    lootGuid_ = 0;
    ghost_ = false;
    inWorld_ = true;
    incoming_.clear();
    outgoing_.clear();
    tradeOpen_ = false;
    tradeBot_ = -1;
    tradeGold_ = 0;
    tradeWeAccepted_ = tradeTheyAccepted_ = false;
    for (uint64_t& id : tradeItems_) id = 0;
    applyCompanionSquad();
    world_.reset(nowMs, save_.seed, save_.player, save_.bots, true);
    world_.setPartyMask(save_.companionMask, nowMs);
    lastPartyStats_ = 0;
    lastMoveSend_ = 0;
    lastSave_ = nowMs;
    partyHash_ = 0;
    lastPartyFull_ = 0;
    lastPartyMask_ = world_.partyMask();
    world_.setLootSettings(save_.loot);
    // P6: restore the persisted item registry (or seed the templates' starting gear on a new save),
    // then synchronize companion levels and derived stats.
    world_.restoreQuestLog(save_.quests);
    world_.restoreCompletedQuests(save_.completedQuests);
    if (!save_.items.empty()) {
        for (const ItemInstance& it : save_.items) world_.restoreItem(it);
        for (int i = 0; i <= kMaxParty; ++i) world_.refreshProfileItems(i);
    }
    world_.seedStartingGear();
    world_.syncCompanionLevels(nowMs);
    for (int i = 0; i <= kMaxParty; ++i) world_.recalcStats(i);
    syncProfiles();
    refreshCharacters();
    if (Entity* p = world_.player()) {
        pos[0] = p->x; pos[1] = p->y; pos[2] = p->z;
        if (orient) *orient = p->o;
    }
    const std::string memPath = savePath_ + ".mem";
    world_.brain().reset();
    if (FILE* f = fopen(memPath.c_str(), "rb")) {
        if (fseek(f, 0, SEEK_END) == 0) {
            const long n = ftell(f);
            if (n > 0 && n < 4096) {
                std::string blob((size_t)n, '\0');
                rewind(f);
                if (fread(&blob[0], 1, blob.size(), f) == blob.size()) world_.brain().deserialize(blob);
            }
        }
        fclose(f);
    }
    // The AI lifecycle starts with the world: personality/relationship/memory sidecars are tied
    // to this save path and this profile key, and every GRU hidden state starts at zero.
    ai_.setTactical(tacticalLoaded_ ? &tactical_ : nullptr);
    ai_.setSlm(slmLoaded_ ? &slm_ : nullptr);
    {
        std::string aiErr;
        ai_.begin(world_, savePath_.c_str(), profileKey_.c_str(), nowMs, &aiErr);
        if (!aiErr.empty()) lastError_ = aiErr;
    }
    loginPackets(nowMs);
#ifdef __3DS__
    // Debug hook for automated emulator tests: sdmc:/3ds/w3dproto/offline_chat.txt contains one
    // free-form player line. It is consumed once and answered asynchronously by the SLM.
    if (FILE* cf = std::fopen("sdmc:/3ds/w3dproto/offline_chat.txt", "rb")) {
        char buf[160] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, cf);
        std::fclose(cf);
        std::remove("sdmc:/3ds/w3dproto/offline_chat.txt");
        if (n > 0 && buf[0]) ai_.requestChatReply(world_, 0, std::string(buf), nowMs);
    }
#endif
    return true;
}

void OfflineSession::syncProfiles() {
    if (!inWorld_) return;
    for (int i = 0; i < kMaxParty + 1; ++i) world_.syncProfileFromEntity(i);
    save_.player = world_.playerProfile();
    for (int i = 0; i < kMaxParty; ++i) save_.bots[(size_t)i] = world_.botProfile(i);
    save_.quests = world_.questLog();
    save_.completedQuests = world_.completedQuests();
    save_.companionMask = world_.partyMask();
    save_.commands.tank = world_.bot(0) ? world_.bot(0)->tacticalMode : 1;
    save_.commands.healer = world_.bot(1) ? world_.bot(1)->tacticalMode : 1;
    save_.commands.dps1 = world_.bot(2) ? world_.bot(2)->tacticalMode : 1;
    save_.commands.dps2 = world_.bot(3) ? world_.bot(3)->tacticalMode : 1;
    save_.items.clear();
    for (int i = 0; i < kMaxItemInstances; ++i) {
        const ItemInstance* it = world_.itemAt(i);
        if (it && it->used) save_.items.push_back(*it);
    }
    save_.nextItemId = world_.nextItemId();
    save_.loot = world_.lootSettings();
    if (save_.active < 4) save_.roster[save_.active] = save_.player;
}

bool OfflineSession::save(std::string* errOut) {
    std::string err;
    syncProfiles();
    save_.version = kSaveVersion;
    save_.profileId = profileKey_;
    if (save_.playTimeSec == 0) save_.playTimeSec = 1;
    if (!saveOffline(savePath_.c_str(), save_, err)) {
        lastError_ = err;
        if (errOut) *errOut = err;
        return false;
    }
    if (errOut) errOut->clear();
    return true;
}

void OfflineSession::leaveWorld() {
    if (!inWorld_) return;
    ai_.end(world_);
    save();
    const std::string memPath = savePath_ + ".mem";
    FILE* f = fopen(memPath.c_str(), "wb");
    if (f) {
        const std::string blob = world_.brain().serialize();
        fwrite(blob.data(), 1, blob.size(), f);
        fclose(f);
    }
    inWorld_ = false;
    closeTrade(false);
    world_.clearEvents();
    setTacticalPolicy(nullptr);   // keep the loaded model, but no decisions outside the world
}

bool OfflineSession::loadTacticalModel(const char* path) {
    tacticalLoaded_ = path && tactical_.load(path);
    setTacticalPolicy(tacticalLoaded_ ? &tactical_ : nullptr);
    if (tacticalLoaded_) tactical_.resetStates();
    return tacticalLoaded_;
}

bool OfflineSession::loadSpeechModel(const char* path) {
    std::string err;
    slmLoaded_ = path && slm_.load(path, &err);
    if (!slmLoaded_) slm_.clear();   // never keep a half-loaded 11 MB blob in the game heap
    ai_.setSlm(slmLoaded_ ? &slm_ : nullptr);
    if (!slmLoaded_) lastError_ = err.empty() ? "speech model unavailable" : err;
    return slmLoaded_;
}

// ---------------------------------------------------------------- packet plumbing
void OfflineSession::send(uint16_t op, Bytes data) {
    outgoing_.emplace_back(op, std::move(data));
    stats.maxOutQueue = std::max<uint32_t>(stats.maxOutQueue, (uint32_t)outgoing_.size());
}

void OfflineSession::flush() {
    if (outgoing_.empty()) return;
    std::vector<std::pair<uint16_t, Bytes>> out;
    out.swap(outgoing_);
    if (!sink_) return;
    for (auto& p : out) {
        ++stats.packetsOut;
        sink_(p.first, p.second);
    }
}

void OfflineSession::sendUpdateObject(const Bytes& body) { send(SMSG_UPDATE_OBJECT, body); }

void OfflineSession::sendChat(uint8_t type, uint64_t sender, const std::string& text, const std::string& name) {
    Writer w;
    w.u8(type);
    w.u32(7);   // LANG_COMMON
    if (type == 0x0B || type == 0x0C || type == 0x0D || type == 0x1A) {
        w.u64(sender);
        w.u32((uint32_t)name.size() + 1);
        w.raw(name.c_str(), name.size() + 1);
        w.u64(0);
    } else if (type == 0x00 || type == 0x01 || type == 0x05) {
        w.u64(sender);
        w.u64(sender);
    } else {
        w.u64(sender);
    }
    w.u32((uint32_t)text.size() + 1);
    w.raw(text.c_str(), text.size() + 1);
    w.u8(0);
    send(SMSG_MESSAGECHAT, w.b);
}

void OfflineSession::errorLine(const std::string& text, uint32_t nowMs) { (void)nowMs; sendChat(0x0A, 0, text); }

void OfflineSession::sendSelfFields() {
    Entity* p = world_.player();
    if (!p) return;
    FieldSet f;
    f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, p->hp));
    f.set(UF::UNIT_MAXHEALTH, p->maxHp);
    f.set(UF::UNIT_POWER1 + p->powerType, wirePower(*p));
    f.set(UF::UNIT_MAXPOWER1 + p->powerType, p->maxPower);
    f.set(UF::UNIT_LEVEL, p->level);
    f.set(UF::PLAYER_XP, p->levelXp);
    f.set(UF::PLAYER_NEXT_LEVEL_XP, p->nextLevelXp);
    f.set(UF::PLAYER_FIELD_COINAGE, p->money);
    f.set(UF::PLAYER_FLAGS, ghost_ ? 0x10u : 0u);
    UpdateBuilder u;
    addValues(u, p->guid, f);
    sendUpdateObject(u.finish());
}

void OfflineSession::sendInventory() {
    Entity* p = world_.player();
    if (!p) return;
    const CharacterProfile& pr = world_.playerProfile();
    UpdateBuilder u;
    FieldSet self;
    // Every carried item is a world object whose GUID *is* its instance id: ownership and the
    // client's inventory slots can never disagree.
    for (int slot = 0; slot < 19; ++slot) {
        const uint64_t id = pr.equipIds[(size_t)slot];
        if (!id) {
            self.set((uint16_t)(UF::PLAYER_VISIBLE_ITEM_1_0 + UF::PLAYER_VISIBLE_ITEM_STRIDE * slot), 0);
            continue;
        }
        const ItemInstance* inst = world_.item(id);
        if (!inst) continue;
        self.set((uint16_t)(UF::PLAYER_VISIBLE_ITEM_1_0 + UF::PLAYER_VISIBLE_ITEM_STRIDE * slot), inst->entry);
        const uint64_t g = 0x4000000000000000ull | id;
        const uint16_t f = (uint16_t)(UF::PLAYER_FIELD_INV_SLOT_HEAD + slot * 2);
        self.set(f, (uint32_t)g);
        self.set((uint16_t)(f + 1), (uint32_t)(g >> 32));
        FieldSet it;
        it.set(UF::OBJECT_GUID, (uint32_t)g);
        it.set((uint16_t)(UF::OBJECT_GUID + 1), (uint32_t)(g >> 32));
        it.set(UF::OBJECT_TYPE, 0x3);
        it.set(UF::OBJECT_ENTRY, inst->entry);
        it.set(UF::OBJECT_SCALE_X, 0x3F800000u);
        it.set(UF::ITEM_FIELD_STACK_COUNT, inst->count ? inst->count : 1);
        if (inst->maxDurability) {
            it.set(UF::ITEM_FIELD_DURABILITY, inst->durability);
            it.set(UF::ITEM_FIELD_MAXDURABILITY, inst->maxDurability);
        }
        addCreateItem(u, g, it);
    }
    // Backpack: logical slot i is the client's self slot 23 + i.
    for (int i = 0; i < kBagSlots; ++i) {
        const uint64_t id = pr.bagIds[(size_t)i];
        if (!id) continue;
        const ItemInstance* inst = world_.item(id);
        if (!inst) continue;
        const uint64_t g = 0x4000000000000000ull | id;
        const int slot = 23 + i;
        const uint16_t f = (uint16_t)(UF::PLAYER_FIELD_INV_SLOT_HEAD + slot * 2);
        self.set(f, (uint32_t)g);
        self.set((uint16_t)(f + 1), (uint32_t)(g >> 32));
        FieldSet it;
        it.set(UF::OBJECT_GUID, (uint32_t)g);
        it.set((uint16_t)(UF::OBJECT_GUID + 1), (uint32_t)(g >> 32));
        it.set(UF::OBJECT_TYPE, 0x3);
        it.set(UF::OBJECT_ENTRY, inst->entry);
        it.set(UF::OBJECT_SCALE_X, 0x3F800000u);
        it.set(UF::ITEM_FIELD_STACK_COUNT, inst->count ? inst->count : 1);
        addCreateItem(u, g, it);
    }
    addValues(u, p->guid, self);
    sendUpdateObject(u.finish());
}

void OfflineSession::sendVisibleItems(int owner) {
    if (owner <= 0 || owner > kMaxParty) return;
    const Entity* b = world_.bot(owner - 1);
    if (!b) return;
    const CharacterProfile& pr = world_.botProfile(owner - 1);
    FieldSet f;
    for (int slot = 0; slot < 19; ++slot)
        f.set((uint16_t)(UF::PLAYER_VISIBLE_ITEM_1_0 + UF::PLAYER_VISIBLE_ITEM_STRIDE * slot), pr.equipment[(size_t)slot]);
    UpdateBuilder u;
    addValues(u, b->guid, f);
    sendUpdateObject(u.finish());
}

uint64_t OfflineSession::playerItemId(uint8_t bag, uint8_t slot) const {
    const CharacterProfile& p = world_.playerProfile();
    if (bag == kBagSelf) {
        if (slot < 19) return p.equipIds[(size_t)slot];
        if (slot >= 23 && slot < 23 + kBagSlots) return p.bagIds[(size_t)(slot - 23)];
    }
    return 0;
}

void OfflineSession::handleItemAction(uint16_t op, const Bytes& data, uint32_t nowMs) {
    Reader r(data);
    if (op == CMSG_AUTOEQUIP_ITEM) {
        const uint8_t bag = r.u8(), slot = r.u8();
        if (r.bad) return;
        const uint64_t id = playerItemId(bag, slot);
        if (!id) return;
        if (world_.equipFromBag(0, id, nowMs)) {
            sendInventory();
            sendSelfFields();
        }
        return;
    }
    if (op == CMSG_AUTOSTORE_BAG_ITEM) {
        const uint8_t bag = r.u8(), slot = r.u8();
        r.u8();   // destination: any bag slot
        if (r.bad || bag != kBagSelf || slot >= 19) return;
        if (world_.unequipSlot(0, slot, nowMs)) {
            sendInventory();
            sendSelfFields();
        }
        return;
    }
    if (op == CMSG_DESTROYITEM) {
        const uint8_t bag = r.u8(), slot = r.u8();
        const uint8_t count = r.u8();
        if (r.bad) return;
        const uint64_t id = playerItemId(bag, slot);
        ItemInstance* it = world_.item(id);
        if (!it || it->equipped) return;
        if (count >= it->count) {
            world_.destroyItem(id);
        } else {
            it->count = (uint16_t)(it->count - std::max<uint8_t>(1, count));
        }
        world_.refreshProfileItems(0);
        sendInventory();
    }
}

void OfflineSession::sendPartyList() {
    uint32_t n = 0;
    for (int i = 0; i < kMaxParty; ++i) if (world_.companionInParty(i)) ++n;
    Writer w;
    w.u8(0);       // not a raid
    w.u8(0);       // our subgroup / assistant
    w.u32(n);
    for (int i = 0; i < kMaxParty; ++i) {
        if (!world_.companionInParty(i)) continue;
        const CharacterProfile& b = world_.botProfile(i);
        w.cstr(b.name);
        w.u64(b.guid);
        w.u8(1);   // online
        w.u8(0);   // subgroup
    }
    w.u64(playerGuid_);   // we are the leader
    w.u8(0);               // loot method: free for all
    w.u64(0);
    w.u8(0);
    w.u8(0);               // difficulty (1.11+)
    send(SMSG_GROUP_LIST, w.b);
}

void OfflineSession::sendPartyStats() {
    for (int i = 0; i < kMaxParty; ++i) {
        if (!world_.companionInParty(i)) continue;
        const Entity* b = world_.bot(i);
        if (!b) continue;
        Writer w;
        w.packedGuid(b->guid);
        w.u32(0xFF);   // status, hp, max hp, power type, power, max power, level, zone
        w.u8(b->alive() ? 1 : (b->dead ? 4 : 1));
        w.u16((uint16_t)std::max<int32_t>(0, b->hp));
        w.u16((uint16_t)b->maxHp);
        w.u8(b->powerType);
        w.u16((uint16_t)std::max<int32_t>(0, b->power));
        w.u16((uint16_t)b->maxPower);
        w.u16(b->level);
        w.u16((uint16_t)(world_.zoneId() ? world_.zoneId() : (data_ ? data_->zoneId : 0)));
        send(SMSG_PARTY_MEMBER_STATS_FULL, w.b);
    }
}

void OfflineSession::sendCreatureQuery(uint32_t entry) {
    const CreatureTemplate* t = data_ ? data_->creature(entry) : nullptr;
    Writer w;
    if (!t) { w.u32(entry | 0x80000000u); send(SMSG_CREATURE_QUERY_RESPONSE, w.b); return; }
    w.u32(entry);
    w.cstr(t->name);
    w.cstr(""); w.cstr(""); w.cstr("");
    w.cstr(t->subname);
    w.u32(0);                    // type flags
    w.u32(t->creatureType);
    w.u32(0);                    // family
    w.u32(t->rank);
    w.u32(0);                    // pet display
    w.u32(0);                    // pet level
    w.u32(t->displayId);
    w.u8(0); w.u8(0);
    send(SMSG_CREATURE_QUERY_RESPONSE, w.b);
}

void OfflineSession::sendPlayerName(uint64_t guid) {
    std::string name;
    uint32_t race = 1, gender = 0, cls = 1;
    if (guid == playerGuid_) {
        name = world_.playerProfile().name;
        race = world_.playerProfile().race;
        gender = world_.playerProfile().gender;
        cls = world_.playerProfile().cls;
    } else {
        for (int i = 0; i < kMaxParty; ++i)
            if (world_.botProfile(i).guid == guid) {
                name = world_.botProfile(i).name;
                race = world_.botProfile(i).race;
                gender = world_.botProfile(i).gender;
                cls = world_.botProfile(i).cls;
            }
    }
    if (name.empty()) return;
    Writer w;
    w.u64(guid);
    w.cstr(name);
    w.cstr("");       // realm
    w.u32(race);
    w.u32(gender);
    w.u32(cls);
    send(SMSG_NAME_QUERY_RESPONSE, w.b);
}

void OfflineSession::sendItemQuery(uint32_t entry) {
    Writer w;
    const ItemTemplate* t = data_ ? data_->item(entry) : nullptr;
    if (!t) { w.u32(entry | 0x80000000u); send(SMSG_ITEM_QUERY_SINGLE_RESPONSE, w.b); return; }
    w.u32(entry);
    w.u32(t->cls);
    w.u32(t->subclass);
    w.cstr(t->name);
    w.cstr(""); w.cstr(""); w.cstr("");
    w.u32(t->displayId);
    w.u32(t->quality);
    w.u32(0);                 // flags
    w.u32(t->buyPrice);
    w.u32(t->sellPrice);
    w.u32(t->inventoryType);
    w.u32(t->requiredClassMask);   // allowable class mask
    w.u32(0);                       // allowable race
    w.u32(t->itemLevel);
    w.u32(t->requiredLevel);
    w.u32(t->requiredSkill); w.u32(t->requiredSkillRank);
    for (int i = 0; i < 5; ++i) w.u32(0);   // spell, honor, city, rep faction, rep rank
    w.u32(0);                 // max count
    w.u32(t->maxStack);
    w.u32(0);                 // container slots
    // P6: real stat lines (ItemModType: 3 agi, 4 str, 5 int, 6 spi, 7 sta).
    {
        static const int kTypes[5] = {4, 3, 7, 5, 6};
        for (int i = 0; i < 5; ++i) {
            w.u32(t->stats[(size_t)i] ? (uint32_t)kTypes[i] : 0u);
            w.u32((uint32_t)std::max<int32_t>(0, t->stats[(size_t)i]));
        }
        for (int i = 0; i < 5; ++i) { w.u32(0); w.u32(0); }
    }
    for (int i = 0; i < 5; ++i) {
        w.f32(i == 0 ? t->dmgMin : 0.0f);
        w.f32(i == 0 ? t->dmgMax : 0.0f);
        w.u32(0);             // damage school
    }
    w.u32(t->armor);
    for (int i = 0; i < 6; ++i) w.u32(0);   // resistances
    w.u32(t->delayMs);
    w.u32(0);                 // ammo type
    w.f32(0.0f);              // ranged range modifier
    for (int i = 0; i < 5; ++i) { for (int k = 0; k < 6; ++k) w.u32(0); }   // spell, trigger, charges, cd, category, cat cd
    w.u32(t->bindType);       // bonding
    w.cstr(t->description);
    w.u32(0); w.u32(0); w.u32(0);   // page text, language, page material
    w.u32(0);                 // start quest
    w.u32(0);                 // lock id
    w.u32(0); w.u32(0); w.u32(0); w.u32(t->block); w.u32(0);   // material, sheath, random property, block, item set
    w.u32(t->inventoryType ? 60u : 0u);     // max durability
    send(SMSG_ITEM_QUERY_SINGLE_RESPONSE, w.b);
}

void OfflineSession::sendSpellStart(const Entity& caster, uint32_t spell, uint64_t target, uint32_t castMs, uint8_t school) {
    (void)school;
    Writer w;
    w.packedGuid(0);
    w.packedGuid(caster.guid);
    w.u32(spell);
    w.u16(0);            // cast flags
    w.u32(castMs);
    if (target && target != caster.guid) {
        w.u16(0x0002);   // TARGET_FLAG_UNIT
        w.packedGuid(target);
    } else {
        w.u16(0);
    }
    send(SMSG_SPELL_START, w.b);
}

void OfflineSession::sendSpellGo(const Entity& caster, uint32_t spell, uint64_t target, uint8_t school) {
    (void)school;
    Writer w;
    w.packedGuid(0);
    w.packedGuid(caster.guid);
    w.u32(spell);
    w.u16(0);            // cast flags
    if (target && target != caster.guid) {
        w.u8(1);
        w.u64(target);
        w.u8(0);         // misses
        w.u16(0x0002);
        w.packedGuid(target);
    } else {
        w.u8(0);
        w.u8(0);
        w.u16(0);
    }
    send(SMSG_SPELL_GO, w.b);
}

void OfflineSession::sendCastFailed(const Entity& caster, uint32_t spell, uint8_t reason) {
    // Translate the simulation's internal reason into 1.12 SpellCastResult codes the client knows.
    uint8_t out = 0;
    switch (reason) {
        case 1: out = 31; break;   // busy / another spell in progress
        case 2: out = 26; break;   // global cooldown: not ready
        case 3: out = 26; break;   // cooldown: not ready
        case 4: out = 77; break;   // not enough power
        case 5: case 6: case 8: case 10: out = 10; break;   // bad targets
        case 7: out = 4; break;    // out of range
        default: out = 0; break;   // generic failure
    }
    if (reason == 35) {   // interrupted
        Writer f;
        f.u64(caster.guid);
        f.u32(spell);
        f.u8(35);
        send(SMSG_SPELL_FAILURE, f.b);
        return;
    }
    Writer w;
    w.u32(spell);
    w.u8(2);        // failed
    w.u8(out);
    send(SMSG_CAST_FAILED, w.b);
}

// ---------------------------------------------------------------- login
void OfflineSession::loginPackets(uint32_t nowMs) {
    (void)nowMs;
    Entity* p = world_.player();
    if (!p || !data_) return;

    // Server clock (the sky follows it): 12:00, normal speed.
    {
        Writer w;
        w.u32((12u << 6) | 0u);
        w.f32(1.0f / 60.0f);
        send(SMSG_LOGIN_SETTIMESPEED, w.b);
    }

    UpdateBuilder u;
    // ---- self: full player fields
    {
        const CharacterProfile& pr = world_.playerProfile();
        FieldSet f;
        f.set(UF::OBJECT_GUID, (uint32_t)p->guid);
        f.set((uint16_t)(UF::OBJECT_GUID + 1), (uint32_t)(p->guid >> 32));
        f.set(UF::OBJECT_TYPE, 0x19);
        f.set(UF::OBJECT_ENTRY, 0);
        f.set(UF::OBJECT_SCALE_X, 0x3F800000u);
        f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, p->hp));
        f.set(UF::UNIT_MAXHEALTH, p->maxHp);
        f.set(UF::UNIT_LEVEL, p->level);
        f.set(UF::UNIT_FACTIONTEMPLATE, 1);
        f.set(UF::UNIT_BYTES_0, (uint32_t)pr.race | ((uint32_t)pr.cls << 8) | ((uint32_t)pr.gender << 16) |
                                      ((uint32_t)pr.powerType << 24));
        f.set(UF::UNIT_POWER1 + pr.powerType, wirePower(*p));
        f.set(UF::UNIT_MAXPOWER1 + pr.powerType, p->maxPower);
        f.set(UF::UNIT_DISPLAYID, nativeDisplay(pr.race, pr.gender));
        f.set(UF::UNIT_NATIVEDISPLAYID, nativeDisplay(pr.race, pr.gender));
        f.set(UF::UNIT_BOUNDINGRADIUS, 0x3F000000u);
        f.set(UF::UNIT_COMBATREACH, 0x3FC00000u);
        f.set(UF::PLAYER_FLAGS, 0);
        f.set(UF::PLAYER_BYTES, (uint32_t)pr.skin | ((uint32_t)pr.face << 8) | ((uint32_t)pr.hairStyle << 16) |
                                    ((uint32_t)pr.hairColor << 24));
        f.set(UF::PLAYER_BYTES_2, pr.facialHair);
        f.set(UF::PLAYER_XP, p->levelXp);
        f.set(UF::PLAYER_NEXT_LEVEL_XP, p->nextLevelXp);
        f.set(UF::PLAYER_FIELD_COINAGE, p->money);
        addCreate(u, p->guid, 4, kUfSelf | kUfAll, p->x, p->y, p->z, p->o, f);
    }
    // ---- the four companions
    for (int i = 0; i < kMaxParty; ++i) {
        const Entity* b = world_.bot(i);
        if (!b) continue;
        const CharacterProfile& pr = world_.botProfile(i);
        FieldSet f;
        f.set(UF::OBJECT_GUID, (uint32_t)b->guid);
        f.set((uint16_t)(UF::OBJECT_GUID + 1), (uint32_t)(b->guid >> 32));
        f.set(UF::OBJECT_TYPE, 0x19);
        f.set(UF::OBJECT_SCALE_X, 0x3F800000u);
        f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, b->hp));
        f.set(UF::UNIT_MAXHEALTH, b->maxHp);
        f.set(UF::UNIT_LEVEL, b->level);
        f.set(UF::UNIT_FACTIONTEMPLATE, 1);
        f.set(UF::UNIT_BYTES_0, (uint32_t)pr.race | ((uint32_t)pr.cls << 8) | ((uint32_t)pr.gender << 16) |
                                      ((uint32_t)pr.powerType << 24));
        f.set(UF::UNIT_POWER1 + pr.powerType, wirePower(*b));
        f.set(UF::UNIT_MAXPOWER1 + pr.powerType, b->maxPower);
        f.set(UF::UNIT_DISPLAYID, nativeDisplay(pr.race, pr.gender));
        f.set(UF::UNIT_NATIVEDISPLAYID, nativeDisplay(pr.race, pr.gender));
        f.set(UF::UNIT_BOUNDINGRADIUS, 0x3F000000u);
        f.set(UF::UNIT_COMBATREACH, 0x3FC00000u);
        f.set(UF::PLAYER_BYTES, (uint32_t)pr.skin | ((uint32_t)pr.face << 8) | ((uint32_t)pr.hairStyle << 16) |
                                    ((uint32_t)pr.hairColor << 24));
        f.set(UF::PLAYER_BYTES_2, pr.facialHair);
        for (int slot = 0; slot < 19; ++slot)
            f.set((uint16_t)(UF::PLAYER_VISIBLE_ITEM_1_0 + UF::PLAYER_VISIBLE_ITEM_STRIDE * slot), pr.equipment[(size_t)slot]);
        addCreate(u, b->guid, 4, kUfHighGuid, b->x, b->y, b->z, b->o, f);
    }
    // ---- nearby creatures
    float px = p->x, py = p->y;
    for (int i = 0; i < kMaxEntities; ++i) {
        const Entity* e = world_.byIndex(i);
        if (!e || !e->used || e->objType != 3) continue;
        const float dx = e->x - px, dy = e->y - py;
        if (dx * dx + dy * dy > 150.0f * 150.0f) continue;
        FieldSet f;
        f.set(UF::OBJECT_GUID, (uint32_t)e->guid);
        f.set((uint16_t)(UF::OBJECT_GUID + 1), (uint32_t)(e->guid >> 32));
        f.set(UF::OBJECT_TYPE, 0x9);
        f.set(UF::OBJECT_ENTRY, e->entry);
        f.set(UF::OBJECT_SCALE_X, 0x3F800000u);
        f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, e->hp));
        f.set(UF::UNIT_MAXHEALTH, e->maxHp);
        f.set(UF::UNIT_LEVEL, e->level);
        f.set(UF::UNIT_FACTIONTEMPLATE, e->faction);
        f.set(UF::UNIT_BYTES_0, 0u | (1u << 8) | (0u << 16) | ((uint32_t)e->powerType << 24));
        f.set(UF::UNIT_POWER1 + e->powerType, wirePower(*e));
        f.set(UF::UNIT_MAXPOWER1 + e->powerType, e->maxPower);
        f.set(UF::UNIT_DISPLAYID, (uint32_t)e->displayId);
        f.set(UF::UNIT_NATIVEDISPLAYID, (uint32_t)e->displayId);
        f.set(UF::UNIT_NPC_FLAGS, e->npcFlags);
        f.set(UF::UNIT_BOUNDINGRADIUS, 0x3F000000u);
        f.set(UF::UNIT_COMBATREACH, 0x3FC00000u);
        if (e->dead) f.set(UF::UNIT_DYNAMIC_FLAGS, 1);
        addCreate(u, e->guid, 3, kUfHighGuid, e->x, e->y, e->z, e->o, f);
    }
    sendUpdateObject(u.finish());

    // ---- spell book and action bar
    {
        const CharacterProfile& pr = world_.playerProfile();
        Writer w;
        w.u8(0);
        w.u16(pr.spellCount);
        for (uint8_t i = 0; i < pr.spellCount; ++i) { w.u16((uint16_t)pr.spells[i]); w.u16(i); }
        w.u16(0);   // no cooldowns
        send(SMSG_INITIAL_SPELLS, w.b);
    }
    {
        Writer w;
        uint32_t bar[120] = {0};
        bar[0] = 6603;
        const CharacterProfile& pr = world_.playerProfile();
        for (uint8_t i = 0; i < pr.spellCount && i + 1 < 120; ++i)
            if (pr.spells[i] != 6603) bar[i + 1] = pr.spells[i];
        for (int i = 0; i < 120; ++i) w.u32(bar[i]);
        send(SMSG_ACTION_BUTTONS, w.b);
    }

    sendInventory();
    sendPartyList();
    sendPartyStats();
    sendChat(0x0A, 0, "Offline world: " + (data_ ? data_->name : std::string("unnamed")) +
                            ". Party commands: /p follow, assist, stay, retreat.");
    if (ghost_) errorLine("You are a ghost: reclaim your corpse to return to life.", 0);
}

// ---------------------------------------------------------------- client packets
void OfflineSession::onClientPacket(uint16_t op, const Bytes& data, uint32_t nowMs) {
    if (!inWorld_) return;
    ++stats.packetsIn;
    if (incoming_.size() > 256) return;   // a runaway client must not grow the queue without bound
    incoming_.emplace_back(op, data);
    (void)nowMs;
}

void OfflineSession::handleMovement(const Bytes& data, uint32_t nowMs) {
    Entity* p = world_.player();
    if (!p) return;
    Reader r(data);
    MovementInfo m;
    if (!readMovementInfo(r, m)) return;
    if (!(m.x > -1e6f && m.x < 1e6f && m.y > -1e6f && m.y < 1e6f && m.z > -1e6f && m.z < 1e6f)) return;
    // The client is the authority for its own position in offline mode; the simulation consumes it.
    float o = m.o;
    if (!(o >= 0.0f)) o = 0.0f;
    world_.setPosition(*p, m.x, m.y, m.z, normalizeAngle(o));
    (void)nowMs;
}

void OfflineSession::handleAttack(const Bytes& data, uint32_t nowMs) {
    Entity* p = world_.player();
    if (!p) return;
    Reader r(data);
    const uint64_t g = r.u64();
    if (r.bad) return;
    Entity* t = world_.entity(g);
    if (!t || !t->alive()) { send(SMSG_ATTACKSWING_DEADTARGET); return; }
    if (!world_.hostileTowards(*p, *t)) { send(SMSG_ATTACKSWING_CANT_ATTACK); return; }
    if (!world_.inMeleeRange(*p, *t)) { send(SMSG_ATTACKSWING_NOTINRANGE); return; }
    const float want = std::atan2(t->y - p->y, t->x - p->x);
    float diff = p->o - want;
    while (diff > 3.14159265f) diff -= 6.2831853f;
    while (diff < -3.14159265f) diff += 6.2831853f;
    if (std::fabs(diff) > 1.5707963f) { send(SMSG_ATTACKSWING_BADFACING); return; }
    if (!world_.startAttack(*p, g, nowMs)) send(SMSG_ATTACKSWING_CANT_ATTACK);
}

void OfflineSession::handleCast(const Bytes& data, uint32_t nowMs) {
    Entity* p = world_.player();
    if (!p) return;
    Reader r(data);
    const uint32_t spell = r.u32();
    const uint16_t mask = r.u16();
    uint64_t target = 0;
    if (!r.bad && (mask & 0x0002)) target = r.packedGuid();
    if (r.bad) return;
    if (spell == 6603) return;   // Attack is a toggle, never a cast (the client enforces this too)
    // No unit target in the packet means: self / no explicit target. Ground-target spells are not
    // supported yet, so resolving to self is the correct, safe default.
    if (!target) target = p->guid;
    world_.tryCast(*p, spell, target, nowMs);
}

void OfflineSession::handleLoot(uint16_t op, const Bytes& data, uint32_t nowMs) {
    Entity* p = world_.player();
    if (!p) return;
    Reader r(data);
    if (op == CMSG_LOOT) {
        const uint64_t g = r.u64();
        Entity* corpse = world_.entity(g);
        std::string why;
        if (!corpse || !world_.openLoot(*corpse, nowMs, &why)) {
            Writer w;
            w.u64(g);
            w.u8(0);
            w.u8(why.find("far") != std::string::npos ? 4 : 0);
            send(SMSG_LOOT_RESPONSE, w.b);
            if (!why.empty()) errorLine(why, nowMs);
            return;
        }
        lootGuid_ = g;
        ++stats.loots;
        Writer w;
        w.u64(g);
        w.u8(1);
        w.u32(corpse->lootMoney);
        uint8_t n = 0;
        for (uint8_t i = 0; i < corpse->lootCount; ++i)
            if (!corpse->loot[i].taken) ++n;
        w.u8(n);
        for (uint8_t i = 0; i < corpse->lootCount; ++i) {
            if (corpse->loot[i].taken) continue;
            const ItemTemplate* it = data_ ? data_->item(corpse->loot[i].item) : nullptr;
            w.u8(i);
            w.u32(corpse->loot[i].item);
            w.u32(corpse->loot[i].count);
            w.u32(it ? it->displayId : 0);
            w.u32(0);
            w.u32(0);
            w.u8(0);
        }
        send(SMSG_LOOT_RESPONSE, w.b);
        return;
    }
    if (op == CMSG_LOOT_MONEY) {
        Entity* corpse = world_.entity(lootGuid_);
        if (!corpse) return;
        const uint32_t m = world_.takeLootMoney(*corpse, nowMs);
        if (m) {
            send(SMSG_LOOT_CLEAR_MONEY);
            sendSelfFields();
            char line[64];
            std::snprintf(line, sizeof line, "You loot %u copper.", (unsigned)m);
            sendChat(0x0A, 0, line);
        }
        return;
    }
    if (op == CMSG_AUTOSTORE_LOOT_ITEM) {
        const uint8_t slot = r.u8();
        Entity* corpse = world_.entity(lootGuid_);
        if (!corpse) return;
        if (world_.takeLoot(*corpse, slot, nowMs)) {
            Writer w;
            w.u8(slot);
            send(SMSG_LOOT_REMOVED, w.b);
            sendInventory();
        }
        return;
    }
    if (op == CMSG_LOOT_RELEASE) {
        Writer w;
        w.u64(lootGuid_);
        w.u8(1);
        send(SMSG_LOOT_RELEASE_RESPONSE, w.b);
        lootGuid_ = 0;
        return;
    }
}

// ---------------------------------------------------------------- P6-I: quests and vendors
const QuestDef* OfflineSession::questDef(uint32_t id) const {
    if (!data_) return nullptr;
    for (const QuestDef& q : data_->quests)
        if (q.id == id) return &q;
    return nullptr;
}

Entity* OfflineSession::npcFor(uint64_t guid) {
    Entity* e = world_.entity(guid);
    if (!e || !e->used || e->objType != 3) return nullptr;
    return e;
}

void OfflineSession::handleAreaTrigger(const Bytes& data, uint32_t nowMs) {
    if (!data_ || !world_.player()) return;
    Reader r(data);
    const uint32_t triggerId = r.u32();
    if (r.bad) return;
    const AreaTriggerTeleport* t = data_->teleport(triggerId);
    if (!t) return;   // a message-only trigger: nothing to transfer
    if (t->requiredLevel && world_.playerProfile().level < t->requiredLevel) {
        sendChat(0x0A, 0, "You must be at least level " + std::to_string(t->requiredLevel) + " to enter.");
        return;
    }
    auto requiredItemName = [&](uint32_t entry) {
        const ItemTemplate* it = data_->item(entry);
        return it ? it->name : ("item " + std::to_string(entry));
    };
    if (t->requiredItem && !world_.playerHasItem(t->requiredItem)) {
        sendChat(0x0A, 0, "You must have " + requiredItemName(t->requiredItem) + " to enter.");
        return;
    }
    if (t->requiredItem2 && !world_.playerHasItem(t->requiredItem2)) {
        sendChat(0x0A, 0, "You must have " + requiredItemName(t->requiredItem2) + " to enter.");
        return;
    }
    if (t->requiredQuestDone && !world_.questDone(t->requiredQuestDone)) {
        std::string title = "the required quest";
        for (const QuestDef& q : data_->quests)
            if (q.id == t->requiredQuestDone) { title = q.title; break; }
        sendChat(0x0A, 0, "You must complete " + title + " first.");
        return;
    }
    // The client has already validated the trigger volume and sent CMSG_AREATRIGGER. Answer with
    // the same packet pair a 1.12 server uses: transfer notice, then the destination world.
    Writer pending;
    pending.u32(t->targetMap);
    send(SMSG_TRANSFER_PENDING, pending.b);
    Writer world;
    world.u32(t->targetMap);
    world.f32(t->x); world.f32(t->y); world.f32(t->z); world.f32(t->o);
    send(SMSG_NEW_WORLD, world.b);

    mapId_ = t->targetMap;
    save_.player.mapId = mapId_;
    save_.player.x = t->x; save_.player.y = t->y; save_.player.z = t->z; save_.player.o = t->o;
    target_ = 0;
    lootGuid_ = 0;
    lastMoveSend_ = 0;
    world_.teleportTo(t->targetMap, t->x, t->y, t->z, t->o, nowMs);
    sendSelfFields();
    sendPartyList();
}

void OfflineSession::sendQuestLog() {
    Entity* p = world_.player();
    if (!p) return;
    const std::vector<QuestLogEntry>& log = world_.questLog();
    FieldSet f;
    for (int slot = 0; slot < 20; ++slot) {
        uint32_t id = 0, counters = 0, timer = 0;
        if ((size_t)slot < log.size()) {
            const QuestLogEntry& e = log[(size_t)slot];
            id = e.id;
            counters = (uint32_t)e.kills[0] & 0x3Fu;
            if (e.complete) counters |= 1u << 24;
        }
        const uint16_t base = (uint16_t)(UF::PLAYER_QUEST_LOG_1_1 + 3 * slot);
        f.set(base, id);
        f.set((uint16_t)(base + 1), counters);
        f.set((uint16_t)(base + 2), timer);
    }
    UpdateBuilder u;
    addValues(u, p->guid, f);
    sendUpdateObject(u.finish());
}

void OfflineSession::sendQuestQuery(uint32_t questId) {
    const QuestDef* q = questDef(questId);
    if (!q) {
        Writer w;
        w.u32(questId);
        w.u32(0);
        send(SMSG_QUEST_QUERY_RESPONSE, w.b);
        return;
    }
    Writer w;
    w.u32(q->id);
    w.u32(0);                       // method
    w.u32(q->level);
    w.u32(0);                       // zone or sort
    w.u32(0);                       // type
    for (int i = 0; i < 4; ++i) w.u32(0);   // reputation fields
    w.u32(0);                       // next in chain
    w.u32(q->rewardMoney);
    w.u32(q->rewardMoney);          // money at max level
    w.u32(0);                       // reward spell
    w.u32(0);                       // source item
    w.u32(0);                       // flags
    for (int i = 0; i < 4; ++i) {
        w.u32(q->rewardItems[(size_t)i]);
        w.u32(q->rewardItems[(size_t)i] ? (q->rewardCounts[(size_t)i] ? q->rewardCounts[(size_t)i] : 1) : 0);
    }
    for (int i = 0; i < 6; ++i) { w.u32(0); w.u32(0); }   // choice rewards
    w.u32(0); w.f32(0); w.f32(0); w.u32(0);               // point of interest
    w.cstr(q->title);
    w.cstr(q->objective.text);
    w.cstr(q->details);
    w.cstr(q->completion);
    for (int i = 0; i < 4; ++i) {
        const bool first = i == 0;
        w.u32(first ? q->objective.target : 0);
        w.u32(first ? q->objective.count : 0);
        w.u32(0);   // item objective
        w.u32(0);
    }
    for (int i = 0; i < 4; ++i) w.cstr(i == 0 ? q->objective.text : "");
    send(SMSG_QUEST_QUERY_RESPONSE, w.b);
}

namespace {
// 5 available (yellow !), 3 in progress (grey ?), 4 ready to turn in (yellow ?).
uint32_t questMarkFor(const World& w, const QuestDef& q) {
    for (const QuestLogEntry& e : w.questLog())
        if (e.id == q.id) return e.complete ? 4u : 3u;
    return 5u;
}
}  // namespace

void OfflineSession::handleNpc(uint16_t op, const Bytes& data, uint32_t nowMs) {
    Reader r(data);
    if (op == CMSG_QUESTGIVER_STATUS_QUERY) {
        Entity* npc = npcFor(r.u64());
        if (!npc || !data_) return;
        uint32_t st = 0;
        for (const QuestDef& q : data_->quests) {
            if (q.giverCreature != npc->entry) continue;
            const uint32_t m = questMarkFor(world_, q);
            if (m == 4) { st = 4; break; }
            if (m == 3) st = 3;
            else if (!st) st = 5;
        }
        Writer w;
        w.u64(npc->guid);
        w.u32(st);
        send(SMSG_QUESTGIVER_STATUS, w.b);
        return;
    }
    if (op == CMSG_QUESTGIVER_HELLO) {
        Entity* npc = npcFor(r.u64());
        if (!npc || !data_) return;
        std::vector<const QuestDef*> list;
        for (const QuestDef& q : data_->quests)
            if (q.giverCreature == npc->entry && list.size() < 32) list.push_back(&q);
        Writer w;
        w.u64(npc->guid);
        const CharacterProfile& p = world_.playerProfile();
        w.cstr("Greetings, " + (p.name.empty() ? std::string("hero") : p.name) + ".");
        w.u32(0);
        w.u32(0);
        w.u8((uint8_t)list.size());
        for (const QuestDef* q : list) {
            const uint32_t m = questMarkFor(world_, *q);
            w.u32(q->id);
            w.u32(m == 4 ? 4 : m == 3 ? 3 : 5);
            w.u32(q->level);
            w.cstr(q->title);
        }
        send(SMSG_QUESTGIVER_QUEST_LIST, w.b);
        return;
    }
    if (op == CMSG_QUESTGIVER_QUERY_QUEST) {
        const uint64_t npcGuid = r.u64();
        const uint32_t qid = r.u32();
        if (r.bad) return;
        const QuestDef* q = questDef(qid);
        if (!q) return;
        Writer w;
        w.u64(npcGuid);
        w.u32(qid);
        w.cstr(q->title);
        w.cstr(q->details);
        w.cstr(q->objective.text + " x" + std::to_string(q->objective.count));
        w.u32(0);   // auto finish
        w.u32(0);   // choice rewards
        uint32_t nr = 0;
        for (uint32_t e : q->rewardItems) nr += e ? 1 : 0;
        w.u32(nr);
        for (int i = 0; i < 3; ++i) {
            if (!q->rewardItems[(size_t)i]) continue;
            const ItemTemplate* it = data_->item(q->rewardItems[(size_t)i]);
            w.u32(q->rewardItems[(size_t)i]);
            w.u32(q->rewardCounts[(size_t)i] ? q->rewardCounts[(size_t)i] : 1);
            w.u32(it ? it->displayId : 0);
        }
        w.u32(q->rewardMoney);
        w.u32(0);   // reward spell
        send(SMSG_QUESTGIVER_QUEST_DETAILS, w.b);
        return;
    }
    if (op == CMSG_QUESTGIVER_ACCEPT_QUEST) {
        r.u64();
        const uint32_t qid = r.u32();
        if (r.bad) return;
        if (world_.acceptQuest(qid, nowMs)) {
            sendQuestLog();
            if (const QuestDef* q = questDef(qid)) sendChat(0x0A, 0, "Quest accepted: " + q->title + ".");
        } else {
            Writer w;
            w.u32(13);   // already on that quest / log full
            send(SMSG_QUESTGIVER_QUEST_INVALID, w.b);
        }
        return;
    }
    if (op == CMSG_QUESTGIVER_COMPLETE_QUEST) {
        const uint64_t npcGuid = r.u64();
        const uint32_t qid = r.u32();
        if (r.bad) return;
        const QuestDef* q = questDef(qid);
        if (!q) return;
        bool inLog = false;
        for (const QuestLogEntry& e : world_.questLog()) inLog = inLog || e.id == qid;
        if (!inLog) {   // treat as a details request, like the original
            Writer w;
            w.u64(npcGuid);
            w.u32(qid);
            w.cstr(q->title);
            w.cstr(q->details);
            w.cstr(q->objective.text);
            w.u32(0);
            w.u32(0); w.u32(0);
            w.u32(q->rewardMoney);
            w.u32(0);
            send(SMSG_QUESTGIVER_QUEST_DETAILS, w.b);
            return;
        }
        const uint32_t ok = world_.questComplete(qid) ? 1u : 0u;
        Writer w;
        w.u64(npcGuid);
        w.u32(qid);
        w.cstr(q->title);
        w.cstr(q->completion);
        w.u32(0); w.u32(0);          // emote delay / emote
        w.u32(1);                    // close on cancel
        w.u32(0);                    // required money
        w.u32(0);                    // required items
        w.u32(ok); w.u32(ok); w.u32(ok); w.u32(ok);
        send(SMSG_QUESTGIVER_REQUEST_ITEMS, w.b);
        return;
    }
    if (op == CMSG_QUESTGIVER_REQUEST_REWARD) {
        const uint64_t npcGuid = r.u64();
        const uint32_t qid = r.u32();
        if (r.bad) return;
        const QuestDef* q = questDef(qid);
        if (!q || !world_.questComplete(qid)) return;
        Writer w;
        w.u64(npcGuid);
        w.u32(qid);
        w.cstr(q->title);
        w.cstr(q->completion);
        w.u32(0);                    // auto finish
        w.u32(0);                    // emotes
        w.u32(0);                    // choice rewards
        uint32_t nr = 0;
        for (uint32_t e : q->rewardItems) nr += e ? 1 : 0;
        w.u32(nr);
        for (int i = 0; i < 3; ++i) {
            if (!q->rewardItems[(size_t)i]) continue;
            const ItemTemplate* it = data_->item(q->rewardItems[(size_t)i]);
            w.u32(q->rewardItems[(size_t)i]);
            w.u32(q->rewardCounts[(size_t)i] ? q->rewardCounts[(size_t)i] : 1);
            w.u32(it ? it->displayId : 0);
        }
        w.u32(q->rewardMoney);
        w.u32(0);                    // flags
        w.u32(0);                    // reward spell
        send(SMSG_QUESTGIVER_OFFER_REWARD, w.b);
        return;
    }
    if (op == CMSG_QUESTGIVER_CHOOSE_REWARD) {
        r.u64();
        const uint32_t qid = r.u32();
        r.u32();                     // choice
        if (r.bad) return;
        const QuestDef* q = questDef(qid);
        if (!q || !world_.questComplete(qid)) return;
        const uint32_t xp = q->rewardXp, money = q->rewardMoney;
        std::vector<std::pair<uint32_t, uint16_t>> items;
        for (int i = 0; i < 3; ++i)
            if (q->rewardItems[(size_t)i])
                items.push_back({q->rewardItems[(size_t)i], (uint16_t)(q->rewardCounts[(size_t)i] ? q->rewardCounts[(size_t)i] : 1)});
        if (!world_.turnInQuest(qid, nowMs)) return;
        Writer w;
        w.u32(qid);
        w.u32(1);
        w.u32(xp);
        w.u32(money);
        w.u32((uint32_t)items.size());
        for (auto& it : items) { w.u32(it.first); w.u32(it.second); }
        send(SMSG_QUESTGIVER_QUEST_COMPLETE, w.b);
        sendQuestLog();
        sendInventory();
        sendSelfFields();
        sendChat(0x0A, 0, "Quest complete: " + q->title + ".");
        return;
    }
    if (op == CMSG_QUEST_QUERY) {
        const uint32_t qid = r.u32();
        if (!r.bad) sendQuestQuery(qid);
        return;
    }
    if (op == CMSG_QUESTLOG_REMOVE_QUEST) {
        const uint8_t slot = r.u8();
        if (r.bad) return;
        const std::vector<QuestLogEntry> log = world_.questLog();
        if (slot >= log.size()) return;
        const uint32_t qid = log[(size_t)slot].id;
        if (world_.abandonQuest(qid)) {
            sendQuestLog();
            if (const QuestDef* q = questDef(qid)) sendChat(0x0A, 0, "Quest abandoned: " + q->title + ".");
        }
        return;
    }
    if (op == CMSG_LIST_INVENTORY) {
        Entity* npc = npcFor(r.u64());
        if (!npc || !data_) return;
        std::vector<const ItemTemplate*> stock;
        for (const ItemTemplate& t : data_->items)
            if (t.quality >= 2 && t.inventoryType != 0 && (t.cls == 2 || t.cls == 4)) stock.push_back(&t);
        Writer w;
        w.u64(npc->guid);
        w.u8((uint8_t)std::min<size_t>(stock.size(), 255));
        for (size_t i = 0; i < stock.size() && i < 255; ++i) {
            const ItemTemplate& t = *stock[i];
            w.u32((uint32_t)i + 1);
            w.u32(t.entry);
            w.u32(t.displayId);
            w.u32(0xFFFFFFFFu);      // unlimited stock
            w.u32(t.buyPrice ? t.buyPrice : t.sellPrice * 4);
            w.u32(t.inventoryType ? 60u : 0u);
            w.u32(1);
        }
        send(SMSG_LIST_INVENTORY, w.b);
        return;
    }
    if (op == CMSG_BUY_ITEM) {
        const uint64_t npcGuid = r.u64();
        const uint32_t entry = r.u32();
        uint32_t count = r.u8();
        if (r.bad || !count) return;
        Entity* p = world_.player();
        const ItemTemplate* t = data_ ? data_->item(entry) : nullptr;
        if (!p || !t) return;
        const uint32_t price = t->buyPrice ? t->buyPrice : t->sellPrice * 4;
        if ((uint64_t)price * count > p->money) {
            Writer w;
            w.u64(npcGuid);
            w.u32(entry);
            w.u8(2);                 // not enough money
            send(SMSG_BUY_FAILED, w.b);
            return;
        }
        if (!world_.addItem(0, entry, (uint16_t)count, nowMs)) {
            Writer w;
            w.u64(npcGuid);
            w.u32(entry);
            w.u8(4);                 // inventory full
            send(SMSG_BUY_FAILED, w.b);
            return;
        }
        p->money -= price * count;
        sendSelfFields();
        sendInventory();
        uint32_t slot = 0;   // the visible row: slots count 1..N over the same stock enumeration
        {
            uint32_t idx = 0;
            for (const ItemTemplate& t2 : data_->items) {
                if (!(t2.quality >= 2 && t2.inventoryType != 0 && (t2.cls == 2 || t2.cls == 4))) continue;
                ++idx;
                if (t2.entry == entry) { slot = idx; break; }
            }
        }
        Writer w;
        w.u64(npcGuid);
        w.u32(slot);
        w.u32(0xFFFFFFFFu);
        w.u32(count);
        send(SMSG_BUY_ITEM, w.b);
        if (const ItemTemplate* it = t) sendChat(0x0A, 0, "Bought " + it->name + " x" + std::to_string(count) + ".");
        return;
    }
    if (op == CMSG_SELL_ITEM) {
        const uint64_t npcGuid = r.u64();
        const uint64_t itemGuid = r.u64();
        const uint8_t count = r.u8();
        if (r.bad) return;
        const uint64_t id = itemGuid & 0x00FFFFFFFFFFFFFFull;
        ItemInstance* it = world_.item(id);
        Entity* p = world_.player();
        const ItemTemplate* t = (it && data_) ? data_->item(it->entry) : nullptr;
        if (!it || !t || !p || it->owner != 0 || it->equipped) {
            Writer w;
            w.u64(npcGuid);
            w.u64(itemGuid);
            w.u8(1);                 // you don't own that item
            send(SMSG_SELL_ITEM, w.b);
            return;
        }
        uint32_t n = count ? count : (it->count ? it->count : 1);
        if (n > it->count) n = it->count;
        if (!n) n = 1;
        p->money += t->sellPrice * n;
        if (n >= it->count) world_.destroyItem(id);
        else it->count = (uint16_t)(it->count - n);
        world_.refreshProfileItems(0);
        sendInventory();
        sendSelfFields();
        sendChat(0x0A, 0, "Sold " + t->name + " x" + std::to_string(n) + ".");
        return;
    }
}

void OfflineSession::handleChat(const Bytes& data, uint32_t nowMs) {
    Reader r(data);
    const uint32_t type = r.u32();
    r.u32();   // language
    std::string to, text;
    if (type == 6 || type == 14) { to = r.cstr(); text = r.cstr(); }
    else text = r.cstr();
    if (r.bad) return;
    const auto t0Ref = std::chrono::steady_clock::now();
    auto slmSocial = [&](uint8_t chatType) -> bool {
        if (!slmLoaded_ || text.empty()) return false;
        const PartyParse p = world_.brain().parse(text, world_);
        const bool social = p.intent == PartyIntent::Greet || p.intent == PartyIntent::Chat ||
                            p.intent == PartyIntent::Joke || p.intent == PartyIntent::Thanks ||
                            p.intent == PartyIntent::Unknown;
        if (!social) return false;
        int who = p.who;
        if (who < 0 || who >= kMaxParty) who = 0;   // one default speaker keeps the prefix KV warm
        // If a previous answer is still generating, CompanionAI queues this line instead of
        // dropping it.
        ai_.requestChatReply(world_, who, text, nowMs);
        stats.lastChatMs = (float)std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - t0Ref).count();
        sendChat(chatType, playerGuid_, text);
        return true;
    };
    if (type == 1) {   // party
        // Management commands must run before the conversational model: /p invite, /p kick and
        // /p group are commands even when the SLM is loaded.
        if (world_.handleGroupChat(text, nowMs)) {
            sendChat(0x01, playerGuid_, text);
            return;
        }
        if (slmSocial(0x01)) return;
        world_.handlePartyChat(text, nowMs);
        // Archive the player turn and the companion reply before the next frame.
        ai_.pump(world_, nowMs);
        stats.lastChatMs = (float)std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0Ref).count();
        sendChat(0x01, playerGuid_, text);
    } else if (type == 0) {   // say (local echo: there are no other players)
        if (slmSocial(0x00)) return;
        sendChat(0x00, playerGuid_, text);
    }
}

void OfflineSession::handleDeath(uint16_t op, const Bytes& data, uint32_t nowMs) {
    (void)data;
    Entity* p = world_.player();
    if (!p) return;
    if (op == CMSG_REPOP_REQUEST) {
        if (!p->dead) { errorLine("You are not dead.", nowMs); return; }
        ghost_ = true;
        p->hp = 1;
        p->victim = 0;
        sendSelfFields();
        Writer w;
        w.u32(5000);
        send(SMSG_CORPSE_RECLAIM_DELAY, w.b);
        sendChat(0x0A, 0, "You are a ghost. Reclaim your corpse to return to life.");
        return;
    }
    if (op == CMSG_RECLAIM_CORPSE) {
        if (!ghost_) return;
        ghost_ = false;
        world_.revive(*p, 50, nowMs);
        sendSelfFields();
        sendChat(0x0A, 0, "You are alive again.");
    }
}

void OfflineSession::handleQuery(uint16_t op, const Bytes& data, uint32_t nowMs) {
    (void)nowMs;
    Reader r(data);
    switch (op) {
        case CMSG_NAME_QUERY: sendPlayerName(r.u64()); break;
        case CMSG_CREATURE_QUERY: { uint32_t entry = r.u32(); r.u64(); sendCreatureQuery(entry); break; }
        case CMSG_GAMEOBJECT_QUERY: {
            uint32_t entry = r.u32();
            Writer w;
            w.u32(entry | 0x80000000u);
            send(SMSG_GAMEOBJECT_QUERY_RESPONSE, w.b);
            break;
        }
        case CMSG_ITEM_QUERY_SINGLE: { uint32_t entry = r.u32(); sendItemQuery(entry); break; }
        case CMSG_REQUEST_PARTY_MEMBER_STATS: {
            const uint64_t g = r.u64();
            for (int i = 0; i < kMaxParty; ++i) {
                const Entity* b = world_.bot(i);
                if (!b || b->guid != g) continue;
                Writer w;
                w.packedGuid(b->guid);
                w.u32(0xFF);
                w.u8(b->alive() ? 1 : 4);
                w.u16((uint16_t)std::max<int32_t>(0, b->hp));
                w.u16((uint16_t)b->maxHp);
                w.u8(b->powerType);
                w.u16((uint16_t)std::max<int32_t>(0, b->power));
                w.u16((uint16_t)b->maxPower);
                w.u16(b->level);
                w.u16((uint16_t)(world_.zoneId() ? world_.zoneId() : (data_ ? data_->zoneId : 0)));
                send(SMSG_PARTY_MEMBER_STATS_FULL, w.b);
                break;
            }
            break;
        }
        case CMSG_SET_SELECTION: target_ = r.u64(); break;
        default: break;
    }
}

// ---------------------------------------------------------------- dynamic group
int OfflineSession::findCompanionByName(const std::string& name) const {
    for (int i = 0; i < kMaxParty; ++i)
        if (caseInsensitiveEqual(world_.botProfile(i).name, name)) return i;
    return -1;
}

void OfflineSession::handleGroup(uint16_t op, const Bytes& data, uint32_t nowMs) {
    Reader r(data);
    auto result = [&](uint32_t operation, const std::string& name, uint32_t code) {
        Writer w;
        w.u32(operation);
        w.cstr(name);
        w.u32(code);
        send(SMSG_PARTY_COMMAND_RESULT, w.b);
    };
    if (op == CMSG_GROUP_INVITE) {
        const std::string name = r.cstr();
        if (r.bad || name.empty()) return;
        const int i = findCompanionByName(name);
        if (i < 0) { result(0, name, 1); return; }                 // cannot find
        if (world_.companionInParty(i)) { result(0, name, 4); return; }   // already in a group
        world_.inviteCompanion(i, nowMs);
        lastPartyMask_ = world_.partyMask();
        sendPartyList();
        sendPartyStats();
        result(0, name, 0);
        return;
    }
    if (op == CMSG_GROUP_UNINVITE) {
        const std::string name = r.cstr();
        if (r.bad || name.empty()) return;
        const int i = findCompanionByName(name);
        if (i < 0) { result(1, name, 1); return; }
        if (!world_.companionInParty(i)) { result(1, name, 2); return; }  // not in your party
        world_.dismissCompanion(i, nowMs);
        lastPartyMask_ = world_.partyMask();
        sendPartyList();
        sendPartyStats();
        result(1, name, 0);
        return;
    }
    if (op == CMSG_GROUP_DISBAND) {
        for (int i = 0; i < kMaxParty; ++i) world_.dismissCompanion(i, nowMs);
        lastPartyMask_ = world_.partyMask();
        sendPartyList();
        sendPartyStats();
        return;
    }
    if (op == CMSG_GROUP_SET_LEADER) {
        const uint64_t guid = r.u64();
        std::string name;
        for (int i = 0; i < kMaxParty; ++i)
            if (world_.botProfile(i).guid == guid) name = world_.botProfile(i).name;
        result(2, name, 6);   // the player always remains the offline group leader
        return;
    }
    // GROUP_ACCEPT / GROUP_DECLINE need no answer: companions are invited instantly.
}

// ---------------------------------------------------------------- trade with companions
void OfflineSession::sendTradeStatus(uint32_t status) {
    Writer w;
    w.u32(status);
    send(SMSG_TRADE_STATUS, w.b);
}

void OfflineSession::sendTradeOffer(bool theirs, uint32_t nowMs) {
    (void)nowMs;
    Writer w;
    w.u8(theirs ? 1 : 0);
    w.u32(0);
    w.u32(0);
    w.u32(theirs ? 0 : tradeGold_);
    w.u32(0);   // spell on the lowest slot
    for (int slot = 0; slot < 7; ++slot) {
        w.u8((uint8_t)slot);
        uint32_t entry = 0, display = 0, count = 0;
        if (!theirs) {
            const ItemInstance* it = world_.item(tradeItems_[slot]);
            const ItemTemplate* t = (it && data_) ? data_->item(it->entry) : nullptr;
            if (it && t) {
                entry = it->entry;
                display = t->displayId;
                count = it->count ? it->count : 1;
            }
        }
        w.u32(entry);
        w.u32(display);
        w.u32(count);
        w.u32(0);   // wrapped
        w.u64(0);   // gift creator
        w.u32(0);   // enchantment
        w.u64(0);   // creator
        for (int k = 0; k < 6; ++k) w.u32(0);
    }
    send(SMSG_TRADE_STATUS_EXTENDED, w.b);
}

void OfflineSession::closeTrade(bool notify) {
    if (!tradeOpen_) return;
    tradeOpen_ = false;
    tradeBot_ = -1;
    tradeGold_ = 0;
    tradeWeAccepted_ = tradeTheyAccepted_ = false;
    for (uint64_t& id : tradeItems_) id = 0;
    if (notify) sendTradeStatus(3);   // TRADE_STATUS_CANCELED
}

void OfflineSession::finishTrade(uint32_t nowMs) {
    if (!tradeOpen_ || tradeBot_ < 0 || tradeBot_ >= kMaxParty) { closeTrade(false); return; }
    Entity* p = world_.player();
    if (!p) { closeTrade(false); return; }
    const int owner = 1 + tradeBot_;
    // The bags must have room for every offered item; otherwise nothing moves.
    int moving = 0;
    for (int slot = 0; slot < 7; ++slot) {
        const ItemInstance* it = world_.item(tradeItems_[slot]);
        if (!it || it->owner != 0 || it->equipped) { if (tradeItems_[slot]) { closeTrade(true); return; } }
        if (tradeItems_[slot]) ++moving;
    }
    int freeSlots = 0;
    const CharacterProfile& bp = world_.botProfile(tradeBot_);
    for (int i = 0; i < kBagSlots; ++i) if (!bp.bagIds[(size_t)i]) ++freeSlots;
    if (moving > freeSlots) {
        closeTrade(false);
        sendChat(0x0A, 0, bp.name + " has no room for that trade.");
        sendInventory();
        return;
    }
    uint32_t gold = tradeGold_;
    if (gold > p->money) gold = p->money;
    for (int slot = 0; slot < 7; ++slot) {
        if (!tradeItems_[slot]) continue;
        if (!world_.transferItem(tradeItems_[slot], owner, nowMs)) {
            closeTrade(false);
            sendChat(0x0A, 0, "The trade could not be completed.");
            sendInventory();
            return;
        }
    }
    if (gold) {
        p->money -= gold;
        if (Entity* b = world_.bot(tradeBot_)) b->money += gold;
        world_.syncProfileFromEntity(1 + tradeBot_);
    }
    closeTrade(false);
    sendTradeStatus(8);   // TRADE_STATUS_COMPLETE
    sendSelfFields();
    sendInventory();
}

void OfflineSession::handleTrade(uint16_t op, const Bytes& data, uint32_t nowMs) {
    Reader r(data);
    if (op == CMSG_INITIATE_TRADE) {
        const uint64_t guid = r.u64();
        if (r.bad) return;
        int found = -1;
        for (int i = 0; i < kMaxParty; ++i)
            if (world_.bot(i) && world_.bot(i)->guid == guid) found = i;
        if (found < 0) { sendTradeStatus(6); return; }   // no trade target
        tradeOpen_ = true;
        tradeBot_ = found;
        tradeGold_ = 0;
        tradeWeAccepted_ = false;
        tradeTheyAccepted_ = true;   // companions always accept
        for (uint64_t& id : tradeItems_) id = 0;
        sendTradeStatus(2);          // the window opens without a second confirmation
        sendTradeOffer(false, nowMs);
        sendTradeOffer(true, nowMs);
        sendTradeStatus(4);          // the companion has accepted
        return;
    }
    if (op == CMSG_SET_TRADE_ITEM) {
        const uint8_t slot = r.u8(), bag = r.u8(), invSlot = r.u8();
        if (r.bad || !tradeOpen_ || slot >= 7) return;
        const uint64_t id = playerItemId(bag, invSlot);
        const ItemInstance* it = world_.item(id);
        if (!it || it->owner != 0 || it->equipped) return;
        for (int k = 0; k < 7; ++k) if (k != slot && tradeItems_[k] == id) return;
        tradeItems_[slot] = id;
        if (tradeWeAccepted_) {
            tradeWeAccepted_ = false;
            sendTradeStatus(7);
            sendTradeStatus(4);   // the companion re-accepts at once
        }
        sendTradeOffer(false, nowMs);
        return;
    }
    if (op == CMSG_CLEAR_TRADE_ITEM) {
        const uint8_t slot = r.u8();
        if (r.bad || !tradeOpen_ || slot >= 7) return;
        tradeItems_[slot] = 0;
        if (tradeWeAccepted_) {
            tradeWeAccepted_ = false;
            sendTradeStatus(7);
            sendTradeStatus(4);
        }
        sendTradeOffer(false, nowMs);
        return;
    }
    if (op == CMSG_SET_TRADE_GOLD) {
        const uint32_t copper = r.u32();
        if (r.bad || !tradeOpen_) return;
        Entity* p = world_.player();
        tradeGold_ = p ? std::min(copper, p->money) : 0;
        if (tradeWeAccepted_) {
            tradeWeAccepted_ = false;
            sendTradeStatus(7);
            sendTradeStatus(4);
        }
        sendTradeOffer(false, nowMs);
        return;
    }
    if (op == CMSG_ACCEPT_TRADE) {
        r.u32();
        if (!tradeOpen_ || tradeBot_ < 0) return;
        tradeWeAccepted_ = true;
        tradeTheyAccepted_ = true;
        finishTrade(nowMs);
        return;
    }
    if (op == CMSG_UNACCEPT_TRADE) {
        if (!tradeOpen_) return;
        tradeWeAccepted_ = tradeTheyAccepted_ = false;
        sendTradeStatus(7);
        return;
    }
    if (op == CMSG_CANCEL_TRADE) {
        closeTrade(false);   // our client has already closed its side
        return;
    }
    // BEGIN_TRADE / BUSY_TRADE need no server-side state offline.
}

// ---------------------------------------------------------------- events -> packets
void OfflineSession::dispatchEvents(uint32_t nowMs) {
    const SimEvent* ev = world_.events();
    const int n = world_.eventCount();
    bool inventoryDirty = false;
    for (int i = 0; i < n; ++i) {
        const SimEvent& e = ev[i];
        Entity* a = world_.entity(e.a);
        Entity* b = world_.entity(e.b);
        switch (e.type) {
            case SimEvent::Damage: {
                if (!a || !b) break;
                if (e.spell == 0) {
                    Writer w;
                    if (e.value <= 0) {
                        w.u32(0x10);   // miss
                        w.packedGuid(a->guid);
                        w.packedGuid(b->guid);
                        w.u32(0);
                        w.u8(0);
                        w.u32(0);
                        w.u32(0); w.u32(0);
                        send(SMSG_ATTACKERSTATEUPDATE, w.b);
                        break;
                    }
                    w.u32((e.flags & 2) ? 0x80u : 0u);
                    w.packedGuid(a->guid);
                    w.packedGuid(b->guid);
                    w.u32((uint32_t)e.value);
                    w.u8(1);
                    w.u32(0);                       // school: physical
                    w.f32((float)e.value);
                    w.u32((uint32_t)e.value);
                    w.u32(0); w.u32(0);
                    w.u32(1);                       // victim state: hit
                    w.u32(0);                       // attacker state
                    w.u32(0);                       // melee spell id
                    send(SMSG_ATTACKERSTATEUPDATE, w.b);
                } else {
                    Writer w;
                    w.packedGuid(b->guid);
                    w.packedGuid(a->guid);
                    w.u32(e.spell);
                    w.u32((uint32_t)e.value);
                    w.u8(e.school);
                    w.u32(0); w.u32(0);
                    w.u8(0); w.u8(0);
                    w.u32(0);
                    w.u32((e.flags & 2) ? 2u : 0u);
                    send(SMSG_SPELLNONMELEEDAMAGELOG, w.b);
                }
                FieldSet f;
                f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, b->hp));
                UpdateBuilder u;
                addValues(u, b->guid, f);
                sendUpdateObject(u.finish());
                break;
            }
            case SimEvent::Heal: {
                if (!a || !b) break;
                Writer w;
                w.packedGuid(b->guid);
                w.packedGuid(a->guid);
                w.u32(e.spell);
                w.u32((uint32_t)std::max<int32_t>(0, e.value));
                send(SMSG_SPELLHEALLOG, w.b);
                FieldSet f;
                f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, b->hp));
                UpdateBuilder u;
                addValues(u, b->guid, f);
                sendUpdateObject(u.finish());
                break;
            }
            case SimEvent::Death: {
                if (!a) break;
                FieldSet f;
                f.set(UF::UNIT_HEALTH, 0);
                if (a->objType == 3) f.set(UF::UNIT_DYNAMIC_FLAGS, 1);
                UpdateBuilder u;
                addValues(u, a->guid, f);
                sendUpdateObject(u.finish());
                if (a->self) {
                    ++stats.deaths;
                    sendChat(0x0A, 0, "You have died. Release your spirit, then reclaim your corpse.");
                }
                if (a->objType == 3) ++stats.kills;
                // The attacker's auto-attack stops when the victim dies.
                if (b && b->self) {
                    Writer w;
                    w.packedGuid(b->guid);
                    w.packedGuid(a->guid);
                    w.u32(0);
                    send(SMSG_ATTACKSTOP, w.b);
                }
                break;
            }
            case SimEvent::Respawn: {
                if (!a) break;
                FieldSet f;
                f.set(UF::UNIT_HEALTH, (uint32_t)std::max<int32_t>(0, a->hp));
                f.set(UF::UNIT_DYNAMIC_FLAGS, 0);
                UpdateBuilder u;
                addValues(u, a->guid, f);
                sendUpdateObject(u.finish());
                break;
            }
            case SimEvent::XpGain: {
                if (!a) break;
                Writer w;
                w.u64(0);            // victim (unknown for quest XP)
                w.u32((uint32_t)std::max<int32_t>(0, e.value));
                w.u8(0);             // kill
                w.u32(0);
                w.f32(1.0f);
                send(SMSG_LOG_XPGAIN, w.b);
                sendSelfFields();
                break;
            }
            case SimEvent::LevelUp: {
                if (a) sendChat(0x0A, 0, "You have reached level " + std::to_string((int)e.value) + "!");
                sendSelfFields();
                break;
            }
            case SimEvent::AttackStarted: {
                if (!a || !b) break;
                a->netVictim = b->guid;
                if (!a->self) {
                    FieldSet f;
                    f.set(UF::UNIT_FLAGS, 0x80000u);   // UNIT_FLAG_IN_COMBAT: combat stance / weapon out
                    UpdateBuilder u;
                    addValues(u, a->guid, f);
                    sendUpdateObject(u.finish());
                }
                Writer w;
                w.u64(a->guid);
                w.u64(b->guid);
                send(SMSG_ATTACKSTART, w.b);
                break;
            }
            case SimEvent::AttackStopped: {
                if (!a) break;
                a->netVictim = 0;
                if (!a->self) {
                    FieldSet f;
                    f.set(UF::UNIT_FLAGS, 0u);
                    UpdateBuilder u;
                    addValues(u, a->guid, f);
                    sendUpdateObject(u.finish());
                }
                Writer w;
                w.packedGuid(a->guid);
                w.packedGuid(e.b);
                w.u32(0);
                send(SMSG_ATTACKSTOP, w.b);
                break;
            }
            case SimEvent::CastStarted: {
                if (!a) break;
                sendSpellStart(*a, e.spell, e.b, (uint32_t)std::max<int32_t>(0, e.value), e.school);
                break;
            }
            case SimEvent::CastFinished: {
                if (!a) break;
                sendSpellGo(*a, e.spell, e.b, e.school);
                break;
            }
            case SimEvent::CastFailed: {
                if (!a) break;
                if (a->self) {
                    sendCastFailed(*a, e.spell, (uint8_t)e.value);
                } else if ((uint8_t)e.value == 35) {
                    // Another unit's interrupted cast: SMSG_SPELL_FAILED_OTHER is the packet for
                    // "someone else failed", not SMSG_CAST_FAILED (which has no caster and makes the
                    // local client show and speak the failure as the player's own).
                    Writer w;
                    w.u64(a->guid);
                    w.u32(e.spell);
                    send(0x2A6, w.b);
                }
                break;
            }
            case SimEvent::AuraApplied: {
                if (!a) break;
                const int slot = e.flags;   // the slot assigned by World::addAura
                if (slot < 0 || slot >= kAuraSlots) break;
                FieldSet f;
                f.set((uint16_t)(UF::UNIT_FIELD_AURA + slot), e.spell);
                UpdateBuilder u;
                addValues(u, a->guid, f);
                sendUpdateObject(u.finish());
                if (a->self) {
                    Writer w;
                    w.u8((uint8_t)slot);
                    w.u32((uint32_t)std::max<int32_t>(0, e.value));
                    send(SMSG_UPDATE_AURA_DURATION, w.b);
                }
                break;
            }
            case SimEvent::AuraRemoved: {
                if (!a) break;
                const int slot = e.value;   // the slot the aura had before it was removed
                if (slot < 0 || slot >= kAuraSlots) break;
                FieldSet f;
                f.set((uint16_t)(UF::UNIT_FIELD_AURA + slot), 0);
                UpdateBuilder u;
                addValues(u, a->guid, f);
                sendUpdateObject(u.finish());
                break;
            }
            case SimEvent::LootReady:
                if (a) {
                    FieldSet f;
                    f.set(UF::UNIT_DYNAMIC_FLAGS, 1);
                    UpdateBuilder u;
                    addValues(u, a->guid, f);
                    sendUpdateObject(u.finish());
                }
                break;
            case SimEvent::ItemGained:
                inventoryDirty = true;
                if (data_) {
                    const ItemTemplate* it = data_->item((uint32_t)e.b);
                    if (it) {
                        if (e.flags == 0) {
                            sendChat(0x0A, 0, "You receive loot: " + it->name + " x" + std::to_string((int)e.value) + ".");
                        } else {
                            const int bi = (int)e.flags - 1;
                            if (bi >= 0 && bi < kMaxParty)
                                sendChat(0x0A, 0, world_.botProfile(bi).name + " receives " + it->name + " x" +
                                                        std::to_string((int)e.value) + ".");
                        }
                    }
                }
                break;
            case SimEvent::Looted:
                sendSelfFields();
                break;
            case SimEvent::Equipped:
                if (e.flags == 0) {
                    sendInventory();
                    sendSelfFields();
                } else {
                    sendVisibleItems((int)e.flags);
                    sendPartyStats();
                }
                break;
            case SimEvent::ItemMoved:
                if (e.flags > 0) sendVisibleItems((int)e.flags);
                break;
            case SimEvent::CompanionLevel:
                sendPartyStats();
                break;
            case SimEvent::Chat:
                if (e.text[0]) sendChat(0x01, e.a, std::string((const char*)e.text));
                break;
            case SimEvent::Emote: {
                // u32 Emotes.dbc id, u64 guid. The client maps the id to an animation and ignores
                // unknown ids, but World::sendEmote already enforces the verified whitelist.
                if (!e.a || !e.spell) break;
                Writer w;
                w.u32(e.spell);
                w.u64(e.a);
                send(SMSG_EMOTE, w.b);
                break;
            }
            case SimEvent::ZoneChanged:
                save_.player.zoneId = (uint32_t)e.value;
                break;
            case SimEvent::PowerChanged:
                if (a && a->self) sendSelfFields();
                break;
            case SimEvent::QuestProgress:
                if (a && a->self) {
                    sendQuestLog();
                    if (e.value > 0 && data_) {
                        const QuestDef* q = questDef((uint32_t)e.b);
                        const uint32_t target = q ? q->objective.target : 0;
                        const uint32_t need = q ? q->objective.count : 0;
                        Writer w;
                        w.u32((uint32_t)e.b);
                        w.u32(target);
                        w.u32((uint32_t)e.value);
                        w.u32(need);
                        w.u64(a->guid);
                        send(SMSG_QUESTUPDATE_ADD_KILL, w.b);
                    }
                }
                break;
            case SimEvent::QuestComplete:
                if (a && a->self) {
                    sendQuestLog();
                    // A turn-in also emits this after the entry left the log; only a real
                    // "objectives done" event (still in the log) asks the client to show it.
                    bool inLog = false;
                    for (const QuestLogEntry& q : world_.questLog()) inLog = inLog || q.id == (uint32_t)e.b;
                    if (inLog) {
                        Writer w;
                        w.u32((uint32_t)e.b);
                        send(SMSG_QUESTUPDATE_COMPLETE, w.b);
                        if (const QuestDef* q = questDef((uint32_t)e.b))
                            sendChat(0x0A, 0, "Quest objectives complete: " + q->title + ".");
                    }
                }
                break;
            case SimEvent::Message:
                if (e.text[0]) sendChat(0x0A, 0, std::string((const char*)e.text));
                break;
            default:
                break;
        }
    }
    world_.clearEvents();
    if (inventoryDirty) sendInventory();
    (void)nowMs;
}

void OfflineSession::sendCombatStates() {
    // Creatures and companions acquire and drop victims inside the AI (aggro, evade, death), not only
    // through startAttack/stopAttack. Poll the authoritative state here so the client always sees
    // UNIT_FLAG_IN_COMBAT, ATTACKSTART and ATTACKSTOP and can play combat instead of walk/idle.
    for (int i = 0; i < kMaxEntities; ++i) {
        Entity* e = world_.byIndex(i);
        if (!e || !e->used || e->self) continue;
        const uint64_t want = (!e->dead && e->victim) ? e->victim : 0;
        if (want == e->netVictim) continue;
        const uint64_t old = e->netVictim;
        e->netVictim = want;
        FieldSet f;
        f.set(UF::UNIT_FLAGS, want ? 0x80000u : 0u);   // UNIT_FLAG_IN_COMBAT
        UpdateBuilder u;
        addValues(u, e->guid, f);
        sendUpdateObject(u.finish());
        if (want) {
            Writer w;
            w.u64(e->guid);
            w.u64(want);
            send(SMSG_ATTACKSTART, w.b);
        } else {
            Writer w;
            w.packedGuid(e->guid);
            w.packedGuid(old);
            w.u32(0);
            send(SMSG_ATTACKSTOP, w.b);
        }
    }
}

void OfflineSession::sendMovementToClient(uint32_t nowMs) {
    const uint32_t since = nowMs - lastMoveSend_;
    if (since < 400) return;
    lastMoveSend_ = nowMs;
    // The spline must last exactly until the next one replaces it. A 450 ms path re-sent every
    // 400 ms made the client cover 12 % more ground than the server and look too fast.
    const float durationMs = (float)std::min<uint32_t>(std::max<uint32_t>(since, 380), 600);
    for (int i = 0; i < kMaxEntities; ++i) {
        Entity* e = world_.byIndex(i);
        if (!e || !e->used || e->self) continue;
        if (!e->dead && e->moving) {
            // Companions and creatures use the same server spline: the client interpolates it and blends
            // from where the model was drawn. Player dead-reckoning from a 500 ms heartbeat made the
            // companions snap around corners, so it is not used any more.
            const float ahead = std::max(0.5f, e->speed * durationMs / 1000.0f);
            const float ex = e->x + std::cos(e->o) * ahead;
            const float ey = e->y + std::sin(e->o) * ahead;
            float ez = e->z;
            world_.groundAt(ex, ey, e->z, &ez);   // follow the slope the bot is walking onto
            Writer w;
            w.packedGuid(e->guid);
            w.f32(e->x); w.f32(e->y); w.f32(e->z);
            w.u32(nowMs);
            w.u8(0);                 // normal move
            w.u32(0x100);            // run
            w.u32((uint32_t)durationMs);
            w.u32(1);
            w.f32(ex);
            w.f32(ey);
            w.f32(ez);
            send(0x0DD, w.b);
            e->netMoveState = 1;
            e->netO = e->o;
        } else if (e->netMoveState == 1) {
            // One packet when it stops: no more spline resets while a unit stands still.
            Writer w;
            w.packedGuid(e->guid);
            w.f32(e->x); w.f32(e->y); w.f32(e->z);
            w.u32(nowMs);
            w.u8(1);                 // stop: the client's parser stops here
            send(0x0DD, w.b);
            e->netMoveState = 2;
        } else if (e->objType == 4) {
            // A standing companion still turns to its target (the tank keeps facing the fight).
            float diff = e->o - e->netO;
            while (diff > 3.14159265f) diff -= 6.2831853f;
            while (diff < -3.14159265f) diff += 6.2831853f;
            if (std::fabs(diff) > 0.40f) {
                Writer w;
                w.packedGuid(e->guid);
                w.u32(0);            // movement flags: standing
                w.u32(nowMs);
                w.f32(e->x); w.f32(e->y); w.f32(e->z); w.f32(e->o);
                w.u32(0);
                send(MoveOp::SetFacing, w.b);
                e->netO = e->o;
            }
        }
    }
}

// ---------------------------------------------------------------- update
void OfflineSession::update(uint32_t nowMs) {
    if (!inWorld_) return;
    ++stats.updates;
    std::vector<std::pair<uint16_t, Bytes>> in;
    in.swap(incoming_);
    for (auto& p : in) {
        const uint16_t op = p.first;
        switch (op) {
            case MoveOp::StartForward: case MoveOp::StartBackward: case MoveOp::Stop:
            case MoveOp::StartStrafeLeft: case MoveOp::StartStrafeRight: case MoveOp::StopStrafe:
            case MoveOp::Jump: case MoveOp::FallLand: case MoveOp::SetFacing:
            case MoveOp::Heartbeat: case MoveOp::SetRunMode: case MoveOp::SetWalkMode:
            case MoveOp::StartSwim: case MoveOp::StopSwim: case MoveOp::SetPitch:
                handleMovement(p.second, nowMs);
                break;
            case CMSG_SET_ACTIVE_MOVER: break;
            case CMSG_ATTACKSWING: handleAttack(p.second, nowMs); break;
            case CMSG_ATTACKSTOP:
                if (Entity* pl = world_.player()) world_.stopAttack(*pl, nowMs);
                break;
            case CMSG_CAST_SPELL: handleCast(p.second, nowMs); break;
            case CMSG_CANCEL_CAST:
                if (Entity* pl = world_.player()) world_.stopCast(*pl, 35, nowMs);
                break;
            case CMSG_LOOT: case CMSG_LOOT_MONEY: case CMSG_AUTOSTORE_LOOT_ITEM: case CMSG_LOOT_RELEASE:
                handleLoot(op, p.second, nowMs);
                break;
            case CMSG_AUTOEQUIP_ITEM: case CMSG_AUTOSTORE_BAG_ITEM: case CMSG_DESTROYITEM:
                handleItemAction(op, p.second, nowMs);
                break;
            case CMSG_MESSAGECHAT: handleChat(p.second, nowMs); break;
            case CMSG_GROUP_INVITE: case CMSG_GROUP_ACCEPT: case CMSG_GROUP_DECLINE:
            case CMSG_GROUP_UNINVITE: case CMSG_GROUP_SET_LEADER: case CMSG_GROUP_DISBAND:
                handleGroup(op, p.second, nowMs);
                break;
            case CMSG_INITIATE_TRADE: case CMSG_BEGIN_TRADE: case CMSG_BUSY_TRADE:
            case CMSG_ACCEPT_TRADE: case CMSG_UNACCEPT_TRADE: case CMSG_CANCEL_TRADE:
            case CMSG_SET_TRADE_ITEM: case CMSG_CLEAR_TRADE_ITEM: case CMSG_SET_TRADE_GOLD:
                handleTrade(op, p.second, nowMs);
                break;
            case CMSG_QUEST_QUERY: case CMSG_QUESTGIVER_STATUS_QUERY: case CMSG_QUESTGIVER_HELLO:
            case CMSG_QUESTGIVER_QUERY_QUEST: case CMSG_QUESTGIVER_ACCEPT_QUEST: case CMSG_QUESTGIVER_COMPLETE_QUEST:
            case CMSG_QUESTGIVER_REQUEST_REWARD: case CMSG_QUESTGIVER_CHOOSE_REWARD: case CMSG_QUESTLOG_REMOVE_QUEST:
            case CMSG_LIST_INVENTORY: case CMSG_BUY_ITEM: case CMSG_SELL_ITEM:
                handleNpc(op, p.second, nowMs);
                break;
            case CMSG_AREATRIGGER:
                handleAreaTrigger(p.second, nowMs);
                break;
            case CMSG_REPOP_REQUEST: case CMSG_RECLAIM_CORPSE: handleDeath(op, p.second, nowMs); break;
            case CMSG_NAME_QUERY: case CMSG_CREATURE_QUERY: case CMSG_GAMEOBJECT_QUERY:
            case CMSG_ITEM_QUERY_SINGLE: case CMSG_REQUEST_PARTY_MEMBER_STATS: case CMSG_SET_SELECTION:
                handleQuery(op, p.second, nowMs);
                break;
            case MSG_CORPSE_QUERY: {
                Entity* pl = world_.player();
                Writer w;
                w.u8(1);
                w.u32(mapId_);
                w.f32(pl ? pl->homeX : 0); w.f32(pl ? pl->homeY : 0); w.f32(pl ? pl->homeZ : 0);
                w.u32(mapId_);
                send(MSG_CORPSE_QUERY, w.b);
                break;
            }
            case CMSG_LOGOUT_REQUEST:
                send(0x04D);   // SMSG_LOGOUT_COMPLETE
                break;
            default:
                break;
        }
    }

    world_.setData(data_);
    world_.step(nowMs);    ++stats.steps;
    dispatchEvents(nowMs);
    ai_.update(world_, nowMs);
    sendCombatStates();
    sendMovementToClient(nowMs);
    if (nowMs - lastPartyStats_ >= 1000) {
        lastPartyStats_ = nowMs;
        const uint8_t mask = world_.partyMask();
        if (mask != lastPartyMask_) {   // a /p invite, /p kick or the social screen changed the group
            lastPartyMask_ = mask;
            sendPartyList();
        }
        uint32_t h = 2166136261u;
        for (int i = 0; i < kMaxParty; ++i) {
            if (!world_.companionInParty(i)) continue;
            const Entity* b = world_.bot(i);
            if (!b) continue;
            h = (h ^ (uint32_t)b->hp) * 16777619u;
            h = (h ^ (uint32_t)b->power) * 16777619u;
            h = (h ^ (uint32_t)b->alive()) * 16777619u;
        }
        // Send on any change, and at least every 3 s so the party frame cannot go stale.
        if (h != partyHash_ || nowMs - lastPartyFull_ >= 3000) {
            partyHash_ = h;
            lastPartyFull_ = nowMs;
            sendPartyStats();
        }
    }
    if (nowMs - lastSave_ >= 60000) {
        lastSave_ = nowMs;
        std::string serr;
        if (!save(&serr)) {
            if (!saveWarned_) {
                saveWarned_ = true;
                sendChat(0x0A, 0, "Offline save failed (" + serr + "). The SD card may be full or removed.");
            }
        } else {
            saveWarned_ = false;
        }
    }
    flush();
}

}  // namespace offline
}  // namespace w3n
