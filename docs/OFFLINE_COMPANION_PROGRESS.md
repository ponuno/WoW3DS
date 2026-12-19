# Offline companion progression (P6)

Companions are full party members: they level with the player, own items, cast class spells,
accept commands, answer in chat and persist everything. This document describes the rules that
`net/offline/offline_items.cpp`, `offline_world.cpp` and `offline_bots.cpp` implement.

## 1. Level synchronisation

- The player is the only source of XP.
- Whenever the player's level changes, `World::syncCompanionLevels` runs for all four companions:

```
companion.level = player.level
companion.xp = 0
base HP / power = class curve(level)
powerType = class curve power type
talentPoints = max(0, level - 9)
specRank = min(3, level / 10)
spells = class spell list filtered by level and by the pack
```

- The companion's current health/power keeps its percentage across the recalculation (a dead
  companion is revived to full when the level sync happens).
- Equipment is re-validated after the level and class data change. An item whose level/class/
  proficiency requirement no longer holds is unequipped into a bag slot; if no slot is free it
  is reported and stops contributing.
- The player's own equipment is recalculated with the same rules.

The sample starts everyone at level 10 (the four bot templates), and the player's first level-up
synchronizes them from that point. The PC test levels the player from 1 to 4 and checks health,
spell counts and the saved levels.

## 2. Base pools

`basePools` is calibrated so the existing level-10 templates keep their original health/power:

| Class | Base HP | Base power | Power type |
| --- | --- | --- | --- |
| Warrior | `50 + 27 * level` | 100 | rage |
| Rogue | `30 + 20 * level` | 100 | energy |
| Priest | `30 + 21 * level` | `80 + 18 * level` | mana |
| Mage | `20 + 18 * level` | `100 + 20 * level` | mana |
| Hunter (future) | `40 + 22 * level` | `100 + 18 * level` | mana |
| Default | 60 | 100 | mana |

Stamina from equipment is added on top (`+6 max health` per point, `+10` power per intellect for
mana users). Armour, attack power, crit, block, weapon damage and spell power are derived from
the equipped instances, not from the template.

## 3. Spells

Class kits are level-gated and filtered against the world pack (a spell missing from the pack is
skipped):

| Class | Spells (unlock level) |
| --- | --- |
| Warrior | Attack (1), Heroic Strike (1), Battle Shout (1), Taunt (1) |
| Priest | Heal (1), Lesser Heal (1), Power Word: Fortitude (1), Resurrection (1) |
| Mage | Fireball (1), Frostbolt (1), Fire Blast (4) |
| Rogue | Attack (1), Sinister Strike (1), Eviscerate (1), Kick (4) |

The healer keeps at least one direct heal if the pack has one. On level 4 the mage and the rogue
gain their interrupt/nuke, which the P6 test checks (`spellCount` 3 and 4).

## 4. Talents and specialization

Manual talent trees are deferred. P6 stores `talentPoints` and `specRank` in the profile and
save so a future UI can spend them without a format migration. Today they are automatic and
cosmetic-adjacent: `level - 9` points and `min(3, level / 10)` spec rank. They do not silently
change combat formulas; equipment and class data do.

## 5. Equipment and derived stats

- 19 equipment slots and 16 bag slots per companion, with the same validation as the player.
- Starting kits are class-legal: warrior sword + leather vest + shield; priest/mage robe; rogue
  dagger + leather vest.
- Auto-equip is per companion (`/p auto <name> on|off|toggle`). Loot distribution uses the
  upgrade margin (docs/OFFLINE_LOOT_RULES.md) and equips only at margin >= 10 %.
- `recalcStats` recomputes armor, AP, crit, block, weapon damage/delay, spell power, max
  health/power and clamps current values. Combat reads these fields, so gear is never cosmetic.
- `/p stats <name>` prints level, health, power, attack power, armor and crit; `/p gear` and
  `/p bag` list the item names by slot.

## 6. Behaviour and commands

Companions run the deterministic Party Director at 5 Hz decisions, with movement on server
splines (no client heartbeat), formation slots and a dead zone to avoid jitter.

Commands (`/p ...`):

| Command | Effect |
| --- | --- |
| `follow` | All companions follow the player. |
| `stay` | All hold position, no target acquisition. |
| `assist` / `attack` | Assist the player's target. |
| `passive` | Never acquire a target; stay with the group. |
| `defensive` | Engage only what the player or the tank already fights. |
| `aggressive` | Acquire nearby hostiles on their own. |
| `focus <name>` / `tank <name>` | Focus a creature by name (tank restricts to the tank). |
| `hold dps` | Melee DPS and casters stop attacking; tank/healer continue. |
| `release` / `burn` | Clear hold-DPS. |
| `regroup` | Follow + clear targets/focus/recovery. |
| `prepare` | Assist + clear focus/hold-DPS before a pull. |
| `heal me` | Healer focuses the player. |

Priorities in the tick: dead -> passive/hold -> follow/stay -> tank threat pickup -> healer
emergency -> assist/focus -> defensive/aggressive acquisition. Every command is acknowledged by
a short TinyChat line.

## 7. TinyChat

- Phrase tables per intent (ack follow/stay/assist/retreat/focus/prepare/hold, low mana, an
  upgrade, rare loot, healer attacked, player low, bot death, wipe, ready, threat, level).
- Deterministic variant choice from the world RNG.
- Per-companion cooldown (6 s), group cooldown (2.5 s) and a 20 s duplicate filter.
- Generated text is never read back by the simulation: it cannot grant items, change targets or
  affect combat.
- Events that trigger chat are already in the simulation (mana threshold, equip, rare loot,
  damage taken by the healer, player health, death, wipe, level-up).

## 8. Persistence

The save stores for every companion: level, XP fields, hp/power and base pools, class/role,
`equipIds`/`bagIds`, display cache, spells, talent fields, auto-equip flag, role and loot
preferences. The item registry itself is saved once for the whole world, so companion gear is
restored with the same ids and ownership as the player's.

The v1 migrator creates one instance per old equipped/bagged entry, assigns stable ids and
rebuilds both id arrays. A v1 character therefore keeps its old gear and gains the P6 systems
without a wipe.

## 9. UI

In offline sessions, Social > Group lists the four companions. Selecting one exposes five
buttons:

- **Stats** - `/p stats <name>`
- **Gear** - `/p gear <name>`
- **Bag** - `/p bag <name>`
- **Auto** - `/p auto <name> toggle`
- **Role** - `/p role <name> next`

The answers are ordinary party chat lines, so the same commands work with the keyboard and the
chat tab. A richer drag-and-drop companion inventory is deferred; give/take/equip/unequip are
available as text commands today.
