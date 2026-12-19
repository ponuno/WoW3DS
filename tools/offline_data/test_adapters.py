#!/usr/bin/env python3
"""Small, dependency-free tests for the SQL adapter boundary."""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from adapters import AdapterError, get_adapter

def main():
    ok = 0
    fail = 0
    def check(cond, what):
        nonlocal ok, fail
        if cond:
            ok += 1
        else:
            fail += 1
            print("FAIL:", what)

    tables = {"creature_template": [], "creature": []}
    v = get_adapter("vanilla").normalize(tables)
    check(v["creature_template"] == [] and v["creature"] == [], "vanilla normalizes MaNGOS tables")

    t = get_adapter("turtle").normalize(tables)
    check(t["creature_template"] == [] and t["creature"] == [], "turtle accepts unprefixed tables")

    aliased = {"creature_template_classic": [{"entry": 1}], "creature_spawn": [{"guid": 1}]}
    v2 = get_adapter("vanilla").normalize(aliased)
    check("creature_template" in v2 and "creature" in v2, "vanilla table aliases")

    prefixed = {"tw_world_creature_template": [{"entry": 1}], "tw_world_creature": [{"guid": 1}]}
    t2 = get_adapter("turtle").normalize(prefixed)
    check("creature_template" in t2 and "creature" in t2, "turtle tw_world_ table aliases")

    rows = {
        "creature_template": [{"entry": 1, "name": "x", "health_min": 10}],
        "creature": [{"guid": 1, "id": 1, "map": 0, "position_x": 0,
                      "position_y": 0, "position_z": 0}],
    }
    check(get_adapter("turtle").validate_columns(rows) == {}, "turtle required columns found")

    bad = {"creature_template": [{"entry": 1, "name": "x"}],
           "creature": [{"guid": 1, "id": 1, "map": 0, "position_x": 0, "position_y": 0}]}
    missing = get_adapter("vanilla").validate_columns(bad)
    check(missing.get("creature") == ["position_z"], "missing column is reported")

    try:
        get_adapter("turtle").normalize({"unknown_table": []})
        check(False, "turtle rejects an unknown schema")
    except AdapterError as exc:
        check("missing required world table" in str(exc), "turtle unknown-schema message")

    try:
        get_adapter("vanilla").normalize({"creature": []})
        check(False, "vanilla rejects missing creature_template")
    except AdapterError:
        check(True, "vanilla missing-table error")

    print(f"ADAPTERS: {ok + fail} checks, {fail} failed -> {'PASS' if not fail else 'FAIL'}")
    return 1 if fail else 0

if __name__ == "__main__":
    sys.exit(main())
