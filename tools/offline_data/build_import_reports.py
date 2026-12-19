#!/usr/bin/env python3
"""Write vanilla_import_report.txt / turtle_import_report.txt from the pinned data.

The report is generated from:
  * sources.lock and import_counts.json (source revision, rows, integrity checks),
  * schema_columns.tsv (actual columns in the imported schema),
  * the adapters' verified alias tables,
  * the exporter's .w3do.report.txt for the test region.

Nothing is inferred about missing values: absent columns are listed as absent and the
exporter defaults they trigger are named explicitly.
"""
import argparse
import json
import re
import sys
from datetime import date
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
from adapters import get_adapter

TABLES = (
    "creature_template",
    "creature",
    "creature_loot_template",
    "item_template",
    "creature_questrelation",
    "quest_template",
)

# Logical fields that are documented but deliberately not serialized yet.
NOT_CONSUMED = {
    ("creature", "guid"),
    ("creature_loot_template", "group"),
    ("creature_loot_template", "condition"),
    ("quest_template", "reward_choice_item"),
}

PROFILE_TITLE = {
    "vanilla": "Vanilla 1.12.1 (classicdb / CMaNGOS)",
    "turtle": "Turtle WoW 1.18.1 (tortoise-wow)",
}

TEST_PACK = {
    "vanilla": REPO / "build/offline/vanilla_elwynn3.w3do.report.txt",
    "turtle": REPO / "build/offline/turtle_elwynn.w3do.report.txt",
}


def load_schema(path):
    tables = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        tables.setdefault(parts[0], []).append(parts[1])
    return tables


def pick_alias(aliases, columns):
    lower = {c.lower(): c for c in columns}
    for alias in aliases:
        if alias.lower() in lower:
            return lower[alias.lower()]
    return None


def parse_export_report(path):
    if not path.exists():
        return None
    text = path.read_text(encoding="utf-8")
    out = {"errors": 0, "warnings": 0, "counts": "", "region": "", "reference": ""}
    for line in text.splitlines():
        if line.startswith("counts: "):
            out["counts"] = line[8:]
        elif line.startswith("errors: "):
            out["errors"] = int(line[8:])
        elif line.startswith("warnings: "):
            out["warnings"] = int(line[10:])
        elif line.startswith("region: "):
            out["region"] = line[8:]
        elif line.startswith("reference loot rows skipped"):
            out["reference"] = line.split(":", 1)[1].strip()
    out["examples"] = [l.strip()[2:] for l in text.splitlines() if l.startswith("  ")][:8]
    return out


def build_report(name, spec, counts, schema, export):
    adapter = get_adapter(name)
    lines = []
    add = lines.append

    add(f"WoW3DS world-data import report: {PROFILE_TITLE[name]}")
    add("=" * (len(lines[0])))
    add(f"generated: {date.today().isoformat()}")
    add(f"profile: {name}")
    add(f"source repository: {spec['repository']}")
    add(f"source branch: {spec['branch']} (documentation only)")
    add(f"pinned commit: {spec['commit']}")
    add(f"working copy: {spec['directory']}/")
    add(f"license kept in source: {spec['directory']}/{spec['license']}")
    add(f"database schema: {spec['database']}")
    add("")
    add("1. Acquisition and import")
    add("-----------------------")
    add("Fetch (checks out the exact commit, not the branch head):")
    add("  python tools/offline_data/fetch_sources.py")
    add("Import into an isolated schema and write dumps/counts:")
    add("  python tools/offline_data/import_sql_profiles.py --client <mariadb> --host 127.0.0.1 --port 3307")
    add(f"base dump(s): {len(counts['base_files'])}")
    for base in counts["base_files"]:
        if name == "turtle" and len(counts["base_files"]) > 12:
            break
        add(f"  {base}")
    if name == "turtle":
        add(f"  ... {len(counts['base_files'])} tw_world_*.sql files in total")
    add(f"world updates applied: {counts['update_count']}"
        + (f" ({counts['update_first']} .. {counts['update_last']})" if counts["update_count"] else ""))
    add("engine: MariaDB 10.6.22")
    add("world tables in schema: " + str(counts["tables"]))
    add("personal data: reserved_name (player-chosen names) dropped after import; never dumped")
    add("not imported: accounts, auth, characters, or any per-user data" if name == "vanilla"
        else "not imported: sql/database_updates/character, account/auth schemas, or any per-user data")
    add("")
    add("2. World row counts after all updates")
    add("------------------------------------")
    for table in TABLES:
        add(f"  {table:<26} {counts.get(table, 0):>9}")
    add(f"  {'reference loot rows':<26} {counts['reference_loot_rows']:>9}  (mincountOrRef < 0, skipped)")
    add(f"  {'non-reference loot rows':<26} {counts['nonref_loot_rows']:>9}")
    add(f"  {'templates with loot':<26} {counts['templates_referencing_loot']:>9}")
    add("")
    add("3. Exporter table and column mapping")
    add("------------------------------------")
    add("The exporter matches columns by name through the adapter aliases. The right column")
    add("shows the alias actually found in this source schema.")
    for table in TABLES:
        cols = schema.get(table, [])
        aliases = adapter.COLUMN_ALIASES.get(table, {})
        add("")
        add(f"  [{table}] source columns: {len(cols)}")
        for logical, names in aliases.items():
            if not isinstance(names, tuple):
                names = (names,)
            found = pick_alias(names, cols)
            if (table, logical) in NOT_CONSUMED:
                state = "available, not serialized"
            elif found is None:
                state = "MISSING -> exporter default"
            else:
                state = found
            add(f"    {logical:<24} {state}")
    add("")
    add("4. Missing and incompatible data")
    add("--------------------------------")
    missing_fields = []
    for table in TABLES:
        cols = schema.get(table, [])
        missing = [logical for logical, names in adapter.COLUMN_ALIASES.get(table, {}).items()
                   if pick_alias(names if isinstance(names, tuple) else (names,), cols) is None]
        if missing:
            missing_fields.append((table, missing))
    if missing_fields:
        add("Logical exporter fields with no source column (defaults are used, no values invented):")
        for table, fields in missing_fields:
            add(f"  {table}: {', '.join(fields)}")
    else:
        add("Logical exporter fields with no source column: none")
    add("")
    add("Integrity checks against the merged schema:")
    add(f"  loot rows pointing to a missing non-reference item: {counts['missing_nonref_items']}")
    add(f"  spawns pointing to a missing creature template:      {counts['spawns_missing_template']}")
    add(f"  quest relations pointing to a missing quest:         {counts['questrel_missing_quest']}")
    add(f"  creature templates whose loot table is absent:       {counts['missing_loot_tables']}")
    add(f"  loot tables containing only reference rows:          {counts['reference_only_loot_tables']}")
    add("")
    add("Known incompatible or not-yet-exported data (reported, never substituted):")
    if name == "vanilla":
        add("  - creature_template has FactionAlliance and FactionHorde; W3DO stores one faction id,")
        add("    so the exporter reads FactionAlliance. Horde-side faction data is not represented.")
        add("    creature_template has no DetectionRange column; aggro radius uses the exporter")
        add("    default (12.0) because the source has no value.")
        add("  - spawn respawn uses spawntimesecs; spawndist, currentwaypoint, curhealth, curmana and")
        add("    spawn equipment_id are not serialized.")
    else:
        add("  - creature_template has a single faction column; no hostility matrix is imported.")
        add("  - replication/source markers such as id2..id4 on creature spawns are ignored.")
        add("  - spawn respawn uses spawntimesecsmin; spawntimesecsmax, wander_distance,")
        add("    health_percent, mana_percent and spawn_flags are not serialized.")
    add(f"  - {counts['reference_loot_rows']} reference-loot rows are skipped; reference tables are not")
    add("    expanded into concrete items yet, so those drop chances are incomplete.")
    add("  - loot groupid and condition_id are not serialized (group rolls and conditions are lost).")
    add("  - creature equipment templates, per-spawn health/mana and movement data are not serialized.")
    add("  - creature spells/abilities are not imported; SPEL remains the documented fixed subset.")
    add("  - quests: only objective 1 is imported, only the first creature_questrelation giver is")
    add("    used, creature_involvedrelation (turn-in) is not imported, and objectives 2-4 are ignored.")
    xp_col = pick_alias(adapter.COLUMN_ALIASES["quest_template"]["xp"],
                        schema.get("quest_template", []))
    if xp_col:
        add(f"  - quest XP is present as {xp_col} and is exported as-is.")
    else:
        add("  - quest XP has no source column; xp is written as 0 rather than guessed.")
    add("  - completion text uses EndText; money uses RewOrReqMoney (negative required money is")
    add("    clamped to 0); the W3DO format stores 3 fixed rewards, choice rewards are not used.")
    add("  - only six world tables feed the exporter; the remaining world tables are imported and")
    add("    dumped but not consumed yet.")
    add("")
    add("5. Runtime limits and test pack")
    add("-------------------------------")
    add("3DS loader caps: creatures 4096, spawns 16384, loot tables 4096, items 8192, quests 2048.")
    add("A whole-world pack exceeds these caps, so the exporter scopes templates, loot, items and")
    add("quests to the requested --tiles rectangle. Full dumps remain available for later zoning.")
    add("Runtime entity pool: 56 entities = player + 4 companions + 51 creatures. Only the first 51")
    add("spawns in file order are instantiated; the rest stay loaded but do not appear. Spawns are")
    add("not proximity-sorted yet, so a dense tile pack is thinned out rather than shown completely.")
    if export:
        add("")
        add(f"test pack: {TEST_PACK[name].name.replace('.report.txt', '')}")
        if export["region"]:
            add(f"  region: {export['region']}")
        add(f"  counts: {export['counts']}")
        add(f"  errors: {export['errors']}; warnings: {export['warnings']}")
        add(f"  reference loot rows skipped: {export['reference']}")
        for ex in export["examples"]:
            add(f"    {ex}")
    else:
        add("")
        add("test pack report not found; run the exporter for the Elwynn tile rectangle.")
    add("")
    add("6. Reproduce")
    add("------------")
    add("  python tools/offline_data/fetch_sources.py")
    add("  python tools/offline_data/import_sql_profiles.py --client <mariadb> --host 127.0.0.1 --port 3307")
    add(f"  python tools/offline_data/export_offline_data.py --sql {spec['directory']}/export \\")
    add(f"      --out build/offline/{name}_elwynn3.w3do --profile {name} --map 0 --tiles 32 48 33 49 \\")
    add(f"      --revision \"{spec['revision_prefix']}@{spec['commit']}\"")
    add("  python tools/offline_data/build_import_reports.py")
    add("")
    add("7. Licensing")
    add("------------")
    add(f"The upstream license remains in {spec['directory']}/{spec['license']} and is not modified.")
    add("This stage stores server-side world data only; no client game assets are redistributed.")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lock", default=str(HERE / "sources.lock"))
    ap.add_argument("--root", default=str(REPO))
    ap.add_argument("--only", choices=("vanilla", "turtle"))
    args = ap.parse_args()
    root = Path(args.root).resolve()
    lock = json.loads(Path(args.lock).read_text(encoding="utf-8"))
    for name, spec in lock.items():
        if args.only and name != args.only:
            continue
        source = root / spec["directory"]
        counts = json.loads((source / "import_counts.json").read_text(encoding="utf-8"))
        schema = load_schema(source / "schema_columns.tsv")
        export = parse_export_report(TEST_PACK[name])
        text = build_report(name, spec, counts, schema, export)
        out = root / f"{name}_import_report.txt"
        out.write_text(text, encoding="utf-8", newline="\n")
        print(f"wrote {out} ({len(text)} bytes)")


if __name__ == "__main__":
    sys.exit(main())
