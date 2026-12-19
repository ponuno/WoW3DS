# World loading audit (offline mode)

This audit covers the current offline world-data path on the PC and New Nintendo 3DS. It is the
baseline for the streaming redesign described in `WORLD_STREAMING_DESIGN.md`.

## 1. Current call graph

```
login.cpp
  loadWorldData(paths.worldPack, offlineData_, err)      // whole file -> Bytes
    loadWorldData -> fopen/fseek/fread -> loadWorldDataBuffer
      parse header + section table
      for every section: zlibInflate (if codec 1) -> Bin reader -> std::vector
  offlineSession_.setup(&offlineData_, savePath, profileKey)
    world_.setData(data)
    open() -> world_.reset(...)
      for first kMaxEntities-5 spawns: spawnCreature(...)
```

Relevant files:

| File | Responsibility |
|---|---|
| `net/offline/offline_data.cpp` | `.w3do` file/section parser, all global arrays, built-in sample |
| `net/offline/offline_core.hpp` | `WorldData`, `Spawn`, `Entity`, `World` declaration |
| `net/offline/offline_world.cpp` | spawn creation, simulation, loot, quests, respawn |
| `net/offline/offline_server.cpp` | packet layer; `setup()` receives `const WorldData*` |
| `net/offline/offline_save.cpp` | profile save v3: player, bots, inventory, quest log |
| `proto3ds/source/login.cpp` | chooses the profile pack and calls `loadWorldData` |
| `proto3ds/source/streamer.cpp` | independent `.w3dp` asset streamer (terrain/models/textures) |
| `tools/offline_data/export_offline_data.py` | PC exporter for `.w3do` |
| `net/tools/w3doffline.cpp` | PC tool for checks, fights, training data |

## 2. Measured input sizes

Current SQL stage (all maps, all rows, exporter subset):

| Profile | Full world SQL | Exporter subset `.sql` |
|---|---:|---:|
| Vanilla 1.12.1 | 42,211,054 B | 22,113,376 B |
| Turtle 1.18.1 | 143,378,604 B | 39,296,226 B |

Current loadable Elwynn test packs (one tile, v2):

| Pack | File | Sections | Notes |
|---|---:|---:|---|
| `build/offline/vanilla_elwynn3.w3do` | 29,517 B | 10 | 33 creatures, 288 spawns, 73 items, 17 quests |
| `build/offline/turtle_elwynn.w3do` | 48,317 B | 10 | 38 creatures, 291 spawns, 186 items, 21 quests |

Section sizes for the Vanilla test pack:

```
META 87, INFO 43, CREA 3147, SPWN 7204, LOOT 1142, ITEM 9681,
SPEL 1105, QUES 6395, BOTS 505, HOST 36
```

A full world pack is an order of magnitude larger because the current exporter writes every
creature template, every loot row, every item and every quest into one file.

## 3. Hard limits in the current code

| Limit | Value | Location | Consequence |
|---|---:|---|---|
| Pack file size | 64 MiB | `kWorldDataMaxBytes` | full Turtle/global catalogs can approach it |
| Sections | 64 | `kMaxSections` | cannot use one section per region |
| Creature templates | 4,096 | `kMaxCreatures` | Vanilla 9,114 / Turtle 14,343 exceed it |
| Spawns | 16,384 | `kMaxSpawns` | Vanilla 63,120 / Turtle 88,805 exceed it |
| Loot tables | 4,096 | `kMaxLootTables` | Vanilla 4,399 / Turtle 5,368 exceed it |
| Items | 8,192 | `kMaxItems` | Vanilla 14,879 / Turtle 26,544 exceed it |
| Quests | 2,048 | `kMaxQuests` | Vanilla 4,243 / Turtle 6,708 exceed it |
| Entity pool | 56 | `kMaxEntities` | 51 creatures; `reset()` takes the first 51 in file order |
| Runtime item instances | 384 | `kMaxItemInstances` | deliberate economy bound |
| Loader second hard cap | 4,096 | `offline_data.cpp:293` | unrelated string/section guard |

The limits are not independent: the file-size cap and the vector caps fail *before* the entity
pool is reached. The current tile-scoped exporter avoids them by shrinking the world to one
rectangle; that is why the Northshire test pack loads but only a fraction of its spawns appear.

## 4. Spawn ordering problem

`World::reset()`:

```cpp
int idx = 0;
for (const Spawn& s : data_->spawns) {
    if (idx >= kMaxEntities - 5) break;
    spawnCreature(s, nowMs, idx++);
}
```

The file order comes from the SQL dump, roughly the `creature.guid` order. It is unrelated to
the player's position or quest importance. For the current Vanilla Northshire tile:

- 288 spawns in the packet;
- 51 instantiated;
- 34 mobs / 17 NPCs;
- 21 Young Wolf, 3 Timber Wolf, 3 Rabbit, 5 Northshire Guard, 1 Kobold Laborer, 1 horse;
- Defias Thug, Kobold Vermin and Kobold Worker are in the pack but not in the active 51.

Result: only 2 of 15 active-set quests can be completed (Skirmish at Echo Ridge, Wolves Across the
Border). This is not a data problem; it is the static spawn cut-off.

## 5. Memory shape

`WorldData` stores all parsed records in `std::vector`:

- `creatures`: one `CreatureTemplate` with two `std::string`s and a 4-spell array;
- `spawns`: 28 B per `Spawn` (no stable spawn id today);
- `loot`: one `LootTable` per loot id, each with a `std::vector<LootItem>`; Turtle has 427,661
  loot rows;
- `items`: `ItemTemplate` with two strings;
- `quests`: `QuestDef` with strings;
- `spells`, `hostility`, four `BotTemplate`.

The file is read into `Bytes buf` first and then parsed into these vectors, so the peak is
`file bytes + parsed vectors + decompression scratch`. There is no region cache or eviction.

`Entity` is a large fixed struct (spells, auras, threat, cooldowns, loot slots), and the pool is
56 entries, so active entities are not the dominant memory cost; catalogs and the whole-file
buffer are.

## 6. Existing asset streamer

`proto3ds/source/streamer.cpp` is a separate, mature asynchronous streamer for `.w3dp` assets:

- main thread decides and allocates; IO worker on core 2 reads;
- `PackIndex` with sorted entries and `find(type, id)`;
- terrain tile pool, texture/model caches, deferred frees, memory-pressure shrink;
- world data packs are **not** touched by this system.

The world-data redesign must not change `.w3dp`, `PackIndex`, tile pool, texture VRAM handling or
the converter. A separate region reader is safer and measurable on PC.

## 7. Existing zone information

The converter already writes `sound/areas_<map>.bin` from ADT MCNK area ids, and
`proto3ds/source/main.cpp` already computes the current zone parent via
`snd::MusicTable::areaAt` + `glue.txt` `AreaTable` parents. This gives real client-side zone
identity without inventing rectangular SQL zones. World streaming can use the same area grid for
zone transitions and only needs a per-region fallback `zoneId` for server-side state.

## 8. What must change

1. Stop reading the whole pack in `loadWorldData`.
2. Keep global catalogs resident, but move spawns into indexed region blocks.
3. Replace the first-51 cut-off with distance-driven activation/deactivation.
4. Persist per-spawn runtime state when a region is evicted.
5. Add a region index and a region cache with measured byte/time budgets.
6. Keep v1/v2 packs readable and keep the built-in sample and `.w3dp` streamer untouched.
7. Preserve `OfflineSession`, PartyBots, W3NN, GRU and the save/profile contract.
