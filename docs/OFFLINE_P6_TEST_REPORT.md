# Offline P6 test report

Date: 2026-11-17. Host: Windows, MSYS2 UCRT64 g++ (C++20), Python 3.13. Device build:
devkitARM via devkitPro. All results below were produced from the current working tree.

## 1. What was run

```
bash net/tests/run_offline.sh
```

The driver performs, in order:

1. builds `offline_test` and `w3doffline` with `-Wall -Wextra`;
2. exports and validates the sample `.w3do` both uncompressed and compressed;
3. checks the data and runs the M3 local fight;
4. generates the teacher dataset and trains the INT8 policy (golden vectors included);
5. runs the end-to-end offline session (`OfflineSession` -> `WorldClient::packetSink` ->
   `GameSession`, i.e. the same parsers as the 3DS);
6. runs the Phase 7 held-out benchmark.

Final result:

```
M3 LOCAL COMBAT: PASS
OFFLINE CORE: 164 checks, 0 failed -> PASS
golden vectors: 28, mismatches 0
OFFLINE TESTS PASSED
```

The sample pack validates with 0 errors / 0 warnings:

```
northshire.w3do        4,583 bytes  (v2, 12 items, 5 creatures, 11 spawns, 1 quest)
northshire.w3do (zlib) 1,976 bytes  (from the same generator)
```

## 2. Check coverage (164 checks)

### Data and client login (unchanged + v2)

- built-in sample validates; 5 creatures, 11 spawns, >= 10 spells, tank/healer roles;
- corrupt/truncated packs are refused with an explanation;
- the exporter pack loads into the same model, creature/spawn/spell counts match, the wolf
  template and the healer companion match, referential integrity is clean;
- offline start, map, self object, health/race fields, party list (4 members, we lead), 5 player
  objects, nearby creatures, spell book, action bar, inventory and the Worn Shortsword;
- creature/player name queries answered.

### Existing gameplay regressions

- character creation, duplicate names, deletion and roster order;
- one complete fight: target, auto-attack, death, corpse health, kill counter, XP, survival;
- loot window, money, item storage, corpse emptied;
- four bots following, assisting, and winning a deterministic multi-enemy encounter;
- save/load/backup recovery and the neural policy fallback;
- movement splines, cast failures, ghost/corpse reclaim, party stats and chat;
- proximity aggro: a hostile creature placed 6 yd away acquires a victim and deals damage
  without the player attacking first (this also covers the client's combat state packets);
- spline pacing: a moving companion sends movement, and stops sending once it arrives.

### P6.1 progression

- player level 1 -> 3 -> 4;
- all four companions reach the same level;
- tank max health recalculates;
- mage and rogue spell counts grow at level 4 (Fire Blast, Kick);
- save/reload keeps the player level and every companion level.

### P6.2 items, equipment, transfers

- bracers added to the tank's bag, equipped from the bag;
- armor and max health increase; the display cache matches;
- a warrior-only shield cannot be equipped by the priest (class mask);
- a dagger moves player -> rogue, the old owner's slot is cleared, the instance has one owner;
- the rogue equips it and weapon damage reaches combat;
- save/reload preserves the instance id, owner and equipped flag;
- equipping into an occupied slot displaces the old item into the bag (no two items in one slot).

### P6.3 loot economy

- a custom table with ordinary equipment (50 %), guaranteed material and quest item;
- 600 rolls at 1x and 3x: guaranteed material/quest drops stay 600/600;
- equipment count is > 200 at 1x and more than double at 3x;
- a protected quality-3 item is claimed exactly once and owned by the player;
- transferring it companion -> player -> companion leaves exactly one registry copy.

### P6.5 / P6.7 commands and management

- `/p loot rate 200` and `/p loot mode autonomous` change the live settings;
- `/p gear Brom` answers in chat with the tank's gear;
- `/p passive` / `/p aggressive` change behavior; `/p hold dps` / `/p release` toggle DPS;
- `/p auto <name> toggle` and `/p role <name> next` are covered by the command layer and the UI
  path uses exactly these strings.

### P6.I complete Northshire loop

Driven through the real client entry points, not by poking server state:

1. right-click Marshal McBride -> quest list;
2. choose the quest -> details (id 7);
3. accept -> the client's quest log shows it (update fields + query response);
4. five Kobold Vermin kills through `World::applyDamage` -> kill counters and
   `SMSG_QUESTUPDATE_ADD_KILL`;
5. the client sees `complete`;
6. quest list -> request items (completable) -> offer reward -> choose reward;
7. XP/money/reward item awarded, quest leaves the log, `questsCompleted` increments;
8. right-click the quartermaster -> inventory; buy the first item (bag count +1, exact copper
   deducted, update fields delivered); sell a bag item (copper returned).

### P6.J save v1 migration

- a byte-exact version-1 save is written by the test (4 roster slots, 4 companions, equipment
  and bag entries);
- it loads, keeps `Oldhero`, creates one instance per old equipped/bagged entry, and sets
  `equipIds` for the old main hand/shirt;
- the character enters the world, companion levels synchronize;
- saving writes version 2; reloading keeps version 2 and all item instances.

## 3. Neural policy and benchmark

- teacher dataset: 17,292 samples from 60 episodes (60 wins, 0 wipes);
- INT8 validation accuracy 99.9 %, 28 golden vectors, 0 mismatches;
- Phase 7, 20 held-out episodes per controller: utility AI 20/20 wins, MLP 20/20 wins;
- decision cost ~0.29 us/decision on the host.

These are host numbers. No P6 frame-time claim is made for the 3DS until it is measured on the
device.

## 4. 3DS build

```
cd proto3ds && make -j8     -> exit 0
w3dproto.3dsx  10,125,540 bytes
w3dproto.cia    9,114,560 bytes
```

Deployed (H: was not mounted at test time):

- Azahar virtual SD: `%APPDATA%\Azahar\sdmc\3ds\w3dproto\w3dproto.3dsx` and
  `offline_sample.w3do`;
- staged CIA: `build/offline/w3dproto-offline-2026-11-17.cia`.

## 5. Known gaps / not covered by automated tests

- no automated emulator/hardware run in this pass; Azahar launch and frame pacing are manual;
- the Social-tab companion buttons are compiled into the 3DS build but are not driven by the PC
  test binary (the commands they send are tested);
- full gossip trees, trainers, professions, dungeons and per-vendor inventories are deferred;
- manual talent trees are deferred (the fields persist);
- item enchant/set bonuses, durability loss and ranged auto-shot are out of scope.

## 6. Reproduce

```
# host tests
export PATH=/c/msys64/ucrt64/bin:$PATH
bash net/tests/run_offline.sh

# device
"C:/devkitPro/msys2/usr/bin/bash.exe" -lc "cd /c/.../proto3ds && make -j8"
```

Expected: `OFFLINE TESTS PASSED`, `OFFLINE CORE: 164 checks, 0 failed`.

