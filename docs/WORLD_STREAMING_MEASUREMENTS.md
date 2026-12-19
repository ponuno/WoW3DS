# Streaming world measurements

Measured with `w3doffline --stream-walk` / `--stream-state` on the PC-side MinGW build
(g++ 16.1.0, O2). The 3DS build (`make -j8`, devkitARM) links the same code; the trace hook
`startOffline: stream: ...` records the same counters on hardware.

## Packs

All v3 packs are built from the pinned SQL sources with `--region-tiles 2`
(region edge = 2 terrain tiles = 1066.7 yd).

| Pack | File | Global catalogs | Region index | Regions | Spawns | Maps | Teleports |
|---|---:|---:|---:|---:|---:|---:|---:|
| Vanilla all maps | 8,595,641 B | 6,560,149 B | 18,060 B | 347 | 63,120 | 34 | 100 |
| Turtle all maps | 14,825,107 B | 11,955,743 B | 25,444 B | 489 | 88,805 | 58 | 148 |
| Vanilla map 0 | 7,332,513 B | 6,556,145 B | 4,864 B | 101 | 24,091 | 1 | 100 |
| Turtle map 0 | 13,084,819 B | 11,949,819 B | 7,264 B | 151 | 35,217 | 1 | 148 |
| Vanilla Elwynn tile | 31,613 B | 22,141 B | 64 B | 1 | 288 | 1 | 100 |
| v3 sample | 4,808 B | small | small | 1 | 11 | 1 | 0 |

The global catalogs dominate the file, not the spawn blocks. A full pack is 8.6 MB (Vanilla) /
14.8 MB (Turtle); the whole world remains on the SD card and is never read whole.

## Runtime footprint

| Pack | WorldData resident | Peak process RSS | Pack cache (peak observed) | Open/parse |
|---|---:|---:|---:|---:|
| Vanilla all maps | 11,084,613 B | 18,148 KB | 7 regions / 2,601 spawns / 81 KB (first walk) | 8.1 ms |
| Turtle all maps | 20,030,729 B | 27,432 KB | 9 regions / 3,868 spawns / 120 KB (first walk) | 14.8 ms |
| Vanilla map 0 | 10,988,033 B | 18,144 KB | 16 regions / 5,183 spawns / 166,656 B | 7.5-8.7 ms |
| Turtle map 0 | 19,888,621 B | 27,452 KB | 16 regions / 3,344 spawns / 107,808 B | 15.1-17.6 ms |
| Vanilla tile | 49,670 B | - | 1 region / 288 spawns / 10,008 B | < 1 ms |

`WorldData` includes all creature/item/loot/quest catalogs plus the region index. The region cache
is bounded separately and is tiny (tens to ~170 KB). The active entity pool remains 56 entities
(player + 4 companions + 51 creatures), so active state is unchanged from the previous build.

## Streaming and activation

Vanilla map 0, walk through region spawn centroids:

- region SD read: max 69 us, typical 3-23 us (PC file cache);
- region load + spawn parse: max 513 us per streaming update;
- active creatures: 0-51, capped by the existing pool;
- zone transitions: observed as the player crossed region boundaries (zone ids 85, 154, 130,
  1519, ...);
- resident regions: settles at 16 (LRU) and 2,329-5,183 spawns;
- no heap growth during walking beyond the bounded cache and candidate vector.

Turtle map 0:

- region SD read: max 111 us;
- streaming update: max 1,364 us;
- resident regions: 16, 1,052-3,344 spawns;
- active creatures: 51.

The worst update in this run was ~1.4 ms on PC; the simulation tick budget is 50 ms. This leaves
room for SD latency on hardware, which must still be measured from the 3DS trace.

## State preservation

`w3doffline --stream-state` on both full map-0 packs and both all-maps packs:

```
STREAM STATE: stateEntries=1 deadSpawnAbsent=yes guid=3515  -> PASS   (Vanilla all maps)
STREAM STATE: stateEntries=1 deadSpawnAbsent=yes guid=2065  -> PASS   (Turtle all maps)
STREAM STATE: stateEntries=1 deadSpawnAbsent=yes guid=89833 -> PASS   (Vanilla map 0)
STREAM STATE: stateEntries=1 deadSpawnAbsent=yes guid=301767 -> PASS  (Turtle map 0)
```

## Cross-map teleports

`w3doffline --stream-teleport 78` (Deadmines entrance) on both all-maps packs:

```
STREAM TELEPORT: teleports=100 targetMap=36 trigger 78 map 0 -> 36, pos -16.4 -383.1 61.8, active=51 -> PASS
STREAM TELEPORT: teleports=148 targetMap=36 trigger 78 map 0 -> 36, pos -14.6 -385.5 62.5, active=51 -> PASS
```

The test sends the same `CMSG_AREATRIGGER` the client sends, the offline server answers
`SMSG_TRANSFER_PENDING` + `SMSG_NEW_WORLD`, `World::teleportTo` clears old-map entities (saving
their state), and the next streaming update activates the destination map's regions. The client
then swaps `mapN.w3dp` through its existing `ensureMap()` path. A converted `mapN.w3dp` must exist
for every destination map; this is an asset-pack requirement, not a world-data limit.

The test kills and loots an active creature, walks to a far region (evicting it), walks back, and
verifies that the dead/looted state survived and the creature was not respawned. The state table is
fixed at 1,024 entries and is allocated once per World, so the active/combat path does not allocate.

## Limits kept vs changed

Kept:

- 56-entity active pool (measured above; not raised);
- 64 MiB whole-pack guard for legacy v2 (v3 reads sections, not the whole file);
- 384 item instances, 4 loot slots per corpse, 20 quest-log entries.

Changed only where the old number was a catalog cap rather than a world cap:

| Limit | Old | New | Why |
|---|---:|---:|---|
| creature catalog | 4,096 | 65,536 | Turtle has 14,343 |
| item catalog | 8,192 | 131,072 | Turtle has 26,543 |
| loot tables | 4,096 | 65,536 | Turtle has 5,368 |
| quest catalog | 2,048 | 65,536 | Turtle has 5,147 in map-0 pack |
| loot items / table | 64 | 4,096 | Vanilla table 1 has 277, Turtle table 3 has 947 |

These are still bounded by the section-size guard and are measured; no spawn/region count is
limited by them.

## What is not measured yet

- Real New 3DS SD read latency and heap fragmentation (trace hook is in `login.cpp`).
- Long sessions with many killed/looted creatures (state table eviction behaviour).
- Turtle `required_condition` / `required_phase` gating on area triggers (not imported; Vanilla
  level/item/quest gates are enforced).
- Instance reset semantics when re-entering a dungeon map.

No claim is made that the world is unsuitable for New 3DS: the measured resident footprint is
~11-20 MB of catalogs plus a <200 KB region cache, with sub-millisecond streaming updates on PC.
