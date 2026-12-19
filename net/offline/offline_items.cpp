// offline_items.cpp — P6 item instances, equipment rules, derived combat stats and level sync.
//
// Ownership is structural: an ItemInstance has exactly one owner and one location. Claiming loot
// creates the instance; transfers move it. Nothing copies an entry number into a second slot.
#include "offline_items.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace w3n {
namespace offline {

namespace {

int slotForInv(uint32_t inv) {
    switch (inv) {
        case 1: return EqHead;
        case 2: return EqNeck;
        case 3: return EqShoulders;
        case 4: return EqShirt;
        case 5: case 20: return EqChest;
        case 6: return EqWaist;
        case 7: return EqLegs;
        case 8: return EqFeet;
        case 9: return EqWrists;
        case 10: return EqHands;
        case 11: return EqRing1;
        case 12: return EqTrinket1;
        case 16: return EqBack;
        case 13: case 17: case 21: return EqMainHand;
        case 22: case 14: case 23: return EqOffHand;
        case 15: case 25: case 26: return EqRanged;
        case 19: return EqTabard;
        default: return -1;
    }
}

bool armorAllowed(uint8_t cls, uint32_t subclass) {
    // subclass 1 cloth, 2 leather, 3 mail, 4 plate, 6 shield
    if (subclass == 0) return true;
    if (subclass == 6) return classCanUseShield(cls);
    int max = 1;   // cloth
    switch (cls) {
        case 1: max = 4; break;   // warrior
        case 2: max = 4; break;   // paladin (not in the sample, but valid)
        case 3: max = 2; break;   // rogue
        case 4: max = 3; break;   // hunter
        case 5: max = 1; break;   // priest
        case 7: max = 3; break;   // shaman
        case 8: max = 1; break;   // mage
        case 9: max = 1; break;   // warlock
        case 11: max = 2; break;  // druid
        default: max = 1;
    }
    return subclass >= 1 && subclass <= (uint32_t)max;
}

bool weaponAllowed(uint8_t cls, uint32_t sub) {
    // Vanilla ItemSubClassWeapon: 0 axe1H, 1 axe2H, 2 bow, 3 gun, 4 mace1H, 5 mace2H, 6 polearm,
    // 7 sword1H, 8 sword2H, 9 staff, 10 exotic, 11 fist, 13 dagger, 15 thrown, 16 crossbow, 17 wand,
    // 18 fishing, 19 polearm (2H).
    switch (cls) {
        case 1:   // warrior: everything except wands
            return sub != 17;
        case 3:   // rogue: daggers, swords, maces, fists, thrown, bows, guns, crossbows
            return sub == 0 || sub == 4 || sub == 7 || sub == 11 || sub == 13 || sub == 15 || sub == 2 || sub == 3 || sub == 16;
        case 4:   // hunter
            return sub == 0 || sub == 1 || sub == 4 || sub == 7 || sub == 8 || sub == 9 || sub == 13 || sub == 2 || sub == 3 || sub == 16 || sub == 6 || sub == 19;
        case 5:   // priest: staff, dagger, mace, wand
            return sub == 9 || sub == 13 || sub == 4 || sub == 17;
        case 8:   // mage: staff, dagger, sword, wand
            return sub == 9 || sub == 13 || sub == 7 || sub == 17;
        default:
            return true;
    }
}

bool isStackable(const ItemTemplate& it) { return it.maxStack > 1 && it.inventoryType == 0; }

}  // namespace

// ---------------------------------------------------------------- helpers
bool classCanUseArmor(uint8_t cls, uint32_t subclass) { return armorAllowed(cls, subclass); }
bool classCanUseWeapon(uint8_t cls, uint32_t subclass) { return weaponAllowed(cls, subclass); }
bool classCanUseShield(uint8_t cls) { return cls == 1 || cls == 2 || cls == 7; }
bool isTwoHanded(uint32_t invType) { return invType == 17; }
bool isShield(uint32_t invType) { return invType == 14; }

uint8_t equipSlotForInventoryType(uint32_t invType, bool secondRing) {
    if (invType == 11) return secondRing ? EqRing2 : EqRing1;
    if (invType == 12) return secondRing ? EqTrinket2 : EqTrinket1;
    const int s = slotForInv(invType);
    return s < 0 ? (uint8_t)255 : (uint8_t)s;
}

const char* equipSlotName(uint8_t slot) {
    static const char* n[19] = {"Head", "Neck", "Shoulders", "Shirt", "Chest", "Waist", "Legs", "Feet",
                                "Wrists", "Hands", "Ring 1", "Ring 2", "Trinket 1", "Trinket 2", "Back",
                                "Main Hand", "Off Hand", "Ranged", "Tabard"};
    return slot < 19 ? n[slot] : "?";
}

void basePools(uint8_t cls, uint16_t level, uint32_t* hp, uint32_t* power, uint8_t* powerType) {
    // Calibrated to the existing level-10 companion templates: 320 / 240 / 200 / 230.
    const uint32_t l = level ? level : 1;
    uint32_t h = 60, p = 100;
    uint8_t pt = 0;
    switch (cls) {
        case 1: h = 50 + 27 * l; p = 100; pt = 1; break;              // warrior: rage
        case 3: h = 30 + 20 * l; p = 100; pt = 3; break;              // rogue: energy
        case 5: h = 30 + 21 * l; p = 80 + 18 * l; pt = 0; break;      // priest: mana
        case 8: h = 20 + 18 * l; p = 100 + 20 * l; pt = 0; break;     // mage: mana
        case 4: h = 40 + 22 * l; p = 100 + 18 * l; pt = 0; break;     // hunter (future)
        case 2: h = 55 + 25 * l; p = 80 + 18 * l; pt = 0; break;      // paladin (future)
        default: h = 30 + 18 * l; p = 100; pt = 0; break;
    }
    if (hp) *hp = h;
    if (power) *power = p;
    if (powerType) *powerType = pt;
}

uint8_t classSpellsFor(uint8_t cls, uint8_t role, uint16_t level, const WorldData* data,
                       std::array<uint32_t, kMaxSpellsPerUnit>& out) {
    out.fill(0);
    struct Entry { uint32_t id; uint16_t level; };
    static const Entry warrior[] = {{6603, 1}, {78, 1}, {6673, 1}, {355, 1}};
    static const Entry priest[] = {{585, 1}, {2050, 1}, {2061, 1}, {1243, 1}};
    static const Entry mage[] = {{133, 1}, {116, 1}, {2136, 4}};
    static const Entry rogue[] = {{6603, 1}, {1752, 1}, {2098, 1}, {1766, 4}};
    const Entry* list = warrior;
    int n = 4;
    if (cls == 5) { list = priest; n = 4; }
    else if (cls == 8) { list = mage; n = 3; }
    else if (cls == 3) { list = rogue; n = 4; }
    (void)role;
    uint8_t count = 0;
    for (int i = 0; i < n && count < out.size(); ++i) {
        if (list[i].level > level) continue;
        if (data && !data->spell(list[i].id)) continue;
        out[count++] = list[i].id;
    }
    // A healer without its heal spell would be useless: keep the base heal whenever the pack has it.
    if (count == 0 && data) {
        for (uint32_t id : {585u, 133u, 78u}) {
            const SpellDef* s = data->spell(id);
            if (s && s->kind != SpellKind::Buff) { out[count++] = id; break; }
        }
    }
    return count;
}

int32_t itemScore(uint8_t cls, uint8_t role, uint16_t level, const ItemTemplate& it) {
    (void)level;
    const uint32_t inv = it.inventoryType;
    if (slotForInv(inv) < 0) return -1000;   // not equippable
    float score = (float)it.armor;
    const float sta = (float)it.stats[2], str = (float)it.stats[0], agi = (float)it.stats[1];
    const float intel = (float)it.stats[3], spi = (float)it.stats[4];
    const float dps = it.delayMs ? ((it.dmgMin + it.dmgMax) * 0.5f) * 1000.0f / (float)it.delayMs : 0.0f;
    switch (role) {
        case (uint8_t)Role::Tank:
            score = score * 1.6f + sta * 4.0f + str * 2.2f + agi * 1.6f + (float)it.block * 2.0f + dps * 5.0f;
            break;
        case (uint8_t)Role::Healer:
            score = score * 0.35f + sta * 1.6f + intel * 3.2f + spi * 2.2f + (float)it.spellPower * 3.5f;
            break;
        case (uint8_t)Role::Caster:
            score = score * 0.30f + sta * 1.2f + intel * 4.0f + spi * 1.2f + (float)it.spellPower * 4.0f +
                    (float)it.critPct * 2.0f;
            break;
        default:   // melee DPS
            score = score * 1.0f + sta * 1.4f + str * 2.6f + agi * 3.0f + dps * 7.0f + (float)it.critPct * 2.0f;
            break;
    }
    if (inv == 14) score += 25.0f;   // a shield matters to the tank beyond its armour
    if (cls == 1 && inv == 14) score += 15.0f;
    return (int32_t)score;
}

// ---------------------------------------------------------------- World: item pool
ItemInstance* World::item(uint64_t id) {
    if (!id) return nullptr;
    for (ItemInstance& it : items_)
        if (it.used && it.id == id) return &it;
    return nullptr;
}
const ItemInstance* World::item(uint64_t id) const {
    if (!id) return nullptr;
    for (const ItemInstance& it : items_)
        if (it.used && it.id == id) return &it;
    return nullptr;
}

uint64_t World::createItem(uint32_t entry, uint16_t count, int owner, bool equipped, uint8_t slot) {
    if (!entry || !data_ || !data_->item(entry)) return 0;
    for (ItemInstance& it : items_) {
        if (it.used) continue;
        it = ItemInstance();
        it.used = true;
        it.id = nextItemId_++;
        it.entry = entry;
        it.count = count ? count : 1;
        it.owner = (uint8_t)std::max(0, std::min(4, owner));
        it.equipped = equipped;
        it.slot = slot;
        const ItemTemplate* t = data_->item(entry);
        it.maxDurability = t && t->inventoryType ? 60u : 0u;
        it.durability = it.maxDurability;
        it.bindState = t ? (uint8_t)t->bindType : 0;
        ++itemCount_;
        return it.id;
    }
    return 0;
}

bool World::destroyItem(uint64_t id) {
    ItemInstance* it = item(id);
    if (!it) return false;
    *it = ItemInstance();
    if (itemCount_) --itemCount_;
    return true;
}

bool World::restoreItem(const ItemInstance& src) {
    if (!src.used || !src.id) return false;
    if (item(src.id)) return false;
    for (ItemInstance& it : items_) {
        if (it.used) continue;
        it = src;
        it.used = true;
        if (it.id >= nextItemId_) nextItemId_ = it.id + 1;
        ++itemCount_;
        return true;
    }
    return false;
}

void World::seedStartingGear() {
    for (int owner = 0; owner <= kMaxParty; ++owner) {
        CharacterProfile& p = profiles_[owner];
        for (int slot = 0; slot < 19; ++slot) {
            if (!p.equipment[(size_t)slot] || p.equipIds[(size_t)slot]) continue;
            const uint64_t id = createItem(p.equipment[(size_t)slot], 1, owner, true, (uint8_t)slot);
            if (id) p.equipIds[(size_t)slot] = id;
        }
        refreshProfileItems(owner);
        recalcStats(owner);
    }
}

int World::freeBagSlot(int owner) const {
    if (owner < 0 || owner > kMaxParty) return -1;
    const CharacterProfile& p = profiles_[owner];
    for (int i = 0; i < kBagSlots; ++i)
        if (!p.bagIds[(size_t)i]) return i;
    return -1;
}

int World::bagItemCount(int owner) const {
    if (owner < 0 || owner > kMaxParty) return 0;
    int n = 0;
    for (uint64_t id : profiles_[owner].bagIds)
        if (id) ++n;
    return n;
}

bool World::addItem(int owner, uint32_t entry, uint16_t count, uint32_t nowMs) {
    (void)nowMs;
    if (owner < 0 || owner > kMaxParty || !entry || !data_) return false;
    const ItemTemplate* t = data_->item(entry);
    if (!t) return false;
    uint32_t left = count ? count : 1;
    CharacterProfile& p = profiles_[owner];
    if (isStackable(*t)) {
        for (uint64_t id : p.bagIds) {
            if (!left) break;
            ItemInstance* it = item(id);
            if (!it || it->entry != entry || it->count >= t->maxStack) continue;
            const uint32_t add = std::min<uint32_t>(left, t->maxStack - it->count);
            it->count = (uint16_t)(it->count + add);
            left -= add;
            emit(SimEvent::ItemGained, entity(profiles_[owner].guid) ? profiles_[owner].guid : 0, entry, 0, (int32_t)add,
                 0, (uint8_t)owner);
        }
    }
    while (left) {
        const int slot = freeBagSlot(owner);
        if (slot < 0) {
            if (left != count)
                emitText(SimEvent::Message, player_ ? player_->guid : 0, "Inventory is full; some loot stays on the corpse.");
            else
                emitText(SimEvent::Message, player_ ? player_->guid : 0, "Inventory is full.");
            return left != count;
        }
        const uint32_t add = std::min<uint32_t>(left, t->maxStack ? t->maxStack : 1);
        const uint64_t id = createItem(entry, (uint16_t)add, owner, false, (uint8_t)slot);
        if (!id) return false;
        p.bagIds[(size_t)slot] = id;
        left -= add;
        emit(SimEvent::ItemGained, entity(p.guid) ? p.guid : 0, entry, 0, (int32_t)add, 0, (uint8_t)owner);
    }
    refreshProfileItems(owner);
    return true;
}

void World::addItemToPlayer(uint32_t entry, uint16_t count, uint32_t nowMs) {
    addItem(0, entry, count, nowMs);
}

void World::refreshProfileItems(int owner) {
    if (owner < 0 || owner > kMaxParty) return;
    CharacterProfile& p = profiles_[owner];
    p.equipment.fill(0);
    p.equipIds.fill(0);
    p.bagIds.fill(0);
    for (const ItemInstance& it : items_) {
        if (!it.used || it.owner != owner) continue;
        for (int slot = 0; slot < 19; ++slot) {
            if (it.equipped && it.slot == slot) {
                p.equipIds[(size_t)slot] = it.id;
                p.equipment[(size_t)slot] = it.entry;
            }
        }
        if (!it.equipped && it.slot < kBagSlots) p.bagIds[(size_t)it.slot] = it.id;
    }
}

uint8_t World::equipSlotFor(const ItemTemplate& it) const {
    if (it.inventoryType == 11 || it.inventoryType == 12) return 255;   // chosen by canEquip
    return equipSlotForInventoryType(it.inventoryType);
}

bool World::canEquip(int owner, const ItemTemplate& it, uint8_t slot, std::string* why) const {
    if (owner < 0 || owner > kMaxParty) { if (why) *why = "bad owner"; return false; }
    const CharacterProfile& p = profiles_[owner];
    if (it.requiredLevel && p.level < it.requiredLevel) { if (why) *why = "level too low"; return false; }
    if (it.requiredClassMask && p.cls >= 1 && p.cls <= 11 && !(it.requiredClassMask & (1u << (p.cls - 1)))) {
        if (why) *why = "wrong class";
        return false;
    }
    const int mapped = slotForInv(it.inventoryType);
    if (mapped < 0) { if (why) *why = "not equippable"; return false; }
    if ((it.inventoryType == 11 && (slot == EqRing1 || slot == EqRing2)) ||
        (it.inventoryType == 12 && (slot == EqTrinket1 || slot == EqTrinket2)) ||
        slot == (uint8_t)mapped) {
        // fine
    } else {
        if (why) *why = "wrong slot";
        return false;
    }
    if (it.cls == 4) {   // armor
        if (!classCanUseArmor(p.cls, it.subclass)) { if (why) *why = "armor proficiency"; return false; }
    } else if (it.cls == 2) {   // weapon
        if (!classCanUseWeapon(p.cls, it.subclass)) { if (why) *why = "weapon proficiency"; return false; }
    }
    if (it.unique) {
        int n = 0;
        for (const ItemInstance& x : items_)
            if (x.used && x.owner == owner && x.equipped && x.entry == it.entry) ++n;
        if ((uint32_t)n >= it.unique) { if (why) *why = "unique"; return false; }
    }
    return true;
}

// ---------------------------------------------------------------- World: equip / transfer
void World::recalcStats(int owner) {
    if (owner < 0 || owner > kMaxParty) return;
    CharacterProfile& p = profiles_[owner];
    Entity* e = owner == 0 ? player_ : bot(owner - 1);
    if (!e || !data_) return;

    int32_t stat[5] = {0, 0, 0, 0, 0};
    uint32_t armor = 0, blockValue = 0;
    int32_t spellPower = 0, critFromGear = 0;
    const ItemTemplate* weapon = nullptr;
    for (const ItemInstance& it : items_) {
        if (!it.used || it.owner != owner || !it.equipped) continue;
        const ItemTemplate* t = data_->item(it.entry);
        if (!t) continue;
        std::string why;
        if (!canEquip(owner, *t, it.slot, &why)) continue;   // invalid after a level change: no stats
        for (int k = 0; k < 5; ++k) stat[k] += t->stats[(size_t)k];
        armor += t->armor;
        blockValue += t->block;
        spellPower += t->spellPower;
        critFromGear += t->critPct;
        if (it.slot == EqMainHand) weapon = t;
    }

    uint32_t baseHp = p.baseMaxHp, basePower = p.baseMaxPower;
    uint8_t pt = p.powerType;
    if (owner != 0) {
        basePools(p.cls, p.level, &baseHp, &basePower, &pt);
        p.baseMaxHp = baseHp;
        p.baseMaxPower = basePower;
        p.powerType = pt;
    } else if (!p.baseMaxHp) {
        p.baseMaxHp = p.maxHp ? p.maxHp : 100;
        p.baseMaxPower = p.maxPower ? p.maxPower : 100;
        baseHp = p.baseMaxHp;
        basePower = p.baseMaxPower;
    }

    const uint32_t newMaxHp = baseHp + (uint32_t)std::max<int32_t>(0, stat[2]) * 6;
    uint32_t newMaxPower = basePower;
    if (pt == 0) newMaxPower += (uint32_t)std::max<int32_t>(0, stat[3]) * 10;
    if (newMaxHp < 30) return;
    if (newMaxPower < 20) newMaxPower = 20;

    const int32_t oldMax = (int32_t)e->maxHp;
    const float hpFrac = oldMax > 0 ? (float)e->hp / (float)oldMax : 1.0f;
    const int32_t oldPow = (int32_t)e->maxPower;
    const float powFrac = oldPow > 0 ? (float)e->power / (float)oldPow : 1.0f;

    e->maxHp = newMaxHp;
    e->maxPower = newMaxPower;
    e->powerType = pt;
    e->armor = armor;
    e->attackPower = stat[0] * 2 + (p.cls == 3 ? stat[1] * 2 : 0);
    e->critPct = (uint8_t)std::min<int32_t>(30, 5 + stat[1] / 25 + critFromGear);
    e->spellPower = spellPower;
    e->blockPct = 0;
    e->blockValue = 0;
    if (p.cls == 1) {
        for (const ItemInstance& it : items_) {
            if (!it.used || it.owner != owner || !it.equipped || it.slot != EqOffHand) continue;
            const ItemTemplate* t = data_->item(it.entry);
            if (t && isShield(t->inventoryType)) {
                e->blockPct = 5;
                e->blockValue = t->armor + t->block + blockValue;
            }
        }
    }
    if (weapon) {
        e->dmgMin = (uint32_t)std::max(1.0f, weapon->dmgMin);
        e->dmgMax = (uint32_t)std::max(1.0f, weapon->dmgMax);
        if (weapon->delayMs >= 500) e->attackMs = weapon->delayMs;
        e->dmgMin += (uint32_t)std::max<int32_t>(0, (int32_t)e->attackPower) / 14;
        e->dmgMax += (uint32_t)std::max<int32_t>(0, (int32_t)e->attackPower) / 14;
    } else {
        e->dmgMin = 1 + (uint32_t)std::max<int32_t>(0, (int32_t)e->attackPower) / 14;
        e->dmgMax = 2 + (uint32_t)std::max<int32_t>(0, (int32_t)e->attackPower) / 14;
        e->attackMs = 2000;
    }
    if (!e->dead) {
        e->hp = std::max<int32_t>(1, std::min<int32_t>((int32_t)e->maxHp, (int32_t)(hpFrac * (float)e->maxHp)));
        e->power = std::max<int32_t>(0, std::min<int32_t>((int32_t)e->maxPower, (int32_t)(powFrac * (float)e->maxPower)));
    }
    if (e->hp > (int32_t)e->maxHp) e->hp = (int32_t)e->maxHp;
    if (e->power > (int32_t)e->maxPower) e->power = (int32_t)e->maxPower;
    p.maxHp = e->maxHp;
    p.maxPower = e->maxPower;
    p.hp = e->hp;
    p.power = e->power;
}

bool World::equipFromBag(int owner, uint64_t id, uint32_t nowMs) {
    ItemInstance* it = item(id);
    if (!it || it->owner != owner || it->equipped || !data_) return false;
    const ItemTemplate* t = data_->item(it->entry);
    if (!t) return false;
    CharacterProfile& p = profiles_[owner];
    uint8_t slot = equipSlotFor(*t);
    if (slot == 255) {
        if (t->inventoryType == 11) slot = p.equipIds[EqRing1] ? EqRing2 : EqRing1;
        else if (t->inventoryType == 12) slot = p.equipIds[EqTrinket1] ? EqTrinket2 : EqTrinket1;
        else return false;
    }
    std::string why;
    if (!canEquip(owner, *t, slot, &why)) {
        emitText(SimEvent::Message, owner == 0 && player_ ? player_->guid : p.guid,
                 (std::string("Cannot equip: ") + why).c_str());
        return false;
    }
    // Anything already in the target slot (and the off-hand, for a two-hander) moves to the bags.
    // The slot the new item came from is free once it is equipped, so it is always available.
    const uint8_t bagSlot = it->slot;
    uint8_t vacate[2] = {255, 255};
    int nVacate = 0;
    if (p.equipIds[(size_t)slot] && p.equipIds[(size_t)slot] != it->id) vacate[nVacate++] = slot;
    if (isTwoHanded(t->inventoryType) && slot != EqOffHand && p.equipIds[EqOffHand]) {
        if (!(nVacate == 1 && vacate[0] == EqOffHand)) vacate[nVacate++] = EqOffHand;
    }
    int spare = -1;
    if (nVacate > 1) {
        spare = freeBagSlot(owner);
        if (spare < 0) {
            emitText(SimEvent::Message, owner == 0 && player_ ? player_->guid : p.guid,
                     "Cannot equip: no free bag slot for the displaced item.");
            return false;
        }
    }
    ItemInstance* moved[2] = {nullptr, nullptr};
    for (int k = 0; k < nVacate; ++k) moved[k] = item(p.equipIds[(size_t)vacate[k]]);
    // Atomic from here: the item leaves its bag slot and every displaced item lands in a known slot.
    it->equipped = true;
    it->slot = slot;
    it->bindState = (uint8_t)std::max<int>(it->bindState, t->bindType);
    p.bagIds[(size_t)bagSlot] = 0;
    if (moved[0]) {
        moved[0]->equipped = false;
        moved[0]->slot = bagSlot;
        p.bagIds[(size_t)bagSlot] = moved[0]->id;
    }
    if (moved[1]) {
        moved[1]->equipped = false;
        moved[1]->slot = (uint8_t)spare;
        p.bagIds[(size_t)spare] = moved[1]->id;
    }
    p.equipIds[(size_t)slot] = it->id;
    p.equipment[(size_t)slot] = it->entry;
    refreshProfileItems(owner);
    recalcStats(owner);
    emit(SimEvent::Equipped, p.guid, it->entry, 0, slot, 0, (uint8_t)owner);
    if (owner > 0) aiEvent(AiEquipped, bot(owner - 1), nullptr, 0, it->entry);
    noteEquipped(owner, it->entry);
    (void)nowMs;
    return true;
}

bool World::unequipSlot(int owner, uint8_t slot, uint32_t nowMs) {
    if (owner < 0 || owner > kMaxParty || slot >= 19) return false;
    CharacterProfile& p = profiles_[owner];
    ItemInstance* it = item(p.equipIds[(size_t)slot]);
    if (!it) return false;
    const int bag = freeBagSlot(owner);
    if (bag < 0) {
        emitText(SimEvent::Message, owner == 0 && player_ ? player_->guid : p.guid, "Inventory is full.");
        return false;
    }
    it->equipped = false;
    it->slot = (uint8_t)bag;
    p.bagIds[(size_t)bag] = it->id;
    p.equipIds[(size_t)slot] = 0;
    p.equipment[(size_t)slot] = 0;
    refreshProfileItems(owner);
    recalcStats(owner);
    emit(SimEvent::Equipped, p.guid, it->entry, 0, slot, 1, (uint8_t)owner);
    (void)nowMs;
    return true;
}

bool World::transferItem(uint64_t id, int toOwner, uint32_t nowMs) {
    ItemInstance* it = item(id);
    if (!it || toOwner < 0 || toOwner > kMaxParty || it->owner == toOwner || it->equipped) return false;
    const int dst = freeBagSlot(toOwner);
    if (dst < 0) return false;
    const int src = it->owner;
    profiles_[src].bagIds[(size_t)it->slot] = 0;
    it->owner = (uint8_t)toOwner;
    it->slot = (uint8_t)dst;
    it->bindState = it->bindState;
    profiles_[toOwner].bagIds[(size_t)dst] = it->id;
    refreshProfileItems(src);
    refreshProfileItems(toOwner);
    recalcStats(toOwner);
    emit(SimEvent::ItemMoved, profiles_[src].guid, profiles_[toOwner].guid, 0, (int32_t)it->entry, 0, (uint8_t)toOwner);
    (void)nowMs;
    return true;
}

// ---------------------------------------------------------------- level sync
void World::syncCompanionLevels(uint32_t nowMs) {
    if (!player_ || !data_) return;
    const uint16_t lvl = player_->level ? player_->level : 1;
    bool leveled = false;
    for (int i = 0; i < kMaxParty; ++i) {
        Entity* b = bot(i);
        if (!b) continue;
        CharacterProfile& p = profiles_[1 + i];
        const uint16_t old = p.level;
        p.level = lvl;
        p.xp = 0;
        p.nextXp = 0;
        p.talentPoints = lvl > 9 ? (uint32_t)(lvl - 9) : 0;
        p.specRank = (uint8_t)std::min<uint16_t>(3, lvl / 10);
        p.spellCount = classSpellsFor(p.cls, p.role, lvl, data_, p.spells);
        b->level = (uint8_t)std::min<uint16_t>(lvl, 60);
        b->spellCount = std::min<uint8_t>(p.spellCount, (uint8_t)b->spells.size());
        for (uint8_t k = 0; k < b->spellCount; ++k) b->spells[k] = p.spells[k];
        // Requirements that no longer hold (a level decrease or an edited save) are not applied.
        for (int slot = 0; slot < 19; ++slot) {
            ItemInstance* it = item(p.equipIds[(size_t)slot]);
            if (!it) continue;
            const ItemTemplate* t = data_->item(it->entry);
            if (!t) continue;
            std::string why;
            if (!canEquip(1 + i, *t, (uint8_t)slot, &why)) {
                if (unequipSlot(1 + i, (uint8_t)slot, nowMs)) continue;
                emitText(SimEvent::Message, p.guid, "Equipment no longer usable; it stays in a bag slot when possible.");
            }
        }
        recalcStats(1 + i);
        if (p.hp <= 0) p.hp = (int32_t)p.maxHp;
        if (old != lvl) {
            emit(SimEvent::CompanionLevel, p.guid, 0, 0, lvl);
            leveled = true;
        }
    }
    if (leveled && now_) sayPhrase((int)rng_.below(kMaxParty), ChatLevel);
    // The player's own equipment contributes the same way.
    recalcStats(0);
}

// ---------------------------------------------------------------- scoring
int32_t World::scoreItem(const Entity& bot, const ItemTemplate& it, const ItemTemplate* equipped) const {
    if (!data_) return -1000;
    const uint8_t slot = equipSlotFor(it);
    if (slot == 255 && it.inventoryType != 11 && it.inventoryType != 12) return -1000;
    std::string why;
    const uint8_t checkSlot = slot == 255 ? (uint8_t)EqRing1 : slot;
    if (!canEquip(1 + std::max(0, (int)bot.botIndex), it, checkSlot, &why)) return -1000;
    const uint8_t role = profiles_[1 + std::max(0, (int)bot.botIndex)].role;
    const int32_t s = itemScore(profiles_[1 + std::max(0, (int)bot.botIndex)].cls, role,
                                profiles_[1 + std::max(0, (int)bot.botIndex)].level, it);
    if (!equipped) return s;
    return s - itemScore(profiles_[1 + std::max(0, (int)bot.botIndex)].cls, role,
                         profiles_[1 + std::max(0, (int)bot.botIndex)].level, *equipped);
}

bool World::isUpgradeFor(const Entity& bot, const ItemTemplate& it, int32_t* margin) const {
    const int idx = bot.botIndex < 0 ? 0 : bot.botIndex;
    const uint8_t slot = equipSlotFor(it);
    uint8_t useSlot = slot;
    if (slot == 255) {
        const CharacterProfile& p = profiles_[1 + idx];
        if (it.inventoryType == 11) useSlot = p.equipIds[EqRing1] ? EqRing2 : EqRing1;
        else if (it.inventoryType == 12) useSlot = p.equipIds[EqTrinket1] ? EqTrinket2 : EqTrinket1;
        else { if (margin) *margin = -100; return false; }
    }
    const CharacterProfile& p = profiles_[1 + idx];
    const ItemTemplate* eq = nullptr;
    if (const ItemInstance* cur = item(p.equipIds[(size_t)useSlot])) eq = data_ ? data_->item(cur->entry) : nullptr;
    if (!eq) { if (margin) *margin = 100; return itemScore(p.cls, p.role, p.level, it) > 0; }
    const int32_t a = itemScore(p.cls, p.role, p.level, it);
    const int32_t b = itemScore(p.cls, p.role, p.level, *eq);
    const int32_t m = b > 0 ? (a - b) * 100 / b : (a > 0 ? 100 : -100);
    if (margin) *margin = m;
    return m >= 8;
}

// ---------------------------------------------------------------- loot economy
bool World::claimLoot(Entity& corpse, int slot, int owner, uint32_t nowMs) {
    if (!corpse.dead || slot < 0 || slot >= corpse.lootCount) return false;
    LootSlotState& s = corpse.loot[(size_t)slot];
    if (s.taken) return false;
    if (owner < 0 || owner > kMaxParty) return false;
    // Create the instance first; only a successful placement consumes the loot slot.
    CharacterProfile& p = profiles_[owner];
    const ItemTemplate* t = data_ ? data_->item(s.item) : nullptr;
    if (!t) return false;
    int bag = -1;
    if (isStackable(*t)) {
        for (uint64_t id : p.bagIds) {
            ItemInstance* it = item(id);
            if (it && it->entry == s.item && it->count < t->maxStack) { bag = it->slot; break; }
        }
    }
    if (bag < 0) bag = freeBagSlot(owner);
    if (bag < 0) {
        emitText(SimEvent::Message, player_ ? player_->guid : 0, "Inventory is full; the item stays on the corpse.");
        return false;
    }
    if (isStackable(*t)) {
        for (uint64_t id : p.bagIds) {
            ItemInstance* it = item(id);
            if (!it || it->entry != s.item || it->count >= t->maxStack) continue;
            const uint16_t add = (uint16_t)std::min<uint32_t>(s.count, t->maxStack - it->count);
            it->count = (uint16_t)(it->count + add);
            s.count = (uint16_t)(s.count - add);
            if (s.count) continue;
            s.taken = true;
            s.instanceId = it->id;
            emit(SimEvent::ItemGained, p.guid, s.item, 0, add, 0, (uint8_t)owner);
            if (owner > 0 && s.quality >= 2) aiEvent(AiLoot, bot(owner - 1), nullptr, add, s.item);
            break;
        }
        if (s.taken) {
            bool left = false;
            for (int i = 0; i < corpse.lootCount; ++i) left = left || !corpse.loot[(size_t)i].taken;
            if (!left && !corpse.lootMoney) corpse.looted = true;
            refreshProfileItems(owner);
            (void)nowMs;
            return true;
        }
    }
    const uint64_t id = createItem(s.item, s.count, owner, false, (uint8_t)bag);
    if (!id) return false;
    p.bagIds[(size_t)bag] = id;
    s.taken = true;
    s.instanceId = id;
    emit(SimEvent::ItemGained, p.guid, s.item, 0, s.count, 0, (uint8_t)owner);
    if (owner > 0 && s.quality >= 2) aiEvent(AiLoot, bot(owner - 1), nullptr, s.count, s.item);
    bool left = false;
    for (int i = 0; i < corpse.lootCount; ++i) left = left || !corpse.loot[(size_t)i].taken;
    if (!left && !corpse.lootMoney) corpse.looted = true;
    refreshProfileItems(owner);
    (void)nowMs;
    return true;
}

int World::distributeLoot(Entity& corpse, uint32_t nowMs) {
    if (!data_ || loot_.mode == 0) return 0;
    int claimed = 0;
    for (int s = 0; s < corpse.lootCount; ++s) {
        LootSlotState& l = corpse.loot[(size_t)s];
        if (l.taken) continue;
        const ItemTemplate* t = data_->item(l.item);
        if (!t) continue;
        // Quest items, materials, consumables and all protected valuables go to the player.
        const bool protectedItem = l.protectedItem;
        const bool goods = l.category == 1 || l.category == 2 || l.category == 3;
        if (goods || protectedItem) {
            if (claimLoot(corpse, s, 0, nowMs)) {
                ++claimed;
                if (l.quality >= 3) noteLootRare(0, l.item);
            }
            continue;
        }
        if (l.category != 0) { if (claimLoot(corpse, s, 0, nowMs)) ++claimed; continue; }
        // Equipment: player first, then the best companion upgrade.
        int best = -1, bestMargin = -1000;
        for (int i = 0; i < kMaxParty; ++i) {
            Entity* b = bot(i);
            if (!b || !b->alive()) continue;
            int32_t margin = 0;
            if (!isUpgradeFor(*b, *t, &margin)) continue;
            if (loot_.mode == 1 && (protectedItem || l.quality >= 3)) continue;   // smart mode protects valuables
            if (loot_.mode == 2 && l.quality >= 3 && !loot_.allowRare) continue;
            if (margin > bestMargin) { bestMargin = margin; best = i; }
        }
        if (best >= 0) {
            if (claimLoot(corpse, s, 1 + best, nowMs)) {
                ++claimed;
                const uint64_t id = corpse.loot[(size_t)s].instanceId;
                const ItemInstance* it = item(id);
                if (it && profiles_[1 + best].autoEquip && bestMargin >= 10) {
                    if (equipFromBag(1 + best, id, nowMs)) {
                        emit(SimEvent::Equipped, profiles_[1 + best].guid, it->entry, 0, 0, 2, (uint8_t)(1 + best));
                    } else {
                        emitText(SimEvent::Message, profiles_[1 + best].guid, "Saved for later (cannot equip yet).");
                    }
                } else if (it) {
                    emit(SimEvent::ItemMoved, profiles_[0].guid, profiles_[1 + best].guid, 0, (int32_t)it->entry, 0,
                         (uint8_t)(1 + best));
                }
                continue;
            }
        }
        // No companion claim: leave it for the player (manual claim stays available).
    }
    return claimed;
}

}  // namespace offline
}  // namespace w3n
