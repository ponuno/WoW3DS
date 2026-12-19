# Streaming world architecture (offline WoW3DS)

Status: implemented in the isolated `world-streaming` worktree/branch (commits `04c580f`..`456a8f5`).
Cross-map `.w3dp` switching now works through `ATRP` + `SMSG_TRANSFER_PENDING`/`SMSG_NEW_WORLD`; each
destination map still needs its converted `mapN.w3dp` asset pack.

## 1. Goals and non-goals

Goals:

- the entire SQL world can live on the SD card;
- RAM holds only global catalogs, a bounded region cache and active entities;
- spawns activate/deactivate by player distance, with stable GUIDs and preserved kill/loot state;
- zone transitions update zone id, spawn set, NPCs and available quests;
- all limits are measured, not guessed.

Non-goals in this stage:

- loading every map at once;
- replacing the existing `.w3dp` terrain/model streamer;
- changing combat, PartyBots, W3NN or GRU behaviour;
- converting gameobjects, vmaps or full spell data.

## 2. W3DO v3 container

The header stays `"W3DO"`, `u16 version = 3`, `u16 flags`, `u32 sectionCount`, followed by the same
16-byte section entries `(tag, offset, size, codec)`.

### ATRP - area-trigger teleports (v3)

```
u32 count
per trigger:
  u32 id
  u32 targetMap
  f32 x, y, z, o
  u16 requiredLevel
  u16 pad
  u32 requiredItem, requiredItem2, requiredQuestDone
```

The client already detects the trigger volume from `areatriggers.txt` and sends
`CMSG_AREATRIGGER`. The offline server looks the id up in `ATRP` and answers with
`SMSG_TRANSFER_PENDING` + `SMSG_NEW_WORLD`; the client's existing `ensureMap()` swaps the
`mapN.w3dp` asset pack. One all-maps `.w3do` therefore carries the global catalogs and every map's
region blocks, while the asset packs remain per map.

### Global sections (loaded once)

| Tag | Content |
|---|---|
| `META` | profile/core/revision identity, unchanged |
| `INFO` | map id, initial spawn point, display name |
| `CREA` | all creature templates |
| `ITEM` | all item templates |
| `LOOT` | all loot tables |
| `SPEL` | supported spell subset |
| `QUES` | all quests |
| `BOTS` | four PartyBot templates |
| `HOST` | hostility pairs |
| `RIDX` | region index (new) |
| `SPWN` | region block container, **never read whole** (new) |

`RIDX` body:

```
u32 indexVersion = 2
u32 regionTiles          // tiles per region edge, e.g. 2
u32 startMapId
u32 regionCount
per region:
  u32 id                 // mapId * 65536 + rx * 256 + ry
  u32 mapId
  u32 zoneId             // 0 = unknown; runtime keeps the previous zone
  u16 tileX0, tileY0, tileX1, tileY1
  f32 minX, minY, maxX, maxY
  u32 spawnCount
  u32 bodyOffset         // relative to the SPWN body
  u32 bodySize           // compressed bytes
  u8  codec              // 0 raw, 1 zlib
  u8  reserved[3]
```

`SPWN` body is a concatenation of independent region blocks, each either raw or zlib:

```
u32 count
per spawn (32 B):
  u32 guid               // stable creature.guid from SQL
  u32 entry
  f32 x, y, z, o
  u32 respawnMs
  u16 elite
  u16 pad
```

The section table stays small (one `SPWN` section), so the 64-section limit is not a problem and
regions are read by seeking to `SPWN.offset + bodyOffset`.

### v1/v2 compatibility

- v1/v2 files keep the existing path: whole-file read, `SPWN` is a plain spawn list, `WorldData.spawns`
  is populated.
- v3 files set `WorldData.streamed = true` and leave `WorldData.spawns` empty; `WorldData.pack`
  owns the open file and region cache.
- The built-in sample remains v2 in memory.
- A missing `RIDX` in a v3 pack is a hard error.

## 3. Exporter

`export_offline_data.py` gains:

```
--pack-version 2|3          (default 3 for --sql, 2 for --sample)
--region-tiles N            (default 2; 64x64 tiles / N)
--zone-map FILE             (optional JSON overrides "rx,ry" -> zoneId)
```

For v3:

1. Build the global catalogs exactly as today (all templates/items/loot/quests).
2. Group spawns by region: `tileX = floor(32 - y/533.3333)`, `tileY = floor(32 - x/533.3333)`,
   `rx = tileX / N`, `ry = tileY / N`.
3. Assign each region a `zoneId`:
   - count `quest_template.ZoneOrSort` of quests given by creatures spawning in the region;
   - choose the most frequent positive zone id;
   - fall back to `0`, or to `--zone-map`.
4. Write region blocks into `SPWN`, `RIDX` last (offsets are known).
5. Keep `--tiles` working as a filter for test packs; it then produces a small v3 pack.

No data is dropped for v3 except rows that are already skipped/reported (reference loot, missing
items, etc.).

## 4. Runtime ownership

```
OfflineSession
  const WorldData* data_           // globals + region index
  World world_                     // active entities
       data_->pack (shared_ptr)    // file handle + region cache
```

`WorldData` gains:

```cpp
bool streamed = false;
std::vector<RegionInfo> regions;
uint32_t regionTiles = 0;
std::shared_ptr<WorldPack> pack;
size_t memoryBytes() const;
```

`WorldPack` (new `net/offline/offline_stream.*`):

```cpp
bool open(const char* path, WorldData& out, std::string& err);
const RegionInfo* regionAt(int rx, int ry) const;
bool ensureAround(float x, float y, int radiusRegions, std::string& err);
const std::vector<Spawn>& residentSpawns() const;
bool loadRegion(uint32_t id, std::string& err);
void evictFar(float x, float y, float maxDistance);
Stats stats() const;   // bytes read, read us, load us, cache bytes, loads/evictions
```

Cache policy:

- default radius 1 region (3x3 around the player), max 9 resident regions;
- region blocks are independent; eviction is LRU + distance;
- total resident spawns capped by a measured byte budget, not an arbitrary world limit.

The world pack is held by `shared_ptr` inside `WorldData`, so `OfflineSession::setup(const
WorldData*)` and existing callers do not change.

## 5. Dynamic entity manager

`World` changes:

- `Spawn` gains `uint32_t guid`.
- `World::reset` for `streamed` packs:
  1. `pack->ensureAround(spawnX, spawnY, 1)`;
  2. collect resident spawns;
  3. activate nearest spawns up to `kMaxEntities - 5`;
  4. set the zone from the region containing the spawn point.
- Each `World::step` (throttled to 250 ms or 32 yd of movement):
  1. ensure the region ring around the player;
  2. compute desired spawns within `activateRadius` (300 yd);
  3. activate missing ones, nearest first;
  4. deactivate entities beyond `deactivateRadius` (420 yd), never the player/bots;
  5. if the pool is full, replace the farthest idle creature only when a nearer one is waiting.
- Entity GUID is the stable spawn GUID. The old synthesized GUID remains for v2/legacy packs.

State preservation:

- a fixed-size open-addressing table (4,096 entries) keyed by spawn GUID;
- stores `dead`, `respawnAtMs`, `looted`, money and up to four loot slots;
- written on deactivation, restored on activation;
- entries are dropped once a respawn time has passed and the corpse is looted;
- no heap allocation in the combat loop.

The 56-entity pool is kept for this stage so its cost is measured. It is a tuning parameter, not a
world-size limit: the world can be millions of spawns because only nearby regions are resident.

## 6. Zone transitions

- Region index carries a `zoneId`; `World` updates `zoneId_` when the player's region changes.
- `World::zoneId()` is used by `OfflineSession` for save/party/world state instead of the static
  `WorldData::zoneId`.
- `SimEvent::ZoneChanged` is emitted once per change; the packet layer may ignore it or send the
  1.12 world-state update later.
- NPCs and quest givers come from active entities, so quest availability changes automatically when
  a region streams in/out.
- The client's exact zone banner already uses `areas_<map>.bin`; the pack's zone id is the
  server-side fallback and save identity.
- Cross-map transitions are driven by `areatrigger_teleport` (`ATRP`): the server answers
  `CMSG_AREATRIGGER` with `SMSG_TRANSFER_PENDING` + `SMSG_NEW_WORLD`, and the client swaps
  `mapN.w3dp` through the existing `ensureMap()` path. The world pack can hold all maps
  (`--all-maps`), so the global catalogs are not reloaded.
- The server enforces `requiredLevel`, `requiredItem`, `requiredItem2` and `requiredQuestDone`.
  Completed quests are persisted in the optional trailing block of the v3 save. Turtle's
  `required_condition` / `required_phase` are not imported yet.
- The client needs a converted `mapN.w3dp` for every destination map; this is an asset-pack
  requirement, not a world-data limitation.

## 7. Memory and measurement

Measured counters:

`WorldData::memoryBytes()`:

- sizes/capacities of creature, item, loot, spell, quest, hostility vectors;
- region index;
- resident region spawn cache;
- strings (approximate capacity).

`WorldPack::Stats`:

- global bytes read, index bytes, resident region count;
- region bytes resident, spawns resident;
- SD read bytes, total/average/max read time;
- region load/evict counts.

`World::StreamStats`:

- active creatures, activations, deactivations, state entries;
- streaming updates, last/max update time;
- peak resident spawns and cache bytes.

Tools:

- `w3doffline --stream-walk PACK [steps]` loads a v3 pack and walks through region centres,
  printing the counters above;
- 3DS: `offlineTrace` and the existing report include heap/linear free and the same counters on
  world entry/exit.

No limit is raised until the measurements are recorded in `docs/WORLD_STREAMING_MEASUREMENTS.md`.

## 8. Compatibility contract

- v1/v2 packs and the built-in sample continue to load unchanged.
- `OfflineSession::setup`, packet flow, save v3, PartyBots, W3NN and GRU APIs stay unchanged.
- `.w3dp` and `proto3ds/source/streamer.cpp` are not modified.
- Export remains deterministic and keeps the SQL reports.
- Reference loot and other missing data remain reported, not invented.

## 9. Implementation commits

1. Audit + design + v3 format spec.
2. Exporter v3: region grouping, `RIDX`, `SPWN` blocks, zone fallback, tests.
3. Loader/WorldPack: v3 open, index, region read, cache, stats, PC tests.
4. Dynamic entity manager: distance activation, stable GUIDs, state preservation, tests.
5. Zone transitions and save/zone wiring, plus compatibility tests.
6. Measurements + docs + final regression run.
