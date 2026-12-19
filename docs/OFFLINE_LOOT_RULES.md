# Offline loot rules (P6)

This document is the authoritative description of how creature loot is generated and who gets
it. The code lives in `net/offline/offline_world.cpp` (`rollLoot`), `offline_items.cpp`
(`claimLoot`, `distributeLoot`, `itemScore`, `isUpgradeFor`) and `offline_commands.cpp`
(`/p loot ...`).

## 1. One roll per creature

When a creature dies, `rollLoot` runs once:

1. money is rolled from the loot table's `moneyMin..moneyMax`;
2. each table entry is rolled once with `rng_.below(10000)` against its chance;
3. a successful entry creates exactly one loot slot with a count in `minCount..maxCount`;
4. `looted` is set when every slot is taken.

The function is not called again for the same corpse. Reopening loot, re-entering the area or a
save/load does not reroll. Respawns create a new creature with a new roll.

All randomness comes from the world's seeded RNG, so a seed + input sequence reproduces the same
drops.

## 2. Loot categories

Every loot entry carries a category byte (`.w3do` v2; v1 packs default to 0):

| Category | Meaning | Rate multiplier | Typical destination |
| --- | --- | --- | --- |
| 0 | ordinary equipment | yes | player or best companion upgrade |
| 1 | quest item | no | player |
| 2 | material / trade good | no | player |
| 3 | consumable | no | player |
| 4 | guaranteed drop (chance 10000) | no | player (or equipment rules if category 0) |

Only category 0 entries with `0 < chance < 10000` are scaled. Guaranteed entries, quest items
and materials keep their Vanilla chance even at 500 %.

## 3. Rate multiplier

```
effectiveChance = min(10000, floor(chance * ratePct / 100))
```

`ratePct` is stored in the save (`LootSettings::equipmentRatePct`), defaults to 100 and is changed
with `/p loot rate <50..500>`. It never affects money, materials, quest items or guaranteed loot.
Because each entry is rolled at most once, a 300 % rate cannot produce duplicates of the same
entry from one creature.

## 4. Protection of valuables

When a slot is generated, `protectedItem` is set for quality >= 3 (rare, epic, legendary). In
Smart Auto mode protected items always go to the player. In Autonomous mode a companion may
claim them only when `allowRare` is on (`/p loot rare on`). Manual mode never auto-claims.

Quality is never used as a positive signal on its own for choosing a companion: protection is a
veto, not a bonus.

## 5. Distribution

`distributeLoot` runs after a kill in modes 1 and 2. For every untaken slot:

1. **Quest items, materials, consumables, and protected valuables** -> the player, if there is
   bag space (otherwise the slot stays for manual looting).
2. **Other category-0 equipment** -> compute the upgrade margin for every living companion.
   Smart Auto additionally skips rare-or-better and protected items (player keeps them).
   Autonomous skips rare-or-better unless `allowRare` is on.
3. The companion with the highest margin >= 8 % gets the item. With auto-equip on and a margin
   >= 10 %, it is equipped immediately; otherwise it is stored in that companion's bag.
4. If no companion qualifies, the item stays on the corpse for the player.

Ties go to the lower party index (tank, healer, melee DPS, caster), which keeps distribution
deterministic. Player bag space is checked before manual claims; a full bag leaves the slot on
the corpse and emits a message.

## 6. Upgrade scoring

`itemScore` combines armour, stamina, primary stats, weapon DPS, spell power and crit by role.
It is intentionally not quality-driven.

```
dps = (dmgMin + dmgMax) / 2 * 1000 / delayMs

tank   = armour*1.6 + sta*4.0 + str*2.2 + agi*1.6 + block*2.0 + dps*5.0
healer = armour*0.35 + sta*1.6 + int*3.2 + spi*2.2 + spellPower*3.5
caster = armour*0.30 + sta*1.2 + int*4.0 + spi*1.2 + spellPower*4.0 + crit*2.0
dps    = armour*1.0 + sta*1.4 + str*2.6 + agi*3.0 + dps*7.0 + crit*2.0
```

Shields add 25 score, and 15 more for a warrior. Items the class cannot equip score -1000.
The margin is `(new - equipped) * 100 / equipped`; an empty slot counts as a 100 % upgrade.
A companion only takes an item at margin >= 8 % so trivial sidegrades do not churn gear.

## 7. Modes

| Mode | `/p loot mode` | Behaviour |
| --- | --- | --- |
| Manual | `manual` | No automatic claims. Manual looting only. |
| Smart Auto | `smart` or `auto` (default) | Player keeps valuables, quest items and goods; companions take real upgrades. |
| Autonomous | `autonomous` | As Smart Auto, but rare gear may go to a companion when `allowRare` is on. |

The mode, rate and rare flag are persisted with the save. The PC test harness forces Manual for
the legacy scenarios so older expectations stay valid, then switches modes explicitly in P6
tests.

## 8. Companion bags and auto-equip

Companions have 16 bag slots and 19 equipment slots, exactly like the player. Loot that is not
auto-equipped is stored in their bag and can be inspected or moved with the companion commands.
`/p auto <name> on|off|toggle` controls auto-equip. Auto-equip still runs the full
`canEquip` validation; an item that cannot be equipped yet is kept in the bag.

## 9. Worked examples

Assume a wolf table entry `{Defias Dagger, chance 800, category 0}` and rate 300:

- effective chance = `800 * 300 / 100 = 2400` (24 %);
- the roll happens once per wolf;
- on success, the dagger is offered to the highest-margin companion, but a rogue at full health
  with a worse dagger equipped only takes it if the margin is >= 8 %;
- if the dagger is quality 3, Smart Auto gives it to the player instead.

Assume `{Linen Cloth, chance 3000, category 2}`: the cloth ignores the rate and always uses 30 %,
and it always goes to the player.

## 10. Tests that pin these rules

`net/tests/offline_test.cpp` P6.3:

- 600 rerolls of the same table: guaranteed material and quest item always appear (600/600);
- equipment count grows from the 1x rate to the 3x rate and is strictly larger;
- a protected quality-3 item is claimed exactly once and owned by the player;
- transferring that item to a companion and back leaves exactly one registry entry (no
  duplication).
