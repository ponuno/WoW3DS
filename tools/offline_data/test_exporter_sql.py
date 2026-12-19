#!/usr/bin/env python3
"""Regression tests for the SQL-to-W3DO builder (tile scoping and reference loot)."""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import export_offline_data as e


def tables():
    return {
        "creature_template": [
            {"entry": "1", "name": "Inside", "lootid": "100", "minlevel": "1", "maxlevel": "1"},
            {"entry": "2", "name": "Outside", "lootid": "200", "minlevel": "1", "maxlevel": "1"},
        ],
        "creature": [
            {"guid": "10", "id": "1", "map": "0", "position_x": "0", "position_y": "0",
             "position_z": "0", "orientation": "0", "spawntimesecs": "25"},
            {"guid": "11", "id": "2", "map": "0", "position_x": "3000", "position_y": "3000",
             "position_z": "0", "orientation": "0", "spawntimesecs": "25"},
        ],
        "creature_loot_template": [
            {"entry": "100", "item": "1000", "ChanceOrQuestChance": "50", "mincountOrRef": "1", "maxcount": "1"},
            {"entry": "100", "item": "200", "ChanceOrQuestChance": "0", "mincountOrRef": "-200", "maxcount": "1"},
            {"entry": "200", "item": "1001", "ChanceOrQuestChance": "50", "mincountOrRef": "1", "maxcount": "1"},
        ],
        "item_template": [
            {"entry": "1000", "name": "Loot", "class": "2"},
            {"entry": "1001", "name": "Reward", "class": "4"},
        ],
        "creature_questrelation": [
            {"id": "1", "quest": "5"},
            {"id": "2", "quest": "6"},
        ],
        "quest_template": [
            {"entry": "5", "Title": "Inside quest", "ReqItemId1": "1000", "ReqItemCount1": "1",
             "RewItemId1": "1001", "RewItemCount1": "1"},
            {"entry": "6", "Title": "Outside quest", "ReqItemId1": "1001", "ReqItemCount1": "1"},
        ],
    }


def main():
    ok = fail = 0

    def check(cond, what):
        nonlocal ok, fail
        if cond:
            ok += 1
        else:
            fail += 1
            print("FAIL:", what)

    report = {"errors": [], "warn": []}
    sec = e.build_from_sql(tables(), 0, (31.5, 31.5, 32.5, 32.5), report)
    check(report["counts"]["spawns"] == 1, "tile scoping keeps only the inside spawn")
    check(report["counts"]["creatures"] == 1, "tile scoping keeps only reachable templates")
    check(report["counts"]["quests"] == 1, "tile scoping keeps only reachable quests")
    check(report["counts"]["items"] == 2, "tile scoping keeps loot and quest items")
    check(report.get("reference_loot") == 1, "reference loot row is skipped and counted")
    check(report["warn"] == [], "no warnings for a valid region")

    full = {"errors": [], "warn": []}
    e.build_from_sql(tables(), 0, None, full)
    check(full["counts"]["spawns"] == 2, "unbounded export keeps every spawn")
    check(full["counts"]["quests"] == 2, "unbounded export keeps every quest")
    check(full.get("reference_loot") == 1, "unbounded export also reports reference loot")

    print(f"EXPORTER SQL: {ok + fail} checks, {fail} failed -> {'PASS' if not fail else 'FAIL'}")
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
