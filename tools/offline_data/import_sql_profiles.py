#!/usr/bin/env python3
"""Rebuild the two isolated WoW3DS world schemas from the pinned SQL sources.

Pipeline per profile:
  1. create an empty utf8mb4 schema (accounts/auth/characters are never imported),
  2. apply the world base dump(s),
  3. apply the world updates in order,
  4. dump the merged world and the exporter subset,
  5. write schema_columns.tsv and import_counts.json.

Requires a running MariaDB/MySQL server and the mariadb client binaries. Example:
    python tools/offline_data/import_sql_profiles.py \\
        --client build/mariadb/mariadb-10.6.22-winx64/bin/mariadb.exe \\
        --host 127.0.0.1 --port 3307 --user root
"""
import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]

EXPORT_TABLES = (
    "creature_template",
    "creature",
    "creature_loot_template",
    "item_template",
    "creature_questrelation",
    "quest_template",
    "areatrigger_teleport",
)

# Upstream world dumps include this table, which contains player-chosen names. It is not
# world data needed by the exporter, so it is dropped after the import and never dumped.
PRIVATE_TABLES = ("reserved_name",)

STAT_TABLES = (
    "creature_template",
    "creature",
    "creature_loot_template",
    "item_template",
    "creature_questrelation",
    "quest_template",
)


def natural_key(name):
    return [int(p) if p.isdigit() else p.lower() for p in re.split(r"(\d+)", name)]


def client_cmd(client, host, port, user, password, database=None, extra=()):
    cmd = [str(client), f"--host={host}", f"--port={port}", f"--user={user}"]
    if password:
        cmd.append(f"--password={password}")
    if database:
        cmd.append(f"--database={database}")
    cmd += list(extra)
    return cmd


def run_sql_file(client, args, database, path):
    with open(path, "rb") as fh:
        p = subprocess.run(
            client_cmd(client, args.host, args.port, args.user, args.password, database,
                       ("--binary-mode",)),
            stdin=fh, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
    if p.returncode != 0:
        message = p.stderr.decode("utf-8", "replace").strip()
        raise SystemExit(f"{path.name} failed (exit {p.returncode}):\n{message}")


def query(client, args, sql):
    p = subprocess.run(
        client_cmd(client, args.host, args.port, args.user, args.password,
                   extra=("--batch", "--skip-column-names", "-e", sql)),
        text=True, capture_output=True, encoding="utf-8", errors="replace",
    )
    if p.returncode != 0:
        raise SystemExit(f"query failed:\n{p.stderr.strip()}\nSQL: {sql[:400]}")
    return p.stdout


def dump(client, args, database, tables, out_path):
    dump_bin = Path(args.dump) if args.dump else Path(client).with_name(
        "mariadb-dump.exe" if os.name == "nt" else "mariadb-dump")
    if not dump_bin.exists():
        raise SystemExit(f"dump client not found: {dump_bin}")
    cmd = [
        str(dump_bin),
        f"--host={args.host}", f"--port={args.port}", f"--user={args.user}",
        "--complete-insert", "--skip-comments", "--default-character-set=utf8mb4",
        "--single-transaction", "--skip-lock-tables",
    ]
    if args.password:
        cmd.append(f"--password={args.password}")
    cmd.append(database)
    cmd += list(tables)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "wb") as out:
        p = subprocess.run(cmd, stdout=out, stderr=subprocess.PIPE)
    if p.returncode != 0:
        raise SystemExit(f"dump failed for {database}:\n{p.stderr.decode('utf-8', 'replace')}")
    return out_path.stat().st_size


def counts(client, args, spec):
    db = spec["database"]
    loot_col = spec["loot_column"]
    q = "\n".join([
        f"SELECT 'tables', COUNT(*) FROM information_schema.tables WHERE table_schema='{db}';",
        *[f"SELECT '{t}', COUNT(*) FROM {db}.{t};" for t in STAT_TABLES],
        f"SELECT 'reference_loot_rows', COUNT(*) FROM {db}.creature_loot_template WHERE mincountOrRef<0;",
        f"SELECT 'nonref_loot_rows', COUNT(*) FROM {db}.creature_loot_template WHERE mincountOrRef>=0;",
        f"SELECT 'missing_nonref_items', COUNT(*) FROM {db}.creature_loot_template l "
        f"LEFT JOIN {db}.item_template i ON i.entry=l.item "
        f"WHERE l.mincountOrRef>=0 AND l.item<>0 AND i.entry IS NULL;",
        f"SELECT 'templates_referencing_loot', COUNT(DISTINCT c.{loot_col}) FROM {db}.creature_template c "
        f"WHERE c.{loot_col}<>0;",
        f"SELECT 'missing_loot_tables', COUNT(DISTINCT c.{loot_col}) FROM {db}.creature_template c "
        f"LEFT JOIN {db}.creature_loot_template l ON l.entry=c.{loot_col} "
        f"WHERE c.{loot_col}<>0 AND l.entry IS NULL;",
        f"SELECT 'reference_only_loot_tables', COUNT(*) FROM (SELECT entry FROM {db}.creature_loot_template "
        f"GROUP BY entry HAVING SUM(CASE WHEN mincountOrRef>=0 THEN 1 ELSE 0 END)=0) x;",
        f"SELECT 'spawns_missing_template', COUNT(*) FROM {db}.creature s "
        f"LEFT JOIN {db}.creature_template c ON c.entry=s.id WHERE c.entry IS NULL;",
        f"SELECT 'questrel_missing_quest', COUNT(*) FROM {db}.creature_questrelation r "
        f"LEFT JOIN {db}.quest_template q ON q.entry=r.quest WHERE q.entry IS NULL;",
    ])
    result = {}
    for line in query(client, args, q).splitlines():
        if "\t" not in line:
            continue
        key, value = line.split("\t", 1)
        result[key] = int(value)
    return result


def write_schema_columns(client, args, spec, out_path):
    db = spec["database"]
    sql = (
        "SELECT TABLE_NAME,COLUMN_NAME,DATA_TYPE,IS_NULLABLE,COLUMN_DEFAULT "
        "FROM information_schema.COLUMNS "
        f"WHERE TABLE_SCHEMA='{db}' AND TABLE_NAME IN "
        f"({','.join(repr(t) for t in STAT_TABLES)}) "
        "ORDER BY TABLE_NAME,ORDINAL_POSITION;"
    )
    text = query(client, args, sql)
    out_path.write_text(text, encoding="utf-8", newline="\n")
    return len([line for line in text.splitlines() if line.strip()])


def import_profile(client, args, name, spec, root):
    source_dir = root / spec["directory"]
    if not source_dir.exists():
        raise SystemExit(f"{source_dir} is missing; run fetch_sources.py first")
    if not (source_dir / spec["license"]).exists():
        raise SystemExit(f"{name}: license {spec['license']} is missing; refusing to modify the source")

    bases = sorted(source_dir.glob(spec["base_glob"]), key=lambda p: natural_key(p.name))
    updates = sorted(source_dir.glob(spec["updates_glob"]), key=lambda p: natural_key(p.name))
    if not bases:
        raise SystemExit(f"{name}: no base dump matched {spec['base_glob']}")
    if name == "turtle":
        # The repository also ships character/auth schemas. Only world data is imported.
        bases = [p for p in bases if p.name.startswith("tw_world_")]

    db = spec["database"]
    print(f"[{name}] schema {db}: {len(bases)} base file(s), {len(updates)} update(s)")
    if not args.skip_import:
        query(client, args,
              f"DROP DATABASE IF EXISTS {db}; CREATE DATABASE {db} "
              "CHARACTER SET utf8mb4 COLLATE utf8mb4_general_ci;")
        for i, path in enumerate(bases, 1):
            run_sql_file(client, args, db, path)
            print(f"[{name}] base {i}/{len(bases)} {path.name}")
        for i, path in enumerate(updates, 1):
            run_sql_file(client, args, db, path)
            if i % 25 == 0 or i == len(updates):
                print(f"[{name}] update {i}/{len(updates)}")

    for table in PRIVATE_TABLES:
        query(client, args, f"DROP TABLE IF EXISTS {db}.{table};")
    print(f"[{name}] dropped personal-data table(s): {', '.join(PRIVATE_TABLES)}")

    info = counts(client, args, spec)
    info["profile"] = name
    info["source_sha"] = subprocess.run(
        ["git", "-C", str(source_dir), "rev-parse", "HEAD"],
        text=True, capture_output=True, check=True).stdout.strip()
    info["source_directory"] = spec["directory"]
    info["source_repository"] = spec["repository"]
    info["source_branch"] = spec["branch"]
    info["source_license"] = spec["license"]
    info["database"] = db
    info["base_files"] = [p.name for p in bases]
    info["update_count"] = len(updates)
    info["update_first"] = updates[0].name if updates else None
    info["update_last"] = updates[-1].name if updates else None

    if not args.skip_dump:
        full = source_dir / f"{name}_world_full.sql"
        subset = source_dir / "export" / f"{name}_export.sql"
        info["full_dump"] = full.name
        info["full_dump_bytes"] = dump(client, args, db, (), full)
        info["export_dump"] = subset.relative_to(source_dir).as_posix()
        info["export_dump_bytes"] = dump(client, args, db, EXPORT_TABLES, subset)
        print(f"[{name}] dumps: {full.name}={info['full_dump_bytes']} B, "
              f"{subset.name}={info['export_dump_bytes']} B")

    columns_path = source_dir / "schema_columns.tsv"
    info["schema_column_lines"] = write_schema_columns(client, args, spec, columns_path)
    (source_dir / "import_counts.json").write_text(
        json.dumps(info, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print(f"[{name}] counts: " + ", ".join(
        f"{k}={info[k]}" for k in ("tables", "creature_template", "creature", "item_template",
                                   "quest_template", "reference_loot_rows")))
    return info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--lock", default=str(HERE / "sources.lock"))
    ap.add_argument("--root", default=str(REPO))
    ap.add_argument("--client", default=os.environ.get("MARIADB_CLIENT"),
                    help="mariadb/mysql client binary")
    ap.add_argument("--dump", help="mariadb-dump binary (default: next to --client)")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", default="3307")
    ap.add_argument("--user", default="root")
    ap.add_argument("--password", default="")
    ap.add_argument("--only", choices=("vanilla", "turtle"))
    ap.add_argument("--skip-import", action="store_true",
                    help="reuse the existing schemas and only regenerate dumps/counts")
    ap.add_argument("--skip-dump", action="store_true")
    args = ap.parse_args()
    if not args.client:
        raise SystemExit("--client is required (or set MARIADB_CLIENT)")
    if not Path(args.client).exists():
        raise SystemExit(f"client not found: {args.client}")

    root = Path(args.root).resolve()
    lock = json.loads(Path(args.lock).read_text(encoding="utf-8"))
    for name, spec in lock.items():
        if args.only and name != args.only:
            continue
        import_profile(args.client, args, name, spec, root)
    print("import: OK")


if __name__ == "__main__":
    sys.exit(main())
