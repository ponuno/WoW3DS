// offline_save.cpp — journaled, checksummed, versioned offline save.
//
// Version 2 (P6): item instances with stable ids and one owner, companion level/talent metadata,
// loot policy. Version 1 saves are migrated deterministically: every equipped/bagged entry becomes
// exactly one item instance, so no item can be duplicated by the migration.
#include "offline_save.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kMagic = 0x53443357u;   // 'W','3','D','S'
constexpr size_t kMaxSaveBytes = 4u << 20;

uint32_t fnv(const uint8_t* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}

// ---------------------------------------------------------------- version 2 profile
void putProfile(Writer& w, const CharacterProfile& p) {
    w.u8(p.used ? 1 : 0);
    w.u8(p.isBot ? 1 : 0);
    w.u8(p.role);
    w.u64(p.guid);
    w.cstr(p.name);
    w.u8(p.race); w.u8(p.cls); w.u8(p.gender);
    w.u8(p.skin); w.u8(p.face); w.u8(p.hairStyle); w.u8(p.hairColor); w.u8(p.facialHair);
    w.u16(p.level);
    w.u32(p.xp); w.u32(p.nextXp);
    w.u32((uint32_t)p.hp); w.u32((uint32_t)p.power);
    w.u32(p.maxHp); w.u32(p.maxPower);
    w.u32(p.baseMaxHp); w.u32(p.baseMaxPower);
    w.u8(p.powerType);
    w.u32(p.money);
    w.f32(p.x); w.f32(p.y); w.f32(p.z); w.f32(p.o);
    w.u32(p.mapId); w.u32(p.zoneId);
    for (uint64_t id : p.equipIds) w.u64(id);
    for (uint64_t id : p.bagIds) w.u64(id);
    for (uint32_t e : p.equipment) w.u32(e);   // display cache (char list / visible items)
    w.u8(p.spellCount);
    for (uint8_t i = 0; i < p.spellCount && i < p.spells.size(); ++i) w.u32(p.spells[i]);
    for (uint8_t b : p.skinLook) w.u8(b);
    w.u32(p.talentPoints);
    w.u8(p.specRank);
    w.u8(p.lootMode);
    w.u8(p.autoEquip ? 1 : 0);
    w.u8(p.allowRare ? 1 : 0);
}

bool getProfile(Reader& r, CharacterProfile& p) {
    p = CharacterProfile();
    p.used = r.u8() != 0;
    p.isBot = r.u8() != 0;
    p.role = r.u8();
    p.guid = r.u64();
    p.name = r.cstr();
    p.race = r.u8(); p.cls = r.u8(); p.gender = r.u8();
    p.skin = r.u8(); p.face = r.u8(); p.hairStyle = r.u8(); p.hairColor = r.u8(); p.facialHair = r.u8();
    p.level = r.u16();
    p.xp = r.u32(); p.nextXp = r.u32();
    p.hp = (int32_t)r.u32(); p.power = (int32_t)r.u32();
    p.maxHp = r.u32(); p.maxPower = r.u32();
    p.baseMaxHp = r.u32(); p.baseMaxPower = r.u32();
    p.powerType = r.u8();
    p.money = r.u32();
    p.x = r.f32(); p.y = r.f32(); p.z = r.f32(); p.o = r.f32();
    p.mapId = r.u32(); p.zoneId = r.u32();
    for (uint64_t& id : p.equipIds) id = r.u64();
    for (uint64_t& id : p.bagIds) id = r.u64();
    for (uint32_t& e : p.equipment) e = r.u32();
    p.spellCount = r.u8();
    if (p.spellCount > p.spells.size()) return false;
    for (uint8_t i = 0; i < p.spellCount; ++i) p.spells[i] = r.u32();
    for (uint8_t& b : p.skinLook) b = r.u8();
    p.talentPoints = r.u32();
    p.specRank = r.u8();
    p.lootMode = r.u8();
    p.autoEquip = r.u8() != 0;
    p.allowRare = r.u8() != 0;
    if (!p.baseMaxHp) p.baseMaxHp = p.maxHp;
    if (!p.baseMaxPower) p.baseMaxPower = p.maxPower;
    return !r.bad;
}

// ---------------------------------------------------------------- version 1 profile (read only)
struct OldBag { uint32_t entry = 0; uint16_t count = 1; uint8_t slot = 0; };

bool getProfileV1(Reader& r, CharacterProfile& p, OldBag* bag, uint8_t* bagCount) {
    p = CharacterProfile();
    p.used = r.u8() != 0;
    p.isBot = r.u8() != 0;
    p.role = r.u8();
    p.guid = r.u64();
    p.name = r.cstr();
    p.race = r.u8(); p.cls = r.u8(); p.gender = r.u8();
    p.skin = r.u8(); p.face = r.u8(); p.hairStyle = r.u8(); p.hairColor = r.u8(); p.facialHair = r.u8();
    p.level = r.u16();
    p.xp = r.u32(); p.nextXp = r.u32();
    p.hp = (int32_t)r.u32(); p.power = (int32_t)r.u32();
    p.maxHp = r.u32(); p.maxPower = r.u32();
    p.powerType = r.u8();
    p.money = r.u32();
    p.x = r.f32(); p.y = r.f32(); p.z = r.f32(); p.o = r.f32();
    p.mapId = r.u32(); p.zoneId = r.u32();
    for (uint32_t& e : p.equipment) e = r.u32();
    p.spellCount = r.u8();
    if (p.spellCount > p.spells.size()) return false;
    for (uint8_t i = 0; i < p.spellCount; ++i) p.spells[i] = r.u32();
    const uint8_t n = r.u8();
    if (n > 20) return false;
    *bagCount = n;
    for (uint8_t i = 0; i < n; ++i) {
        bag[i].entry = r.u32();
        bag[i].count = r.u16();
        bag[i].slot = r.u8();
    }
    for (uint8_t& b : p.skinLook) b = r.u8();
    p.baseMaxHp = p.maxHp;
    p.baseMaxPower = p.maxPower;
    return !r.bad;
}

void migrateProfile(OfflineSaveData& d, CharacterProfile& p, int owner, const OldBag* bag, uint8_t bagCount,
                    uint64_t* nextId) {
    for (int slot = 0; slot < 19; ++slot) {
        if (!p.equipment[(size_t)slot]) continue;
        ItemInstance it;
        it.used = true;
        it.id = (*nextId)++;
        it.entry = p.equipment[(size_t)slot];
        it.count = 1;
        it.owner = (uint8_t)owner;
        it.equipped = true;
        it.slot = (uint8_t)slot;
        it.maxDurability = 60;
        it.durability = 60;
        p.equipIds[(size_t)slot] = it.id;
        d.items.push_back(it);
    }
    for (uint8_t i = 0; i < bagCount; ++i) {
        if (!bag[i].entry || bag[i].slot >= kBagSlots) continue;
        ItemInstance it;
        it.used = true;
        it.id = (*nextId)++;
        it.entry = bag[i].entry;
        it.count = bag[i].count ? bag[i].count : 1;
        it.owner = (uint8_t)owner;
        it.equipped = false;
        it.slot = bag[i].slot;
        p.bagIds[(size_t)it.slot] = it.id;
        d.items.push_back(it);
    }
}

}  // namespace

bool saveOffline(const char* path, const OfflineSaveData& d, std::string& err) {
    Writer payload;
    payload.u32(kSaveVersion);
    payload.u32(d.seed);
    payload.u32(d.playTimeSec);
    payload.u8(d.rosterCount > 4 ? 4 : d.rosterCount);
    for (uint8_t i = 0; i < 4; ++i) putProfile(payload, d.roster[i]);
    payload.u8(d.active < 4 ? d.active : 0);
    for (const CharacterProfile& b : d.bots) putProfile(payload, b);
    payload.u16(d.loot.equipmentRatePct);
    payload.u8(d.loot.mode);
    payload.u8(d.loot.allowRare ? 1 : 0);
    payload.u64(d.nextItemId ? d.nextItemId : 1);
    const uint32_t itemCount = (uint32_t)d.items.size();
    payload.u32(itemCount);
    for (const ItemInstance& it : d.items) {
        payload.u64(it.id);
        payload.u32(it.entry);
        payload.u16(it.count);
        payload.u8(it.owner);
        payload.u8(it.equipped ? 1 : 0);
        payload.u8(it.slot);
        payload.u32(it.durability);
        payload.u32(it.maxDurability);
        payload.u8(it.bindState);
    }
    payload.u8(d.commands.tank); payload.u8(d.commands.healer);
    payload.u8(d.commands.dps1); payload.u8(d.commands.dps2);
    payload.u8(d.commands.formation);
    payload.u8(0);
    const uint32_t qn = (uint32_t)d.quests.size();
    payload.u16((uint16_t)qn);
    for (const QuestLogEntry& q : d.quests) {
        payload.u32(q.id);
        for (uint16_t k : q.kills) payload.u16(k);
        for (uint16_t k : q.items) payload.u16(k);
        payload.u8(q.complete ? 1 : 0);
    }
    payload.cstr(d.profileId);   // v3 identity (V1/V2 readers stop before this)
    // v3 trailing block, ignored by older readers: quests already turned in (area-trigger gates).
    payload.u16((uint16_t)std::min<size_t>(d.completedQuests.size(), 65535));
    for (uint32_t id : d.completedQuests) payload.u32(id);
    // v4: dynamic group membership. A dismissed companion keeps its profile and items.
    payload.u8((uint8_t)(d.companionMask & 0x0F));
    Writer file;
    file.u32(kMagic);
    file.u16(kSaveVersion);
    file.u16(0);
    file.u32((uint32_t)payload.b.size());
    file.raw(payload.b);
    file.u32(fnv(payload.b.data(), payload.b.size()));

    const std::string finalPath(path);
    const std::string tmp = finalPath + ".tmp";
    const std::string bak = finalPath + ".bak";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) { err = "cannot write " + tmp; return false; }
    setvbuf(f, nullptr, _IOFBF, 16 * 1024);
    const size_t wrote = fwrite(file.b.data(), 1, file.b.size(), f);
    const int flushed = fflush(f);
    const int closed = fclose(f);
    if (wrote != file.b.size() || flushed != 0 || closed != 0) {
        remove(tmp.c_str());
        err = "the save could not be written (SD card full or removed?)";
        return false;
    }
    remove(bak.c_str());
    rename(finalPath.c_str(), bak.c_str());
    if (rename(tmp.c_str(), finalPath.c_str()) != 0) {
        rename(bak.c_str(), finalPath.c_str());
        remove(tmp.c_str());
        err = "the save could not be moved into place";
        return false;
    }
    err.clear();
    return true;
}

namespace {
bool loadFile(const char* path, OfflineSaveData& out, std::string& err) {
    FILE* f = fopen(path, "rb");
    if (!f) { err = "no save file"; return false; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); err = "seek failed"; return false; }
    const long len = ftell(f);
    if (len < 16 || (unsigned long)len > kMaxSaveBytes) { fclose(f); err = "bad save size"; return false; }
    Bytes buf((size_t)len);
    rewind(f);
    const size_t got = fread(buf.data(), 1, buf.size(), f);
    fclose(f);
    if (got != buf.size()) { err = "short read"; return false; }
    Reader r(buf);
    if (r.u32() != kMagic) { err = "not a WoW3DS save"; return false; }
    const uint16_t ver = r.u16();
    r.u16();
    const uint32_t payloadLen = r.u32();
    if (r.bad || payloadLen > r.left() || payloadLen + 4 != r.left()) { err = "truncated save"; return false; }
    const uint8_t* payload = buf.data() + r.pos;
    const uint32_t want = [&] { Reader c(buf, r.pos + payloadLen); return c.u32(); }();
    if (fnv(payload, payloadLen) != want) { err = "save checksum mismatch"; return false; }
    if (ver < 1 || ver > kSaveVersion) { err = "unsupported save version " + std::to_string(ver); return false; }
    Reader p(payload, payloadLen);
    OfflineSaveData d;
    d.version = ver;
    (void)p.u32();
    d.seed = p.u32();
    d.playTimeSec = p.u32();
    d.rosterCount = p.u8();
    if (d.rosterCount > 4) { err = "malformed character roster"; return false; }

    if (ver == 1) {
        OldBag bags[4][20];
        uint8_t bagCount[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; ++i)
            if (!getProfileV1(p, d.roster[(size_t)i], bags[i], &bagCount[i])) {
                err = "malformed character profile (v1)";
                return false;
            }
        d.active = p.u8();
        if (d.active >= 4) d.active = 0;
        OldBag botBags[4][20];
        uint8_t botBagCount[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; ++i)
            if (!getProfileV1(p, d.bots[(size_t)i], botBags[i], &botBagCount[i])) {
                err = "malformed companion profile (v1)";
                return false;
            }
        uint64_t next = 1;
        for (int i = 0; i < 4; ++i) migrateProfile(d, d.roster[(size_t)i], 0, bags[i], bagCount[i], &next);
        for (int i = 0; i < 4; ++i) migrateProfile(d, d.bots[(size_t)i], 1 + i, botBags[i], botBagCount[i], &next);
        d.nextItemId = next;
        d.loot = LootSettings();
    } else {
        for (CharacterProfile& c : d.roster)
            if (!getProfile(p, c)) { err = "malformed character profile"; return false; }
        d.active = p.u8();
        if (d.active >= 4) d.active = 0;
        for (CharacterProfile& b : d.bots)
            if (!getProfile(p, b)) { err = "malformed companion profile"; return false; }
        d.loot.equipmentRatePct = p.u16();
        d.loot.mode = p.u8();
        d.loot.allowRare = p.u8() != 0;
        if (d.loot.equipmentRatePct < 50 || d.loot.equipmentRatePct > 500) d.loot.equipmentRatePct = 100;
        if (d.loot.mode > 2) d.loot.mode = 1;
        d.nextItemId = p.u64();
        const uint32_t n = p.u32();
        if (n > (uint32_t)kMaxItemInstances) { err = "too many items"; return false; }
        for (uint32_t i = 0; i < n && !p.bad; ++i) {
            ItemInstance it;
            it.used = true;
            it.id = p.u64();
            it.entry = p.u32();
            it.count = p.u16();
            it.owner = p.u8();
            it.equipped = p.u8() != 0;
            it.slot = p.u8();
            it.durability = p.u32();
            it.maxDurability = p.u32();
            it.bindState = p.u8();
            if (it.owner > kMaxParty || it.entry == 0) continue;
            if (it.id >= d.nextItemId) d.nextItemId = it.id + 1;
            d.items.push_back(it);
        }
    }
    if (d.rosterCount && d.roster[d.active].used) d.player = d.roster[d.active];
    d.commands.tank = p.u8();
    d.commands.healer = p.u8();
    d.commands.dps1 = p.u8();
    d.commands.dps2 = p.u8();
    d.commands.formation = p.u8();
    p.u8();
    const uint16_t qn = p.u16();
    if (qn > 64) { err = "malformed quest log"; return false; }
    for (uint16_t i = 0; i < qn && !p.bad; ++i) {
        QuestLogEntry q;
        q.id = p.u32();
        for (uint16_t& k : q.kills) k = p.u16();
        for (uint16_t& k : q.items) k = p.u16();
        q.complete = p.u8() != 0;
        d.quests.push_back(q);
    }
    if (ver >= 3) {
        d.profileId = p.cstr();
        if (d.profileId.size() > 32) { err = "malformed profile identity"; return false; }
        // Optional trailing completed-quest block (old v3 saves stop before it).
        if (p.left() >= 2) {
            const uint16_t cn = p.u16();
            if (cn > 4096) { err = "malformed completed quests"; return false; }
            for (uint16_t i = 0; i < cn && p.left() >= 4; ++i) d.completedQuests.push_back(p.u32());
        }
        if (ver >= 4 && p.left() >= 1) d.companionMask = (uint8_t)(p.u8() & 0x0F);
    }
    if (p.bad) { err = "malformed save payload"; return false; }
    out = std::move(d);
    err.clear();
    return true;
}
}  // namespace

bool loadOffline(const char* path, OfflineSaveData& data, std::string& err) {
    std::string first;
    if (loadFile(path, data, first)) return true;
    const std::string bak = std::string(path) + ".bak";
    std::string second;
    if (loadFile(bak.c_str(), data, second)) {
        err = "the main save was unreadable (" + first + "); restored the backup";
        return true;
    }
    err = first + " / backup: " + second;
    return false;
}

bool offlineSaveExists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

bool deleteOfflineSave(const char* path, std::string& err) {
    const std::string p(path);
    remove((p + ".tmp").c_str());
    remove((p + ".bak").c_str());
    if (remove(p.c_str()) != 0) {
        FILE* f = fopen(p.c_str(), "rb");
        if (f) { fclose(f); err = "could not delete the save"; return false; }
    }
    err.clear();
    return true;
}

}  // namespace offline
}  // namespace w3n
