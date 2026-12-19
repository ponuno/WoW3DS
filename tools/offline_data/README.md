# Offline world data exporter

`export_offline_data.py` builds the immutable `.w3do` pack that the console's OfflineWorldCore
loads. It runs on the PC next to the normal `w3dconv` conversion; it does not read MPQ archives,
because creature spawns, loot and server-side spell rules are not in the client's files.

## Quick start (sample, no database)

```bash
python tools/offline_data/export_offline_data.py --sample offline.w3do
python tools/offline_data/export_offline_data.py --verify offline.w3do
```

Copy `offline.w3do` to `sdmc:/3ds/w3dproto/offline.w3do`. Without it the 3DS build uses the compiled-in
Northshire sample.

A ready-made sample is checked in as `tools/offline_data/sample/northshire.w3do` (the same dataset the
compiled-in fallback and the automated tests use, 3 088 bytes).

## From a real Vanilla server database

The real-source pipeline is pinned and reproducible:

```bash
python tools/offline_data/fetch_sources.py
python tools/offline_data/import_sql_profiles.py --client <mariadb> --host 127.0.0.1 --port 3307
python tools/offline_data/export_offline_data.py \
  --sql vanilla_source/export --profile vanilla --map 0 --tiles 32 48 33 49 \
  --out build/offline/vanilla_elwynn3.w3do
```

`fetch_sources.py` checks out the exact commits in `sources.lock` rather than the branch head.
`import_sql_profiles.py` creates the isolated `wow3ds_vanilla` / `wow3ds_turtle` schemas, applies
all world updates, writes the full/subset dumps and records row/integrity counts. It never imports
accounts, auth or character data, and it drops `reserved_name` (player names) before dumping.

The exporter reads the six world tables (`creature_template`, `creature`,
`creature_loot_template`, `item_template`, `creature_questrelation`, `quest_template`) from the
merged dump. Column names are matched through the profile adapter (see `adapters/`), which accepts
both the CamelCase Vanilla schema and the lower_snake_case Turtle schema, including
`tw_world_`-prefixed table names. Missing columns are reported with the default they trigger.

For SQL input the exporter writes **W3DO v3** by default: global catalogs plus indexed region
blocks (`RIDX`/`SPWN`). `--pack-version 2` is available for legacy packs, and `--region-tiles N`
sets the region edge (default 2 tiles = 1066 yd). The runtime reads only global catalogs and the
near region ring; it never loads the whole world.

`w3doffline --stream-walk [steps] PACK` prints the measured global/cache/active memory, SD read
times and streaming update times. `--stream-state PACK` checks that a killed/looted creature keeps
its state across region eviction. See `docs/WORLD_STREAMING_MEASUREMENTS.md`.

SQL parsing uses `sqlglot` for quoted strings, semicolons and positional `INSERT ... VALUES` from
MariaDB dumps (`python -m pip install -r tools/offline_data/requirements.txt`). Without it the
exporter falls back to a simpler parser that handles only elementary dumps.

`--tiles` still works for v2 packs and for small v3 test slices, because a v2 whole-world pack
exceeds the old loader caps. v3 does not need it: spawns are read from the region index.

For cross-map play use `--pack-version 3 --all-maps --map 0`: one pack contains the global
catalogs and the region blocks of every map, and `areatrigger_teleport` supplies
`SMSG_TRANSFER_PENDING`/`SMSG_NEW_WORLD` destinations. The server enforces the trigger's level,
required items and required completed quest. The client still needs `mapN.w3dp` asset packs for the
destination maps.

The generated import reports are `vanilla_import_report.txt` and `turtle_import_report.txt` at the
repository root.

## From a Vanilla server database (older direct mode)

Put the `.sql` dumps (or a subset with the world data) in one directory:

```bash
python tools/offline_data/export_offline_data.py \
  --sql /path/to/sql --map 0 --tiles 30 46 34 50 \
  --out offline.w3do --compress --report offline_report.txt
```

`--tiles` is `x0 y0 x1 y1` on the 64×64 tile grid (the default region covers Northshire). Omit it to
write every spawn of the map. `--compress` stores every section as a zlib stream (the 3DS reads it
with its existing inflate code).

Supported tables and column aliases are listed in `docs/OFFLINE_DATA_FORMAT.md`. The importer matches
columns by name and prints a warning for every value it had to substitute.

## Validation

Every run writes `<out>.report.txt` and exits non-zero if there are referential-integrity errors:

* spawn → creature template,
* creature → loot table,
* loot entry → item,
* creature abilities / companion spells → spell definitions,
* required sections (`INFO`, `CREA`, `SPWN`, `BOTS`), version.

`--verify PACK` runs the same checks on a pack produced by an older exporter or edited by hand.
