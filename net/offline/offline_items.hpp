// offline_items.hpp — P6 item instances, equipment rules, stat derivation and progression helpers.
//
// The offline world now owns real item instances (one owner, stable id) instead of bare entry numbers.
// This header declares the pure helpers used by World; the authoritative methods live in
// offline_items.cpp and are exercised by net/tests/offline_test.cpp.
#pragma once

#include <cstdint>
#include <string>

#include "offline_core.hpp"

namespace w3n {
namespace offline {

// Equipment slots follow the 1.12 player layout used by GameSession's paper doll.
enum EquipSlot : uint8_t {
    EqHead = 0, EqNeck = 1, EqShoulders = 2, EqShirt = 3, EqChest = 4, EqWaist = 5, EqLegs = 6,
    EqFeet = 7, EqWrists = 8, EqHands = 9, EqRing1 = 10, EqRing2 = 11, EqTrinket1 = 12, EqTrinket2 = 13,
    EqBack = 14, EqMainHand = 15, EqOffHand = 16, EqRanged = 17, EqTabard = 18, kEquipSlots = 19,
};

// Class ids as in the client (1 warrior, 3 rogue, 5 priest, 8 mage, ...).
bool classCanUseArmor(uint8_t cls, uint32_t subclass);
bool classCanUseWeapon(uint8_t cls, uint32_t subclass);
bool classCanUseShield(uint8_t cls);
uint8_t equipSlotForInventoryType(uint32_t invType, bool secondRing = false);
bool isTwoHanded(uint32_t invType);
bool isShield(uint32_t invType);

// Base pools from the class/level curves documented in docs/OFFLINE_COMPANION_PROGRESS.md.
void basePools(uint8_t cls, uint16_t level, uint32_t* hp, uint32_t* power, uint8_t* powerType);
// Automatic skills: only spell ids present in the pack are returned.
uint8_t classSpellsFor(uint8_t cls, uint8_t role, uint16_t level, const WorldData* data,
                       std::array<uint32_t, kMaxSpellsPerUnit>& out);

// The deterministic auto-equip score (role/class weighted, never quality alone).
int32_t itemScore(uint8_t cls, uint8_t role, uint16_t level, const ItemTemplate& it);

const char* equipSlotName(uint8_t slot);

}  // namespace offline
}  // namespace w3n
