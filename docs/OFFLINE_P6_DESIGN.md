# Offline P6 - persistent party, real items, loot economy and a complete loop

P6 keeps the offline architecture of M1-M7 (no socket, the client's own packets, a 20 Hz
authoritative simulation, `.w3do` world packs, four PartyBots, the tiny INT8 policy and the
journaled save). It turns the demo into a persistent single-player party RPG:

- companions live at the player's level and keep their own gear, bags and derived stats;
- every item in the world is a real, uniquely identified instance with one owner;
- creature loot is rolled once, scaled by a configurable economy and distributed by role;
- the party accepts group commands and answers in a deterministic tiny chat;
- one Northshire loop is playable end to end: quest giver -> objectives -> turn-in -> vendor
  upgrade -> save/reload;
- old (pre-P6) saves are migrated instead of discarded.

The online path is untouched. Everything below is inside `net/offline/` plus the optional
companion buttons in the existing Social tab.

## 1. Module map

| File | Responsibility |
| --- | --- |
| `offline_core.hpp` | P6 data model: `ItemTemplate`, `ItemInstance`, profiles with `equipIds`/`bagIds`, `LootSettings`, commands, `ChatIntent`, quest/vendor APIs |
| `offline_items.cpp` | Item registry, equipment validation, stat recalculation, level sync, loot rolls, smart distribution, transfers, auto-equip |
| `offline_commands.cpp` | `/p` commands, companion management, TinyChat phrase selection and anti-spam |
| `offline_world.cpp` | Simulation: combat, movement, death, XP, loot generation, quest progress, respawn |
| `offline_server.cpp` | Packet layer: inventory, item actions, chat, quest giver, quest log fields, vendor, queries, cast-failure routing |
| `offline_save.cpp` | Save v2 writer/reader and the deterministic v1 migrator |
| `offline_data.cpp` / `.hpp` | `.w3do` v2 loader plus the compiled-in sample (now with 12 items and a vendor) |
| `tools/offline_data/export_offline_data.py` | v2 exporter/validator (same data as the C++ sample) |
| `proto3ds/source/game_ui*` | Companion buttons in Social > Group (offline only) |

## 2. Item instances and ownership

`World` owns a fixed registry (`kMaxItemInstances`) of `ItemInstance` records:

```
id (uint64, stable) | entry | count | owner (0 = player, 1..4 = companions)
equipped | slot (0..18 equipment, 0..15 bag) | durability | bindState
```

Invariants:

1. An instance has exactly one owner at any time.
2. A profile never stores stats, only ids: `equipIds[19]` and `bagIds[16]`.
3. `profiles_[i].equipment[19]` is a display cache for `PLAYER_VISIBLE_ITEM_*`; it is rebuilt
   from the registry (`refreshProfileItems`) and never used for combat.
4. Equipping is atomic: the item leaves its bag slot, displaced items land in known slots, then
   `equipIds`/`equipment`, derived stats and the client update are produced in that order.
5. Transfers move the same id between `bagIds` arrays; they never copy the instance. A transfer
   is refused while the item is equipped.

The client's item GUID is `0x4000000000000000 | id`, so the sell/buy and inventory paths map
back to the registry without a second identity.

## 3. Equipment rules and stats

Supported inventory types map to the Vanilla slots (head, neck, shoulders, shirt, chest, waist,
legs, feet, wrists, hands, fingers x2, trinkets x2, back, main hand, off hand, ranged, tabard).

`canEquip` checks, in order:

- owner and required level;
- class mask (`AllowableClass` bit per class);
- slot compatibility (rings/trinkets may use either pair slot);
- armour proficiency (cloth/leather/mail/plate per class);
- weapon proficiency (subclass per class);
- unique count among currently equipped items;
- two-handed weapons displace the off-hand (into a free bag slot, or the equip fails).

Derived stats are recalculated from the real equipped instances (`recalcStats`): stamina to
health, intellect/spirit to power where relevant, strength/agility to attack power, agility to
crit, armour, block (shield only), weapon damage/delay and spell power. There is no cosmetic-only
gear: unequipping or an illegal item (for example after a level change) removes its contribution.

Unsupported on purpose: set bonuses, random suffixes, enchant effects, sockets, durability loss
in combat, resistances beyond display, ranged auto-shot, item scaling by rating. Those fields
round-trip through the save/registry but do not change combat.

## 4. Companion progression

- `companion.level = player.level`; companions have no independent XP.
- On every level change (`syncCompanionLevels`) each companion recalculates base health/power
  from its class curve, power type, spells, talent points and specialization rank, re-validates
  its equipment, then recalculates derived stats.
- Talent points are automatic: `max(0, level - 9)`. Specialization rank is `min(3, level / 10)`.
  Manual talent trees are deferred; the fields exist in the save so a later UI does not need a
  format change.
- The four sample companions have class-legal starting kits (vest/shield/sword, robe, robe,
  vest/dagger) so gear is visible from the first fight.

See `OFFLINE_COMPANION_PROGRESS.md` for the class tables and spell schedule.

## 5. Loot economy

Creature loot is generated exactly once, when the creature dies, from a seeded RNG. A rate
multiplier applies only to ordinary equipment with `0 < chance < 10000`. Quest items, materials,
consumables and guaranteed (10000) entries are untouched. A successful roll yields one item; the
same table entry is never rolled twice for the same corpse.

Modes (`LootSettings::mode`):

- `0 Manual` - companions never take loot; the player loots normally.
- `1 Smart Auto` (default) - quest items/materials/consumables and rare-or-better gear go to the
  player; ordinary equipment goes to the best companion upgrade.
- `2 Autonomous` - companions may also claim rare gear when `allowRare` is on.

Rare/epic items are protected by default. The player-configured knobs are `/p loot rate`,
`/p loot mode` and `/p loot rare on|off`, persisted in the save.

Full rules, scoring and examples: `OFFLINE_LOOT_RULES.md`.

## 6. Group commands and TinyChat

`/p` commands (also accepted with `!` or `@` prefixes):

```
follow  stay  assist|attack  passive  defensive  aggressive
focus <name>  tank <name>  hold dps  release|burn  regroup  prepare
heal me  moon
```

Companion management:

```
/p items                      your bag slots (their numbers are used by give/equip)
/p stats|gear|bag <name>      inspect derived stats, equipment, bag
/p give <bag slot> <name>     move an item from your bags to a companion
/p take <name> <bag slot>     move an item from a companion to you
/p equip <name> <bag slot>    equip from that companion's bag
/p unequip <name> <slot 0-18>
/p auto <name> on|off|toggle  auto-equip upgrades
/p role <name> tank|healer|dps|caster|next
/p mode <name> follow|stay|retreat
```

Every command answers with a short acknowledgement from the addressed companion and posts the
result to party chat. TinyChat is phrase-table based: deterministic selection from the seeded
RNG, per-companion and group cooldowns, deduplication of the last line, and no authority over
game state. It only reacts to events (low mana, rare loot, an upgrade, a death, a wipe, a level).

In offline mode, Social > Group shows the four companions plus five buttons (Stats, Gear, Bag,
Auto, Role) that post the same commands; answers appear in the Chat tab.

## 7. Quest and vendor vertical slice

The sample pack contains one kill quest (Kobold Camp Cleanup, 5 Kobold Vermin, 250 XP, 100
copper, 3 Linen Cloth) and a provisioner with all quality >= 2 equipment in stock.

Implemented packets:

- quest giver status/list/details/accept/complete/request-reward/choose-reward;
- quest log via `PLAYER_QUEST_LOG_1_1 + 3 * slot` update fields, plus
  `SMSG_QUEST_QUERY_RESPONSE` for titles/objectives;
- `SMSG_QUESTUPDATE_ADD_KILL` / `_COMPLETE`;
- vendor `SMSG_LIST_INVENTORY`, buy and sell with real money and bag space.

Turn-in awards XP/money/items through the same `World` API as combat loot, then clears the log
slot. The PC acceptance test drives the loop through `GameSession::interact`, `chooseQuest`,
`acceptQuest`, `continueQuest`, `completeQuest`, `buyItem` and `sellItem`, i.e. the real client
packets.

Full Vanilla quest coverage (chains, prerequisites, item objectives, timed quests, gossip
trees) and vendors with per-NPC inventories are deferred; the sample uses "all equipment" stock.

## 8. Save format v2 and migration

`offline_save.cpp` writes version 2. New payload fields after the v1 profile data:

- `baseMaxHp`, `baseMaxPower`, `talentPoints`, `specRank`, `lootMode`, `autoEquip`, `allowRare`;
- `equipIds[19]` and `bagIds[16]` per profile;
- loot settings, `nextItemId` and the item registry.

Loading:

- version 1 is read with the old layout; every equipped entry and every bag entry becomes one
  `ItemInstance` (stable ids from 1), then profiles are migrated, dropped equipment is validated,
  companion levels synchronized and the next save is written as v2;
- version 2 restores the registry first, rebuilds profile ids, seeds only missing starting gear,
  synchronizes levels and recalcs stats;
- the journaled `.tmp` -> final rename and `.bak` fallback are unchanged; checksum/short reads
  still fall back to `.bak`, then quarantine behaviour is preserved.

The PC test builds a byte-exact version-1 save, loads it, checks the character and items survive,
saves as v2 and reloads.

## 9. Data pack v2

`kWorldDataVersion = 2`. New v2 sections add item class/subclass/level/slot/armour/weapon damage,
class mask, skill requirement, uniqueness, bind type, block, five stat lines, spell power and
crit, plus a loot `category` byte per entry. v1 packs still load with defaults (no restrictions,
category 0). The sample pack is 4,583 bytes with 12 items, 5 creatures, 11 spawns and 1 quest;
both compressed and uncompressed forms validate with 0 errors.

## 10. Determinism and performance constraints

- One seeded RNG (`World::rng_`) drives loot, crits, chat variants and AI decisions. Replaying
  the same seed and inputs produces the same rolls.
- No allocations in the 20 Hz step beyond the existing pools; the item registry is fixed-size.
- The new packet handlers use bounded writers and the existing update builder.
- Hardware frame times must come from the device. PC numbers are in the P6 test report and are
  not presented as 3DS performance.

## 11. Movement and animation sync

The 3DS login gives the offline session a ground query built on `streamerFloorHeight`, so
companion and creature Z follows the same terrain/WMO floors as the player (previously they kept
the spawn height and walked on air). Each server spline also samples the ground at its endpoint.

The spline duration is derived from the real interval between movement packets. A fixed 450 ms
path re-sent every 400 ms made the client cover about 12 % more ground than the server; the path
now ends exactly when the next one replaces it.

Combat visuals are state-driven: every update compares each non-self unit's victim with what the
client was last told. On a change it sends `UNIT_FLAG_IN_COMBAT` (combat stance, weapon drawn) and
`SMSG_ATTACKSTART`/`SMSG_ATTACKSTOP`. Creatures that aggro or evade inside the AI, and companions
that start or stop assisting, therefore animate as fighting instead of walking/idling.

## 12. Deliberate gaps

Not implemented in P6: full quest chains/gossip trees, per-vendor inventories and restock,
trainers, professions, dungeons, battlegrounds, mail/auction/trade in offline, manual talent
trees, item enchant/set effects, durability loss, ranged auto-shot, and independent companion
XP. Online mode never enters any of the P6 code paths except the new `GameSession::offline()`
accessor (false when a real socket is attached).
