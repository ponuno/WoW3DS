#!/usr/bin/env python3
"""export_offline_data.py - build the .w3do offline world pack for WoW3DS.

This is the PC-side half of Phase 2. It turns the server-authoritative data that a normal
1.12.1 client never receives (creature templates, spawn points, loot, item templates, a small
spell subset and quest definitions) into one versioned, indexable binary file that the console
loads in a few milliseconds.

Two inputs are supported:

  --sample OUT
      Write the built-in Northshire sample. No game data and no database are needed; it is the
      dataset used by the automated tests and by the fallback path of the 3DS build.

  --sql DIR --out OUT [--map 0] [--tiles x0 y0 x1 y1]
      Read vMaNGOS / CMaNGOS-style SQL dumps (creature_template, creature, creature_loot_template,
      item_template, creature_questrelation, quest_template). Column names are matched by name, so
      minor schema differences do not break the import. Anything unresolved is listed in the
      validation report instead of being silently dropped.

Every run writes a human-readable report (--report FILE, or OUT.report.txt) with:
  * counts per section,
  * referential-integrity errors (a spawn without a template, loot without an item, ...),
  * warnings for columns the importer did not find (with the values it substituted).

Format (little-endian, docs/OFFLINE_DATA_FORMAT.md):
  "W3DO" u16 version u16 flags u32 sectionCount
  sections: u32 tag, u32 offset, u32 size, u32 codec (0 raw, 1 zlib)
"""
import argparse
import json
import math
import os
import re
import struct
import sys
import zlib

try:
    import sqlglot
    from sqlglot import exp as sqlexp
except Exception:  # the fallback parser still handles simple dumps
    sqlglot = None
    sqlexp = None

from adapters import AdapterError, get_adapter

MAGIC = b"W3DO"
VERSION = 3
TAGS = ("META", "INFO", "CREA", "SPWN", "RIDX", "LOOT", "ITEM", "SPEL", "QUES", "BOTS", "HOST", "ATRP")


# --------------------------------------------------------------------------- binary writer
class Bin:
    def __init__(self):
        self.b = bytearray()

    def u8(self, v):
        self.b += struct.pack("<B", v & 0xFF)

    def u16(self, v):
        self.b += struct.pack("<H", v & 0xFFFF)

    def u32(self, v):
        self.b += struct.pack("<I", v & 0xFFFFFFFF)

    def i32(self, v):
        self.b += struct.pack("<i", int(v))

    def f32(self, v):
        self.b += struct.pack("<f", float(v))

    def s(self, text):
        raw = (text or "").encode("utf-8")[:500]
        self.u16(len(raw))
        self.b += raw


def write_pack(out_path, sections, compress=False, version=VERSION, no_compress=()):
    tags = [t for t in TAGS if t in sections]
    header = bytearray()
    header += MAGIC
    header += struct.pack("<HH", version, 0)
    header += struct.pack("<I", len(tags))
    table_size = 16 * len(tags)
    offset = len(header) + table_size
    table = bytearray()
    bodies = bytearray()
    for tag in tags:
        raw = bytes(sections[tag])
        use_compress = compress and tag not in no_compress
        stored = zlib.compress(raw, 9) if use_compress else raw
        table += tag.encode("ascii")
        table += struct.pack("<III", offset, len(stored), 1 if use_compress else 0)
        bodies += stored
        offset += len(stored)
    with open(out_path, "wb") as f:
        f.write(header)
        f.write(table)
        f.write(bodies)


def read_pack(path):
    data = open(path, "rb").read()
    if data[:4] != MAGIC:
        raise ValueError("not a W3DO pack")
    version, flags, count = struct.unpack_from("<HHI", data, 4)
    if version < 1 or version > VERSION or count == 0 or count > 64 or 12 + 16 * count > len(data):
        raise ValueError("bad W3DO header")
    sections = {}
    for i in range(count):
        tag, off, size, codec = struct.unpack_from("<4sIII", data, 12 + 16 * i)
        tag = tag.decode("ascii")
        if tag in sections:
            raise ValueError(f"duplicate W3DO section {tag}")
        if off > len(data) or size > len(data) - off:
            raise ValueError(f"W3DO section {tag} points outside the file")
        body = data[off:off + size]
        if codec == 1:
            body = zlib.decompress(body)
        sections[tag] = body
    return version, sections


def read_meta(section):
    """Parse META: u16 version, str profile, str sourceCore, str sourceRevision, u32 fingerprint, u32 flags."""
    pos = 0

    def u16():
        nonlocal pos
        v = struct.unpack_from("<H", section, pos)[0]
        pos += 2
        return v

    def u32():
        nonlocal pos
        v = struct.unpack_from("<I", section, pos)[0]
        pos += 4
        return v

    def s():
        nonlocal pos
        n = u16()
        v = section[pos:pos + n].decode("utf-8")
        pos += n
        return v

    return dict(metadata_version=u16(), profile_id=s(), source_core=s(), source_revision=s(),
                source_fingerprint=u32(), feature_flags=u32())


def fnv32(text):
    h = 2166136261
    for b in text.encode("utf-8"):
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def meta_body(profile, source_core, source_revision="", feature_flags=0):
    if profile not in ("vanilla", "turtle"):
        raise ValueError("profile must be vanilla or turtle")
    m = Bin()
    m.u16(1)
    m.s(profile)
    m.s(source_core)
    m.s(source_revision)
    m.u32(fnv32(f"{profile}|{source_core}|{source_revision}"))
    m.u32(feature_flags)
    return m.b


# --------------------------------------------------------------------------- sample data
def build_sample(profile="vanilla", synthetic=False):
    """The same readable Northshire dataset the C++ fallback builds (net/offline/offline_data.cpp)."""
    sec = {}
    if profile == "turtle" and not synthetic:
        raise ValueError("a Turtle-labelled sample is synthetic; pass --synthetic explicitly")
    source = "synthetic-turtle" if profile == "turtle" else "built-in-sample"
    sec["META"] = meta_body(profile, source, "offline-sample")
    name = "Turtle WoW (synthetic test pack)" if profile == "turtle" else "Northshire Abbey (offline sample)"

    info = Bin()
    info.u32(0)          # map: Eastern Kingdoms
    info.u32(9)          # zone: Northshire Valley
    for v in (-8949.95, -132.49, 83.53, 3.07):
        info.f32(v)
    info.s(name)
    sec["INFO"] = info.b

    creatures = [
        # entry, name, subname, display, minlvl, maxlvl, faction, hp, armor, xp, dmgmin, dmgmax,
        # attackms, powertype, power, rank, ctype, npcflags, scale, speed, aggro, reach, bound, loot, abilities
        (299, "Young Wolf", "", 903, 1, 1, 32, 40, 0, 45, 2, 4, 2000, 0, 0, 0, 1, 0, 1.0, 7.0, 12.0, 1.5, 0.5, 1, []),
        (6, "Kobold Vermin", "", 41, 1, 1, 32, 55, 0, 50, 2, 5, 1900, 0, 200, 0, 7, 0, 1.0, 7.0, 12.0, 1.5, 0.5, 2, [133]),
        (73, "Defias Thug", "", 377, 2, 2, 14, 60, 0, 60, 3, 6, 2100, 0, 0, 0, 7, 0, 1.0, 7.0, 12.0, 1.5, 0.5, 3, []),
        (197, "Marshal McBride", "Northshire Guard", 1297, 30, 30, 12, 500, 0, 0, 8, 12, 2000, 0, 0, 0, 7, 2, 1.0, 7.0, 0.0, 1.5, 0.5, 0, []),
        (198, "Abbey Quartermaster", "Northshire Provisioner", 1299, 30, 30, 12, 500, 0, 0, 8, 12, 2000, 0, 0, 0, 7, 4, 1.0, 7.0, 0.0, 1.5, 0.5, 0, []),
    ]
    c = Bin()
    c.u32(len(creatures))
    for (entry, nm, sub, disp, mn, mx, fac, hp, armor, xp, dmin, dmax, atk, pt, pw, rank, ct, npc, scale, spd, aggro, reach, bound, loot, abil) in creatures:
        c.u32(entry); c.s(nm); c.s(sub); c.u32(disp); c.u16(mn); c.u16(mx); c.u32(fac)
        c.u32(hp); c.u32(armor); c.u32(xp); c.u16(dmin); c.u16(dmax); c.u32(atk)
        c.u8(pt); c.u32(pw); c.u8(rank); c.u8(ct); c.u32(npc)
        c.f32(scale); c.f32(spd); c.f32(aggro); c.f32(reach); c.f32(bound)
        c.u32(loot); c.u8(len(abil))
        for a in abil:
            c.u32(a)
    sec["CREA"] = c.b

    spawns = [(299, 9, 4, 0, 1.0), (299, 15, -3, 0, 2.0), (299, 21, 6, 0, 4.0), (299, 6, -9, 0, 0.5),
              (6, -10, 8, 0, 3.0), (6, -18, 2, 0, 5.0), (6, 2, -14, 0, 2.5),
              (73, 26, -8, 0, 3.5), (73, 31, -2, 0, 4.5), (197, 3, -2, 0, 1.5),(198, 5, -6, 0, 1.9)]
    sp = Bin()
    sp.u32(len(spawns))
    for entry, dx, dy, dz, o in spawns:
        sp.u32(entry)
        sp.f32(-8949.95 + dx); sp.f32(-132.49 + dy); sp.f32(83.53 + dz); sp.f32(o)
        sp.u32(30000); sp.u8(0)
    sec["SPWN"] = sp.b

    loot = [(1, 5, 23, [(750, 6000, 1, 2, 2), (2589, 3000, 1, 2, 2), (1001, 1200, 1, 1, 0), (1005, 800, 1, 1, 0)]),
            (2, 4, 18, [(2589, 4000, 1, 1, 2), (1004, 1000, 1, 1, 0), (1002, 1000, 1, 1, 0), (1007, 2000, 1, 1, 2)]),
            (3, 10, 35, [(2589, 5000, 1, 2, 2), (1005, 1200, 1, 1, 0), (1003, 600, 1, 1, 0), (25, 1500, 1, 1, 0)])]
    lt = Bin()
    lt.u32(len(loot))
    for lid, lo, hi, items_ in loot:
        lt.u32(lid); lt.u32(lo); lt.u32(hi); lt.u16(len(items_))
        for item, chance, mn, mx, cat in items_:
            lt.u32(item); lt.u16(chance); lt.u16(mn); lt.u16(mx); lt.u8(cat)
    sec["LOOT"] = lt.b

    # entry, name, display, quality, class, subclass, invType, reqLevel, armor, delay, dmgMin, dmgMax,
    # stack, sell, classMask, block, str, agi, sta, int, spi, bind
    items = [
        dict(entry=25, name="Worn Shortsword", disp=1542, q=1, cls=2, sub=7, inv=21, req=1, armor=0, delay=1900,
             lo=1.0, hi=3.0, stack=1, sell=1, mask=0, block=0, st=(0, 0, 0, 0, 0), bind=0),
        dict(entry=38, name="Recruit's Shirt", disp=9900, q=1, cls=4, sub=1, inv=4, req=1, armor=0, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=1, mask=0, block=0, st=(0, 0, 0, 0, 0), bind=0),
        dict(entry=2589, name="Linen Cloth", disp=6803, q=1, cls=7, sub=0, inv=0, req=1, armor=0, delay=0,
             lo=0.0, hi=0.0, stack=20, sell=13, mask=0, block=0, st=(0, 0, 0, 0, 0), bind=0),
        dict(entry=750, name="Tough Wolf Meat", disp=6362, q=1, cls=7, sub=0, inv=0, req=1, armor=0, delay=0,
             lo=0.0, hi=0.0, stack=10, sell=4, mask=0, block=0, st=(0, 0, 0, 0, 0), bind=0),
        dict(entry=1001, name="Recruit's Leather Vest", disp=9901, q=2, cls=4, sub=2, inv=5, req=1, armor=20, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=40, mask=0x40D, block=0, st=(0, 0, 2, 0, 0), bind=2),
        dict(entry=1002, name="Militia Shoulderpads", disp=9902, q=2, cls=4, sub=2, inv=3, req=1, armor=12, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=30, mask=0x40D, block=0, st=(0, 0, 1, 0, 0), bind=2),
        dict(entry=1003, name="Abbey Defender's Shield", disp=9903, q=2, cls=4, sub=6, inv=14, req=1, armor=40, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=60, mask=0x01, block=5, st=(0, 0, 2, 0, 0), bind=2),
        dict(entry=1004, name="Kobold Cloth Robe", disp=9904, q=2, cls=4, sub=1, inv=20, req=1, armor=10, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=35, mask=0x190, block=0, st=(0, 0, 0, 2, 1), bind=2),
        dict(entry=1005, name="Defias Dagger", disp=9905, q=2, cls=2, sub=13, inv=13, req=1, armor=0, delay=1700,
             lo=2.0, hi=5.0, stack=1, sell=45, mask=0x0D, block=0, st=(0, 1, 0, 0, 0), bind=2),
        dict(entry=1006, name="Northshire Bracers", disp=9906, q=2, cls=4, sub=2, inv=9, req=1, armor=6, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=20, mask=0, block=0, st=(0, 0, 1, 0, 0), bind=2),
        dict(entry=1007, name="Kobold Ear", disp=9907, q=1, cls=12, sub=0, inv=0, req=1, armor=0, delay=0,
             lo=0.0, hi=0.0, stack=10, sell=2, mask=0, block=0, st=(0, 0, 0, 0, 0), bind=0),
        dict(entry=1008, name="Militia Belt", disp=9908, q=2, cls=4, sub=2, inv=6, req=1, armor=8, delay=0,
             lo=0.0, hi=0.0, stack=1, sell=25, mask=0, block=0, st=(0, 0, 1, 0, 0), bind=2),
    ]
    it = Bin()
    it.u32(len(items))
    for d in items:
        it.u32(d["entry"]); it.s(d["name"]); it.s(""); it.u32(d["disp"]); it.u32(d["q"]); it.u32(d["inv"])
        it.u32(1); it.u32(d["req"]); it.u32(d["stack"]); it.u32(d["sell"] * 4); it.u32(d["sell"])
        it.u32(d["armor"]); it.u32(d["delay"]); it.f32(d["lo"]); it.f32(d["hi"]); it.u32(d["cls"]); it.u32(d["sub"])
        it.u32(d["mask"]); it.u32(0); it.u32(0); it.u32(0); it.u32(d["bind"]); it.u32(d["block"])
        for v in d["st"]:
            it.i32(v)
        it.i32(0); it.i32(0)
    sec["ITEM"] = it.b

    # id, name, kind, school, castMs, cd, category, catCd, minR, maxR, powerType, cost,
    # amountMin, amountMax, duration, tick, threat, radius, friendly, autoatk
    spells = [
        (6603, "Attack", 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 1, 2, 0, 0, 0, 0.0, 0, 1),
        (78, "Heroic Strike", 0, 0, 0, 0, 0, 0, 0, 5, 1, 15, 8, 12, 0, 0, 20, 0.0, 0, 1),
        (6673, "Battle Shout", 4, 0, 0, 0, 0, 0, 0, 0, 1, 10, 0, 0, 120000, 0, 0, 0.0, 0, 0),
        (355, "Taunt", 5, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 200, 0.0, 0, 0),
        (2050, "Lesser Heal", 2, 1, 1500, 0, 0, 0, 0, 40, 0, 30, 40, 50, 0, 0, 0, 0.0, 1, 0),
        (2061, "Flash Heal", 2, 1, 1500, 0, 0, 0, 0, 40, 0, 45, 70, 85, 0, 0, 0, 0.0, 1, 0),
        (585, "Smite", 1, 1, 2000, 0, 0, 0, 0, 30, 0, 20, 12, 16, 0, 0, 0, 0.0, 0, 0),
        (1243, "Power Word: Fortitude", 4, 1, 0, 0, 0, 0, 0, 30, 0, 20, 0, 0, 1800000, 0, 0, 0.0, 1, 0),
        (133, "Fireball", 1, 2, 2500, 0, 0, 0, 0, 35, 0, 30, 14, 22, 0, 0, 0, 0.0, 0, 0),
        (116, "Frostbolt", 1, 4, 1800, 0, 0, 0, 0, 30, 0, 25, 12, 18, 0, 0, 0, 0.0, 0, 0),
        (2136, "Fire Blast", 1, 2, 0, 8000, 0, 0, 0, 20, 0, 25, 12, 16, 0, 0, 0, 0.0, 0, 0),
        (589, "Shadow Word: Pain", 3, 5, 0, 0, 0, 0, 0, 30, 0, 25, 6, 6, 18000, 2000, 0, 0.0, 0, 0),
        (1752, "Sinister Strike", 0, 0, 0, 0, 0, 0, 0, 5, 3, 45, 10, 14, 0, 0, 0, 0.0, 0, 1),
        (2098, "Eviscerate", 0, 0, 0, 0, 0, 0, 0, 5, 3, 35, 15, 20, 0, 0, 0, 0.0, 0, 1),
        (1766, "Kick", 6, 0, 0, 10000, 0, 0, 0, 5, 3, 25, 0, 0, 0, 0, 0, 0.0, 0, 0),
    ]
    sd = Bin()
    sd.u32(len(spells))
    for (sid, nm, kind, school, cast, cd, cat, catcd, mnr, mxr, pt, cost, lo, hi, dur, tick, threat, radius, friendly, autoatk) in spells:
        sd.u32(sid); sd.s(nm); sd.u8(kind); sd.u8(school); sd.u32(cast); sd.u32(cd); sd.u32(cat); sd.u32(catcd)
        sd.f32(mnr); sd.f32(mxr); sd.u8(pt); sd.u32(cost); sd.i32(lo); sd.i32(hi); sd.u32(dur); sd.u32(tick)
        sd.i32(threat); sd.f32(radius); sd.u8(friendly); sd.u8(autoatk)
    sec["SPEL"] = sd.b

    quests = [(7, "Kobold Camp Cleanup", "Kobold vermin have been seen near the abbey. Thin their numbers.",
               "The abbey is safer already.", 2, 197, 0, 6, 5, "Kobold Vermin slain", 250, 100,
               [2589, 0, 0], [3, 0, 0])]
    q = Bin()
    q.u32(len(quests))
    for (qid, title, details, comp, lvl, giver, kind, target, count, text, xp, money, items3, counts3) in quests:
        q.u32(qid); q.s(title); q.s(details); q.s(comp); q.u16(lvl); q.u32(giver)
        q.u8(kind); q.u32(target); q.u16(count); q.s(text); q.u32(xp); q.u32(money)
        for i in items3:
            q.u32(i)
        for i in counts3:
            q.u16(i)
    sec["QUES"] = q.b

    bots = [
        ("Brom", 1, 1, 0, 1, 1, 0, 0, 0, 0, 10, 320, 100, 1, 49, [6603, 78, 355, 6673], 3.5),
        ("Elara", 1, 5, 1, 1, 1, 0, 0, 0, 1, 10, 240, 260, 0, 50, [585, 2050, 2061, 1243], 6.0),
        ("Mira", 7, 8, 1, 1, 1, 0, 0, 0, 3, 10, 200, 300, 0, 60, [133, 116, 2136], 6.0),
        ("Rik", 3, 4, 0, 1, 1, 0, 0, 0, 2, 10, 230, 100, 3, 51, [6603, 1752, 2098, 1766], 6.0),
    ]
    b = Bin()
    b.u8(len(bots))
    for (nm, race, cls, gender, skin, face, hs, hc, fh, role, lvl, hp, power, pt, disp, spl, follow) in bots:
        b.s(nm); b.u8(race); b.u8(cls); b.u8(gender); b.u8(skin); b.u8(face); b.u8(hs); b.u8(hc); b.u8(fh)
        b.u8(role); b.u16(lvl); b.u32(hp); b.u32(power); b.u8(pt); b.u32(disp); b.u8(len(spl))
        for s in spl:
            b.u32(s)
        eq = [0] * 19
        if role == 0:      # tank
            eq[15] = 25; eq[4] = 1001; eq[16] = 1003
        elif role in (1, 3):   # healer / caster
            eq[4] = 1004
        else:              # melee dps
            eq[15] = 1005; eq[4] = 1001
        for e in eq:
            b.u32(e)
        b.f32(follow)
    sec["BOTS"] = b.b

    host = Bin()
    pairs = [(1, 32), (32, 1), (1, 14), (14, 1)]
    host.u32(len(pairs))
    for a, bb in pairs:
        host.u32(a); host.u32(bb)
    sec["HOST"] = host.b
    return sec


# --------------------------------------------------------------------------- SQL import
SQL_TUPLE = re.compile(r"\(([^()]*)\)")


def split_sql_values(text):
    """Split a VALUES (...) , (...) body into lists of Python-ish values."""
    rows = []
    i = 0
    n = len(text)
    while i < n:
        if text[i] != "(":
            i += 1
            continue
        i += 1
        depth = 1
        cur = []
        in_str = False
        while i < n and depth:
            ch = text[i]
            if in_str:
                if ch == "\\" and i + 1 < n:
                    cur.append(text[i + 1])
                    i += 2
                    continue
                if ch == "'":
                    if i + 1 < n and text[i + 1] == "'":
                        cur.append("'")
                        i += 2
                        continue
                    in_str = False
                    i += 1
                    continue
                cur.append(ch)
                i += 1
                continue
            if ch == "'":
                in_str = True
                cur.append("\x00")  # marker: this value was a string
                i += 1
                continue
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    i += 1
                    break
            cur.append(ch)
            i += 1
        row = []
        val = ""
        was_str = False
        for ch in cur:
            if ch == ",":
                row.append((was_str, val.strip()))
                val, was_str = "", False
            else:
                if ch == "\x00":
                    was_str = True
                else:
                    val += ch
        row.append((was_str, val.strip()))
        out = []
        for is_str, v in row:
            if is_str:
                out.append(v)
            elif v.upper() == "NULL":
                out.append(None)
            else:
                try:
                    out.append(int(v))
                except ValueError:
                    try:
                        out.append(float(v))
                    except ValueError:
                        out.append(v)
        rows.append(out)
    return rows


# SQL tables consumed by this exporter. The scanner only materializes these to keep a 140 MB
# dump manageable; the full merged SQL remains in vanilla_source/ and turtle_source/.
WANTED_SQL_TABLES = {
    "creature_template", "creature", "creature_loot_template", "item_template",
    "creature_questrelation", "quest_template", "reference_loot_template",
    "areatrigger_teleport",
}

# The player's starting weapon/shirt and the four companions' fixed loadout are referenced by
# the BOTS section and by OfflineSession's starting profile. Keep their templates in every
# tile-scoped pack, otherwise the runtime cannot resolve those equipment entries.
SAMPLE_ITEM_ENTRIES = (25, 38, 2589, 750, 1001, 1002, 1003, 1004, 1005, 1006, 1007, 1008)


def _sql_statements(text):
    """Yield SQL statements, respecting quotes, backticks, comments and parentheses."""
    i, n = 0, len(text)
    while i < n:
        while i < n and text[i] in " \t\r\n":
            i += 1
        if i >= n:
            break
        if text.startswith("--", i):
            j = text.find("\n", i)
            i = n if j < 0 else j + 1
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            i = n if j < 0 else j + 2
            continue
        start = i
        in_str = in_bt = False
        depth = 0
        j = i
        while j < n:
            c = text[j]
            if in_str:
                if c == "\\":
                    j += 2
                    continue
                if c == "'":
                    if j + 1 < n and text[j + 1] == "'":
                        j += 2
                        continue
                    in_str = False
                j += 1
                continue
            if in_bt:
                if c == "`":
                    in_bt = False
                j += 1
                continue
            if c == "'":
                in_str = True
                j += 1
                continue
            if c == "`":
                in_bt = True
                j += 1
                continue
            if c == "-" and j + 1 < n and text[j + 1] == "-":
                k = text.find("\n", j)
                j = n if k < 0 else k + 1
                continue
            if c == "/" and j + 1 < n and text[j + 1] == "*":
                k = text.find("*/", j + 2)
                j = n if k < 0 else k + 2
                continue
            if c == "(":
                depth += 1
            elif c == ")":
                depth = max(0, depth - 1)
            elif c == ";" and depth == 0:
                j += 1
                break
            j += 1
        yield text[start:j]
        i = j


def _split_top_level(body, sep=","):
    out, cur = [], []
    depth = 0
    in_str = in_bt = False
    i = 0
    while i < len(body):
        c = body[i]
        if in_str:
            cur.append(c)
            if c == "\\" and i + 1 < len(body):
                cur.append(body[i + 1]); i += 2; continue
            if c == "'":
                if i + 1 < len(body) and body[i + 1] == "'":
                    cur.append("'"); i += 2; continue
                in_str = False
            i += 1
            continue
        if in_bt:
            cur.append(c)
            if c == "`": in_bt = False
            i += 1
            continue
        if c == "'": in_str = True; cur.append(c); i += 1; continue
        if c == "`": in_bt = True; cur.append(c); i += 1; continue
        if c == "(": depth += 1
        elif c == ")": depth = max(0, depth - 1)
        if c == sep and depth == 0:
            out.append("".join(cur).strip()); cur = []
        else:
            cur.append(c)
        i += 1
    if cur: out.append("".join(cur).strip())
    return out


def _create_columns(stmt):
    m = re.match(r"\s*CREATE\s+TABLE\s+(?:IF\s+NOT\s+EXISTS\s+)?`?(\w+)`?\s*\(", stmt, re.I)
    if not m:
        return None, None
    table = m.group(1).lower()
    open_at = stmt.find("(", m.end() - 1)
    depth, i = 0, open_at
    in_str = in_bt = False
    while i < len(stmt):
        c = stmt[i]
        if in_str:
            if c == "\\": i += 2; continue
            if c == "'": in_str = False
            i += 1; continue
        if in_bt:
            if c == "`": in_bt = False
            i += 1; continue
        if c == "'": in_str = True
        elif c == "`": in_bt = True
        elif c == "(": depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                body = stmt[open_at + 1:i]
                cols = []
                for part in _split_top_level(body):
                    pm = re.match(r"\s*`?([A-Za-z_]\w*)`?\s+", part)
                    if not pm: continue
                    name = pm.group(1)
                    if name.upper() in ("PRIMARY", "KEY", "UNIQUE", "CONSTRAINT", "INDEX", "FULLTEXT", "SPATIAL"):
                        continue
                    cols.append(name)
                return table, cols
        i += 1
    return table, []


def _value(v):
    if sqlexp is None:
        return str(v)
    if isinstance(v, sqlexp.Null):
        return None
    if isinstance(v, sqlexp.Literal):
        return v.this
    if isinstance(v, sqlexp.Neg):
        x = _value(v.this)
        try:
            return -x
        except Exception:
            return str(v)
    return str(v)


def _insert_rows(stmt, table_columns):
    m = re.match(r"\s*(?:INSERT(?:\s+IGNORE)?|REPLACE)\s+INTO\s+`?(\w+)`?\s*", stmt, re.I)
    if not m:
        return None, []
    table = m.group(1).lower()
    i = m.end()
    n = len(stmt)
    while i < n and stmt[i] in " \t\r\n": i += 1
    cols = None
    if i < n and stmt[i] == "(":
        depth, j = 0, i
        while j < n:
            if stmt[j] == "(": depth += 1
            elif stmt[j] == ")":
                depth -= 1
                if depth == 0:
                    cols = [c.strip().strip("`") for c in _split_top_level(stmt[i + 1:j])]
                    i = j + 1
                    break
            j += 1
    if cols is None:
        cols = table_columns.get(table)
    if not cols:
        return table, []
    if sqlglot is not None:
        try:
            parsed = sqlglot.parse_one(stmt, read="mysql")
            body = parsed.expression
            tuples = getattr(body, "expressions", None)
            if tuples and hasattr(tuples[0], "expressions"):
                rows = []
                for tup in tuples:
                    values = [_value(v) for v in tup.expressions]
                    if len(values) == len(cols):
                        rows.append(dict(zip(cols, values)))
                return table, rows
        except Exception:
            pass
    vm = re.search(r"\bVALUES\b", stmt[i:], re.I)
    if not vm:
        return table, []
    body = stmt[i + vm.end():]
    rows = []
    for values in split_sql_values(body):
        if len(values) != len(cols):
            continue
        rows.append(dict(zip(cols, values)))
    return table, rows


def load_sql_tables(directory):
    """Read the exporter's tables from MySQL/MariaDB dumps.

    Handles explicit column lists (Vanilla dumps) and positional INSERTs (Turtle/MariaDB base
    dumps), quoted semicolons inside names/details, backticks, multi-row VALUES and comments.
    """
    tables = {}
    table_columns = {}
    for fn in sorted(os.listdir(directory)):
        if not fn.lower().endswith(".sql"):
            continue
        path = os.path.join(directory, fn)
        text = open(path, "r", encoding="utf-8", errors="replace").read()
        for stmt in _sql_statements(text):
            head = stmt.lstrip()
            upper = head[:24].upper()
            if upper.startswith("CREATE TABLE"):
                table, cols = _create_columns(stmt)
                if table in WANTED_SQL_TABLES and cols:
                    table_columns[table] = cols
            elif upper.startswith("INSERT") or upper.startswith("REPLACE"):
                table, rows = _insert_rows(stmt, table_columns)
                if table in WANTED_SQL_TABLES and rows:
                    tables.setdefault(table, []).extend(rows)
    return tables


def get(row, *names, default=None):
    for n in names:
        for k, v in row.items():
            if k.lower() == n.lower() and v is not None:
                return v
    return default


def build_from_sql(tables, map_id, bounds, report, all_maps=False, streaming=False):
    sec = {}
    creatures = tables.get("creature_template", [])
    spawns = tables.get("creature", [])
    loot = tables.get("creature_loot_template", [])
    items = tables.get("item_template", [])
    questrel = tables.get("creature_questrelation", [])
    quests = tables.get("quest_template", [])

    # Creatures whose loot table is made only of reference rows cannot be rolled yet. Do not write
    # a loot id that the pack cannot resolve; the report keeps the reference-loot count.
    loot_ids = {}
    for row in loot:
        entry = int(get(row, "entry", "lootid", default=0) or 0)
        if not entry:
            continue
        mn = int(get(row, "mincountOrRef", "mincount", default=1) or 1)
        loot_ids[entry] = loot_ids.get(entry, False) or mn >= 0
    reference_only_loot = {entry for entry, usable in loot_ids.items() if not usable}
    missing_loot_ids = 0

    # A full world is far larger than the 3DS loader caps. When a tile rectangle is requested,
    # keep only the templates, loot, items and quests reachable from those spawns. The source
    # rows are filtered, never padded with substitutes.
    if bounds:
        scene_spawns = []
        for row in spawns:
            if int(get(row, "map", "Map", default=map_id) or map_id) != map_id:
                continue
            x = float(get(row, "position_x", "pos_x", default=0) or 0)
            y = float(get(row, "position_y", "pos_y", default=0) or 0)
            tx = 32.0 - y / 533.3333
            ty = 32.0 - x / 533.3333
            if bounds[0] <= tx <= bounds[2] and bounds[1] <= ty <= bounds[3]:
                scene_spawns.append(row)
        scene_entries = {int(get(r, "id", "entry", default=0) or 0) for r in scene_spawns}
        scene_entries.discard(0)
        spawns = scene_spawns
        creatures = [c for c in creatures
                     if int(get(c, "entry", default=0) or 0) in scene_entries]
        scene_loot = {int(get(c, "lootid", "loot_id", "LootId", default=0) or 0)
                      for c in creatures}
        scene_loot.discard(0)
        loot = [l for l in loot if int(get(l, "entry", default=0) or 0) in scene_loot]
        scene_items = {int(get(l, "item", default=0) or 0) for l in loot
                       if int(get(l, "mincountOrRef", "mincount", default=1) or 1) >= 0}
        scene_items.discard(0)
        scene_quests = {int(get(r, "quest", default=0) or 0) for r in questrel
                        if int(get(r, "id", "creature_id", default=0) or 0) in scene_entries}
        scene_quests.discard(0)
        quests = [q for q in quests
                  if int(get(q, "entry", default=0) or 0) in scene_quests]
        for q in quests:
            for n in range(1, 5):
                scene_items.add(int(get(q, f"ReqItemId{n}", f"req_item_id{n}", default=0) or 0))
                scene_items.add(int(get(q, f"RewItemId{n}", f"rew_item_id{n}", default=0) or 0))
            for n in range(1, 7):
                scene_items.add(int(get(q, f"RewChoiceItemId{n}", f"rew_choice_item_id{n}", default=0) or 0))
        scene_items.update(SAMPLE_ITEM_ENTRIES)
        scene_items.discard(0)
        items = [i for i in items
                 if int(get(i, "entry", "Entry", default=0) or 0) in scene_items]
        report["region_filter"] = (
            f"tiles {bounds[0]} {bounds[1]} {bounds[2]} {bounds[3]}: "
            f"{len(scene_spawns)} spawns, {len(creatures)} templates, {len(loot)} loot rows, "
            f"{len(items)} items, {len(quests)} quests")

    # ---- items used by loot and the four bots
    item_rows = []
    for row in items:
        entry = int(get(row, "entry", "Entry", default=0) or 0)
        if not entry:
            continue
        inv = int(get(row, "InventoryType", "inventory_type", default=0) or 0)
        dmg_min = float(get(row, "dmg_min1", "dmg_min", default=0) or 0)
        dmg_max = float(get(row, "dmg_max1", "dmg_max", default=0) or 0)
        stat_by_type = {}
        for n in range(1, 11):
            st = int(get(row, f"stat_type{n}", default=0) or 0)
            sv = int(get(row, f"stat_value{n}", default=0) or 0)
            if st:
                stat_by_type[st] = stat_by_type.get(st, 0) + sv
        item_cls = int(get(row, "class", "class_", default=2) or 2)
        item_rows.append(dict(
            entry=entry, name=str(get(row, "name", default=f"Item {entry}")),
            desc=str(get(row, "description", default="")),
            display=int(get(row, "displayid", "display_id", "DisplayInfoID", default=0) or 0),
            quality=int(get(row, "Quality", "quality", default=1) or 1),
            inv=inv, ilvl=int(get(row, "ItemLevel", "item_level", default=1) or 1),
            req=int(get(row, "RequiredLevel", "required_level", default=0) or 0),
            stack=int(get(row, "stackable", "max_stack", default=1) or 1),
            buy=int(get(row, "BuyPrice", "buy_price", default=0) or 0),
            sell=int(get(row, "SellPrice", "sell_price", default=0) or 0),
            armor=int(get(row, "armor", default=0) or 0),
            delay=int(get(row, "delay", "Delay", default=0) or 0),
            dmg_min=dmg_min, dmg_max=dmg_max,
            cls=item_cls,
            sub=int(get(row, "subclass", "subclass_", default=0) or 0),
            mask=int(get(row, "AllowableClass", "allowable_class", default=0) or 0),
            skill=int(get(row, "RequiredSkill", "required_skill", default=0) or 0),
            skill_rank=int(get(row, "RequiredSkillRank", "required_skill_rank", default=0) or 0),
            unique=int(get(row, "max_count", "maxcount", "unique", default=0) or 0),
            bind=int(get(row, "bonding", "bind_type", default=0) or 0),
            block=int(get(row, "block", default=0) or 0),
            st=(stat_by_type.get(4, 0), stat_by_type.get(3, 0), stat_by_type.get(7, 0),
                stat_by_type.get(5, 0), stat_by_type.get(6, 0))))
    known_items = {i["entry"] for i in item_rows}
    item_class = {i["entry"]: i["cls"] for i in item_rows}
    it = Bin()
    it.u32(len(item_rows))
    for i in item_rows:
        it.u32(i["entry"]); it.s(i["name"]); it.s(i["desc"]); it.u32(i["display"]); it.u32(i["quality"])
        it.u32(i["inv"]); it.u32(i["ilvl"]); it.u32(i["req"]); it.u32(max(1, i["stack"]))
        it.u32(i["buy"]); it.u32(i["sell"]); it.u32(i["armor"]); it.u32(i["delay"])
        it.f32(i["dmg_min"]); it.f32(i["dmg_max"]); it.u32(i["cls"]); it.u32(i["sub"])
        it.u32(i["mask"]); it.u32(i["skill"]); it.u32(i["skill_rank"]); it.u32(i["unique"])
        it.u32(i["bind"]); it.u32(i["block"])
        for v in i["st"]:
            it.i32(v)
        it.i32(0); it.i32(0)
    sec["ITEM"] = it.b

    # ---- creature templates
    templates = []
    for row in creatures:
        entry = int(get(row, "entry", default=0) or 0)
        if not entry:
            continue
        mn = int(get(row, "minlevel", "min_level", "level_min", default=1) or 1)
        mx = int(get(row, "maxlevel", "max_level", "level_max", default=mn) or mn)
        hp = int(get(row, "minhealth", "health_min", "MinLevelHealth", default=0) or 0)
        if not hp:
            hp = int(get(row, "maxhealth", "health_max", "MaxLevelHealth", default=100) or 100)
        mana = int(get(row, "minmana", "mana_min", "MinLevelMana", default=0) or 0)
        dmg_min = int(float(get(row, "mindmg", "dmg_min", "MinMeleeDmg", default=2) or 2))
        dmg_max = int(math.ceil(float(get(row, "maxdmg", "dmg_max", "MaxMeleeDmg", default=4) or 4)))
        if dmg_max < dmg_min:
            dmg_max = dmg_min
        creature_loot = int(get(row, "lootid", "loot_id", "LootId", default=0) or 0)
        if creature_loot and creature_loot not in loot_ids:
            creature_loot = 0
            missing_loot_ids += 1
        if creature_loot in reference_only_loot:
            creature_loot = 0
        templates.append(dict(
            entry=entry, name=str(get(row, "name", default=f"Creature {entry}") or f"Creature {entry}"),
            subname=str(get(row, "subname", default="") or ""),
            display=int(get(row, "display_id1", "displayid", "modelid1", "ModelId1", default=0) or 0),
            minlvl=mn, maxlvl=mx,
            faction=int(get(row, "faction", "faction_a", "FactionAlliance", "FactionHorde", default=0) or 0),
            hp=max(1, hp), armor=int(get(row, "armor", default=0) or 0),
            xp=0,
            dmg_min=max(1, dmg_min), dmg_max=max(1, dmg_max),
            attack=int(get(row, "baseattacktime", "attack_time", "MeleeBaseAttackTime", default=2000) or 2000),
            pt=0, power=mana,
            rank=int(get(row, "rank", default=0) or 0),
            ctype=int(get(row, "type", "creature_type", "CreatureType", default=7) or 7),
            npc=int(get(row, "npcflag", "npc_flags", "NpcFlags", default=0) or 0),
            scale=float(get(row, "scale", default=1.0) or 1.0),
            speed=float(get(row, "speed_run", "SpeedRun", default=1.14286) or 1.14286) * 7.0,
            aggro=float(get(row, "aggro_range", "detection_range", "DetectionRange", default=12.0) or 12.0),
            reach=1.5, bound=0.5,
            loot=creature_loot,
            abilities=[]))
    known_creatures = {t["entry"] for t in templates}
    if missing_loot_ids:
        report["warn"].append(f"{missing_loot_ids} creature templates had a loot id with no table; loot cleared")
    cb = Bin()
    cb.u32(len(templates))
    for t in templates:
        cb.u32(t["entry"]); cb.s(t["name"]); cb.s(t["subname"]); cb.u32(t["display"])
        cb.u16(t["minlvl"]); cb.u16(t["maxlvl"]); cb.u32(t["faction"]); cb.u32(t["hp"])
        cb.u32(t["armor"]); cb.u32(t["xp"]); cb.u16(t["dmg_min"]); cb.u16(t["dmg_max"])
        cb.u32(t["attack"]); cb.u8(t["pt"]); cb.u32(t["power"]); cb.u8(t["rank"]); cb.u8(t["ctype"])
        cb.u32(t["npc"]); cb.f32(t["scale"]); cb.f32(t["speed"]); cb.f32(t["aggro"])
        cb.f32(t["reach"]); cb.f32(t["bound"]); cb.u32(t["loot"]); cb.u8(0)
    sec["CREA"] = cb.b

    # ---- spawns (optionally clipped to a tile rectangle: 64 tiles per continent)
    sp_rows = []                 # legacy v2 list: the start map only
    spawn_records = []           # v3: every selected map, with its map id
    synthetic_guids = 0
    for row in spawns:
        entry = int(get(row, "id", "entry", default=0) or 0)
        if entry not in known_creatures:
            report["warn"].append(f"spawn references unknown creature template {entry}")
            continue
        row_map = int(get(row, "map", "Map", default=map_id) or map_id)
        if not all_maps and row_map != map_id:
            continue
        x = float(get(row, "position_x", "pos_x", default=0) or 0)
        y = float(get(row, "position_y", "pos_y", default=0) or 0)
        z = float(get(row, "position_z", "pos_z", default=0) or 0)
        o = float(get(row, "orientation", default=0) or 0)
        if bounds:
            tx = 32.0 - y / 533.3333
            ty = 32.0 - x / 533.3333
            if not (bounds[0] <= tx <= bounds[2] and bounds[1] <= ty <= bounds[3]):
                continue
        respawn = int(get(row, "spawntimesecs", "spawntimesecsmin", "spawntime", default=25) or 25) * 1000
        guid = int(get(row, "guid", "Guid", default=0) or 0)
        if not guid:
            guid = 0x40000000 | (len(spawn_records) + 1)
            synthetic_guids += 1
        rec = (guid, entry, row_map, x, y, z, o, max(5000, respawn))
        spawn_records.append(rec)
        if row_map == map_id:
            sp_rows.append(rec)
    if synthetic_guids:
        report["warn"].append(f"{synthetic_guids} spawns had no guid; stable synthetic ids were used")
    spb = Bin()
    spb.u32(len(sp_rows))
    for (_guid, entry, _map, x, y, z, o, respawn) in sp_rows:
        spb.u32(entry); spb.f32(x); spb.f32(y); spb.f32(z); spb.f32(o); spb.u32(respawn); spb.u8(0)
    sec["SPWN"] = spb.b
    report["spawn_records"] = spawn_records
    report["spawn_count_all_maps"] = len(spawn_records)

    # ---- loot tables
    by_table = {}
    for row in loot:
        entry = int(get(row, "entry", "lootid", default=0) or 0)
        item = int(get(row, "item", "Item", default=0) or 0)
        if not entry or not item:
            continue
        mn = int(get(row, "mincountOrRef", "mincount", default=1) or 1)
        if mn < 0:
            report.setdefault("reference_loot", 0)
            report["reference_loot"] += 1
            continue
        if item not in known_items:
            report["warn"].append(f"loot {entry} references unknown item {item}")
            continue
        chance = float(get(row, "ChanceOrQuestChance", "chance", default=0) or 0)
        mx = int(get(row, "maxcount", default=mn) or mn)
        cls = item_class.get(item, 2)
        if chance < 0:
            cat = 1                      # quest drop
        elif cls in (2, 4):
            cat = 0                      # equipment (the only category the rate scales)
        elif cls == 7:
            cat = 2                      # trade goods / materials
        elif cls in (0, 9):
            cat = 3                      # consumable
        else:
            cat = 2
        by_table.setdefault(entry, []).append((item, int(abs(chance) * 100), max(1, mn), max(1, mx), cat))
    lb = Bin()
    lb.u32(len(by_table))
    for lid, items_ in sorted(by_table.items()):
        lb.u32(lid); lb.u32(0); lb.u32(30); lb.u16(len(items_))
        for (item, chance, mn, mx, cat) in items_:
            lb.u32(item); lb.u16(min(10000, chance)); lb.u16(mn); lb.u16(mx); lb.u8(cat)
    sec["LOOT"] = lb.b

    # ---- quests (kill/collect objectives only)
    qrows = []
    for row in quests:
        qid = int(get(row, "entry", default=0) or 0)
        if not qid:
            continue
        giver = 0
        for rel in questrel:
            if int(get(rel, "quest", default=0) or 0) == qid:
                giver = int(get(rel, "id", "creature_id", default=0) or 0)
                break
        req_creature = int(get(row, "ReqCreatureOrGOId1", "req_creature_or_go_id1", default=0) or 0)
        req_item = int(get(row, "ReqItemId1", "req_item_id1", default=0) or 0)
        if req_creature:
            target = abs(req_creature)
            if target not in known_creatures:
                report["warn"].append(f"quest {qid}: target {target} is not a creature template; skipped")
                continue
            kind = 0
            text = str(get(row, "ObjectiveText1", default="") or "slain")
        elif req_item:
            target = req_item
            kind = 1
            text = str(get(row, "ObjectiveText1", default="") or "collected")
        else:
            continue
        count = int(get(row, "ReqCreatureOrGOCount1", "req_creature_or_go_count1",
                        "ReqItemCount1", "req_item_count1", default=1) or 1)
        qrows.append(dict(id=qid, title=str(get(row, "Title", default=f"Quest {qid}")),
                          details=str(get(row, "Details", default="")),
                          comp=str(get(row, "CompletionText", "EndText", "OfferRewardText", default="")),
                          level=int(get(row, "QuestLevel", "quest_level", default=1) or 1),
                          giver=giver, kind=kind, target=target, count=count, text=text,
                          xp=int(get(row, "RewardXP", "RewXP", "reward_xp", default=0) or 0),
                          money=max(0, int(get(row, "RewardMoney", "RewOrReqMoney", "reward_money", default=0) or 0)),
                          items=[int(get(row, f"RewardItem{i}", f"RewItemId{i}", default=0) or 0) for i in (1, 2, 3)],
                          counts=[int(get(row, f"RewardAmount{i}", f"RewItemCount{i}", default=1) or 1) for i in (1, 2, 3)]))
    qb = Bin()
    qb.u32(len(qrows))
    for q in qrows:
        qb.u32(q["id"]); qb.s(q["title"]); qb.s(q["details"]); qb.s(q["comp"]); qb.u16(q["level"])
        qb.u32(q["giver"]); qb.u8(q["kind"]); qb.u32(q["target"]); qb.u16(q["count"]); qb.s(q["text"])
        qb.u32(q["xp"]); qb.u32(q["money"])
        for i in q["items"]:
            qb.u32(i)
        for i in q["counts"]:
            qb.u16(i)
    sec["QUES"] = qb.b
    if report.get("region_filter"):
        report["region_filter"] += f"; exported {len(qrows)} quests with objective 1"

    # ---- spells: the documented supported subset (same ids as the sample)
    sample = build_sample()
    sec["SPEL"] = sample["SPEL"]
    sec["BOTS"] = retarget_bots(sample["BOTS"], {i["entry"] for i in item_rows})
    sec["ATRP"] = build_teleports(tables)
    report["teleports"] = len(tables.get("areatrigger_teleport", []))
    report["teleport_maps"] = sorted({int(get(r, "target_map", default=0) or 0)
                                      for r in tables.get("areatrigger_teleport", [])})

    # ---- info from the spawn point
    spawn_x = spawn_y = spawn_z = 0.0
    spawn_o = 0.0
    if sp_rows:
        spawn_x, spawn_y, spawn_z, spawn_o = sp_rows[0][1], sp_rows[0][2], sp_rows[0][3], sp_rows[0][4]
    info = Bin()
    info.u32(map_id); info.u32(0)
    info.f32(spawn_x); info.f32(spawn_y); info.f32(spawn_z); info.f32(spawn_o)
    info.s(f"map {map_id}, {len(spawn_records)} spawns")
    sec["INFO"] = info.b
    sec["HOST"] = build_sample()["HOST"]
    report["counts"] = dict(items=len(item_rows), creatures=len(templates), spawns=len(sp_rows),
                            loot=len(by_table), quests=len(qrows))
    report["caps"] = dict(creatures=4096, spawns=16384, loot=4096, items=8192, quests=2048)
    if not streaming:
        for name in ("creatures", "spawns", "loot", "items", "quests"):
            if report["counts"][name] > report["caps"][name]:
                report["warn"].append(
                    f"pack {name} {report['counts'][name]} exceeds loader cap {report['caps'][name]}; "
                    "use --tiles to export a loadable zone subset")
    return sec


def retarget_bots(bots, item_entries):
    """Keep the fixed PartyBot templates but clear equipment the real item catalog does not contain.

    The sample pack's item ids are not all present in classicdb/Turtle. Leaving them in produced
    validation errors and unresolved gear; zero means "no item", never an invented template.
    """
    data = bytes(bots)
    pos = 0
    def u8():
        nonlocal pos
        v = data[pos]; pos += 1; return v
    def u16():
        nonlocal pos
        v = struct.unpack_from("<H", data, pos)[0]; pos += 2; return v
    def u32():
        nonlocal pos
        v = struct.unpack_from("<I", data, pos)[0]; pos += 4; return v
    def f32():
        nonlocal pos
        v = struct.unpack_from("<f", data, pos)[0]; pos += 4; return v
    def string():
        nonlocal pos
        n = u16(); s = data[pos:pos + n]; pos += n; return s
    out = Bin()
    count = u8(); out.u8(count)
    for _ in range(count):
        nm = string(); out.s(nm.decode("utf-8", "replace"))
        for _k in range(8):          # race, class, gender, skin, face, hair style, hair colour, facial hair
            out.u8(u8())
        out.u8(u8())                 # role
        out.u16(u16())               # level
        out.u32(u32()); out.u32(u32())  # hp, power
        out.u8(u8())                 # power type
        out.u32(u32())               # display id
        spell_count = u8(); out.u8(spell_count)
        spells = [u32() for _x in range(spell_count)]
        for s in spells:
            out.u32(s)
        eq = [u32() for _x in range(19)]
        for e in eq:
            out.u32(e if e in item_entries else 0)
        out.f32(f32())
    return bytes(out.b)


# --------------------------------------------------------------------------- v3 regions
def build_teleports(tables):
    """AreaTrigger teleports: id -> target map/position, used by CMSG_AREATRIGGER."""
    by_id = {}
    for row in tables.get("areatrigger_teleport", []):
        tid = int(get(row, "id", default=0) or 0)
        target = int(get(row, "target_map", default=0) or 0)
        if not tid:
            continue
        by_id[tid] = dict(
            id=tid, map=target,
            x=float(get(row, "target_position_x", default=0) or 0),
            y=float(get(row, "target_position_y", default=0) or 0),
            z=float(get(row, "target_position_z", default=0) or 0),
            o=float(get(row, "target_orientation", default=0) or 0),
            level=int(get(row, "required_level", default=0) or 0),
            item=int(get(row, "required_item", default=0) or 0),
            item2=int(get(row, "required_item2", default=0) or 0),
            quest=int(get(row, "required_quest_done", default=0) or 0))
    b = Bin()
    b.u32(len(by_id))
    for tid in sorted(by_id):
        t = by_id[tid]
        b.u32(t["id"]); b.u32(t["map"])
        b.f32(t["x"]); b.f32(t["y"]); b.f32(t["z"]); b.f32(t["o"])
        b.u16(t["level"]); b.u16(0)
        b.u32(t["item"]); b.u32(t["item2"]); b.u32(t["quest"])
    return bytes(b.b)


def _spawn_tile(x, y):
    tx = int(math.floor(32.0 - y / 533.3333))
    ty = int(math.floor(32.0 - x / 533.3333))
    return max(0, min(63, tx)), max(0, min(63, ty))


def _entry_zone_map(tables):
    """Approximate a zone id for each creature entry from the zones of its quests.

    This uses only imported SQL data: quest_template.ZoneOrSort for quests whose giver is the
    creature. It is a server-side fallback; the client's exact zone comes from areas_<map>.bin.
    """
    zones = {}
    for row in tables.get("quest_template", []):
        qid = int(get(row, "entry", "Entry", default=0) or 0)
        zone = int(get(row, "ZoneOrSort", "zone_or_sort", default=0) or 0)
        if qid > 0 and zone > 0:
            zones[qid] = zone
    by_entry = {}
    for row in tables.get("creature_questrelation", []):
        entry = int(get(row, "id", "creature_id", default=0) or 0)
        qid = int(get(row, "quest", default=0) or 0)
        zone = zones.get(qid)
        if entry and zone:
            by_entry.setdefault(entry, {}).setdefault(zone, 0)
            by_entry[entry][zone] += 1
    return by_entry


def build_region_pack(tables, spawn_records, map_id, region_tiles, zone_overrides, compress_regions, report):
    """Split spawns into v3 region blocks and return (SPWN container, RIDX, region metadata)."""
    region_tiles = max(1, min(64, int(region_tiles)))
    by_entry = _entry_zone_map(tables)
    groups = {}
    for (guid, entry, mp, x, y, z, o, respawn) in spawn_records:
        tx, ty = _spawn_tile(x, y)
        rx, ry = tx // region_tiles, ty // region_tiles
        groups.setdefault((mp, rx, ry), []).append((guid, entry, mp, x, y, z, o, respawn))

    container = bytearray()
    index = Bin()
    index.u32(2)                       # region index version 2: map id per region
    index.u32(region_tiles)
    index.u32(map_id)
    index.u32(len(groups))
    meta = []
    for (mp, rx, ry), rows in sorted(groups.items()):
        rows.sort(key=lambda r: r[0])
        zones = {}
        for (_g, entry, _mp, _x, _y, _z, _o, _r) in rows:
            for zone, count in by_entry.get(entry, {}).items():
                zones[zone] = zones.get(zone, 0) + count
        zone_id = max(zones, key=lambda z: (zones[z], -z)) if zones else 0
        override = (zone_overrides.get(f"{mp}:{rx},{ry}") or
                    zone_overrides.get(f"{mp}:{rx}:{ry}") or
                    zone_overrides.get(f"{rx},{ry}") or
                    zone_overrides.get(f"{rx}:{ry}"))
        if override is not None:
            zone_id = int(override)

        block = Bin()
        block.u32(len(rows))
        for (guid, entry, _mp, x, y, z, o, respawn) in rows:
            block.u32(guid); block.u32(entry)
            block.f32(x); block.f32(y); block.f32(z); block.f32(o)
            block.u32(respawn); block.u16(0); block.u16(0)
        raw = bytes(block.b)
        stored = zlib.compress(raw, 9) if compress_regions else raw
        offset = len(container)
        container += stored

        tx0, ty0 = rx * region_tiles, ry * region_tiles
        tx1, ty1 = tx0 + region_tiles - 1, ty0 + region_tiles - 1
        min_y = (32.0 - (tx1 + 1)) * 533.3333
        max_y = (32.0 - tx0) * 533.3333
        min_x = (32.0 - (ty1 + 1)) * 533.3333
        max_x = (32.0 - ty0) * 533.3333
        region_id = mp * 65536 + rx * 256 + ry
        index.u32(region_id); index.u32(mp); index.u32(zone_id)
        index.u16(tx0); index.u16(ty0); index.u16(tx1); index.u16(ty1)
        index.f32(min_x); index.f32(min_y); index.f32(max_x); index.f32(max_y)
        index.u32(len(rows)); index.u32(offset); index.u32(len(stored))
        index.u8(1 if compress_regions else 0); index.u8(0); index.u8(0); index.u8(0)
        meta.append(dict(id=region_id, map=mp, rx=rx, ry=ry, zone=zone_id, tx0=tx0, ty0=ty0,
                         tx1=tx1, ty1=ty1, spawns=len(rows), bytes=len(stored),
                         min_x=min_x, min_y=min_y, max_x=max_x, max_y=max_y))
    report["regions"] = meta
    report["region_tiles"] = region_tiles
    return bytes(container), bytes(index.b), meta


def read_v3_spawns(sections, report=None):
    """Expand RIDX/SPWN region blocks for PC-side validation and reporting."""
    if "RIDX" not in sections or "SPWN" not in sections:
        raise ValueError("v3 pack has no RIDX/SPWN")
    raw = sections["RIDX"]
    pos = 0
    def u32():
        nonlocal pos
        v = struct.unpack_from("<I", raw, pos)[0]
        pos += 4
        return v
    def u16():
        nonlocal pos
        v = struct.unpack_from("<H", raw, pos)[0]
        pos += 2
        return v
    version, region_tiles, map_id, count = u32(), u32(), u32(), u32()
    if version not in (1, 2) or count > 4096:
        raise ValueError("bad RIDX header")
    out = []
    regions = []
    for _ in range(count):
        rid = u32()
        mp = u32() if version >= 2 else map_id
        zone = u32()
        tx0, ty0, tx1, ty1 = u16(), u16(), u16(), u16()
        _minx, _miny, _maxx, _maxy = struct.unpack_from("<ffff", raw, pos); pos += 16
        spawn_count, off, size = u32(), u32(), u32()
        codec = raw[pos]; pos += 4
        body = sections["SPWN"][off:off + size]
        if codec == 1:
            body = zlib.decompress(body)
        if len(body) < 4:
            raise ValueError(f"region {rid} block is short")
        n = struct.unpack_from("<I", body, 0)[0]
        if n != spawn_count or 4 + n * 32 != len(body):
            raise ValueError(f"region {rid} block size mismatch")
        for i in range(n):
            base = 4 + i * 32
            guid, entry = struct.unpack_from("<II", body, base)
            x, y, z, o = struct.unpack_from("<ffff", body, base + 8)
            respawn = struct.unpack_from("<I", body, base + 24)[0]
            out.append((entry, x, y, z, o, respawn))
        regions.append(dict(id=rid, map=mp, zone=zone, spawns=n, bytes=size, offset=off))
    if report is not None:
        report["regions"] = regions
        report["region_tiles"] = region_tiles
        report["region_count"] = count
    return out


# --------------------------------------------------------------------------- validation
def validate_sections(sec, report, version=2):
    """Independent referential-integrity pass over a written pack (the --verify mode)."""
    if "META" in sec:
        try:
            meta = read_meta(sec["META"])
            report["meta"] = meta
            if meta["profile_id"] not in ("vanilla", "turtle"):
                report["errors"].append(f"META: unknown profile '{meta['profile_id']}'")
            if meta["metadata_version"] < 1:
                report["errors"].append("META: metadata_version must be >= 1")
            if not meta["source_core"]:
                report["errors"].append("META: source_core is empty")
        except Exception as exc:
            report["errors"].append(f"META: malformed ({exc})")
    elif version >= 2:
        report["errors"].append("META: v2 pack has no META section")
    class Cur:
        def __init__(self, b):
            self.b = b
            self.p = 0

        def take(self, fmt, n):
            v = struct.unpack_from(fmt, self.b, self.p)
            self.p += n
            return v

        def u8(self):
            return self.take("<B", 1)[0]

        def u16(self):
            return self.take("<H", 2)[0]

        def u32(self):
            return self.take("<I", 4)[0]

        def i32(self):
            return self.take("<i", 4)[0]

        def f32(self):
            return self.take("<f", 4)[0]

        def s(self):
            n = self.u16()
            raw = self.b[self.p:self.p + n]
            self.p += n
            return raw.decode("utf-8", "replace")

    creatures = {}
    c = Cur(sec["CREA"])
    n = c.u32()
    for _ in range(n):
        entry = c.u32()
        name = c.s()
        c.s()
        c.u32(); c.u16(); c.u16(); c.u32(); c.u32(); c.u32(); c.u32(); c.u16(); c.u16(); c.u32()
        c.u8(); c.u32(); c.u8(); c.u8(); c.u32()
        for _ in range(5):
            c.f32()
        loot_id = c.u32()
        ac = c.u8()
        abilities = [c.u32() for _ in range(ac)]
        creatures[entry] = dict(name=name, abilities=abilities, loot=loot_id)

    spawns = 0
    loot_ids = set()
    sp = Cur(sec["SPWN"])
    n = sp.u32()
    for _ in range(n):
        entry = sp.u32()
        for _ in range(4):
            sp.f32()
        sp.u32(); sp.u8()
        spawns += 1
        if entry not in creatures:
            report["errors"].append(f"SPWN: unknown creature {entry}")

    items = set()
    it = Cur(sec["ITEM"]) if "ITEM" in sec else None
    if it:
        n = it.u32()
        for _ in range(n):
            entry = it.u32()
            it.s(); it.s()
            for _ in range(10):
                it.u32()
            for _ in range(2):
                it.f32()
            it.u32(); it.u32()
            if version >= 2:
                for _ in range(6):
                    it.u32()
                for _ in range(5):
                    it.i32()
                it.i32(); it.i32()
            items.add(entry)

    if "LOOT" in sec:
        lb = Cur(sec["LOOT"])
        n = lb.u32()
        for _ in range(n):
            lid = lb.u32()
            lb.u32(); lb.u32()
            c2 = lb.u16()
            for _ in range(c2):
                item = lb.u32()
                lb.u16(); lb.u16(); lb.u16()
                if version >= 2:
                    lb.u8()
                if item not in items:
                    report["errors"].append(f"LOOT {lid}: unknown item {item}")
            loot_ids.add(lid)

    for entry, cr in creatures.items():
        if cr["loot"] and cr["loot"] not in loot_ids:
            report["errors"].append(f"CREA {entry}: loot table {cr['loot']} is missing")

    spells = set()
    sb = Cur(sec["SPEL"])
    n = sb.u32()
    for _ in range(n):
        sid = sb.u32()
        sb.s()
        sb.u8(); sb.u8()
        for _ in range(4):
            sb.u32()
        sb.f32(); sb.f32()
        sb.u8()
        sb.u32()
        sb.i32(); sb.i32()
        sb.u32(); sb.u32(); sb.i32(); sb.f32()
        sb.u8(); sb.u8()
        spells.add(sid)
    for entry, cr in creatures.items():
        for a in cr["abilities"]:
            if a and a not in spells:
                report["errors"].append(f"CREA {entry}: unknown ability {a}")

    bb = Cur(sec["BOTS"])
    nb = bb.u8()
    for _ in range(nb):
        nm = bb.s()
        for _ in range(9):
            bb.u8()
        bb.u16(); bb.u32(); bb.u32(); bb.u8(); bb.u32()
        sc = bb.u8()
        bs = [bb.u32() for _ in range(sc)]
        for _ in range(19):
            bb.u32()
        bb.f32()
        for s in bs:
            if s not in spells:
                report["errors"].append(f"BOTS {nm}: unknown spell {s}")

    previous_counts = report.get("counts") or {}
    report["counts"] = dict(creatures=len(creatures), spawns=spawns, items=len(items), spells=len(spells), bots=nb)
    if "quests" in previous_counts:
        report["counts"]["quests"] = previous_counts["quests"]


def write_report(path, report):
    lines = ["offline world pack report", "==========================", ""]
    if report.get("counts"):
        lines.append("counts: " + ", ".join(f"{k}={v}" for k, v in report["counts"].items()))
    if report.get("profile"):
        lines.append(f"profile: {report['profile']}")
    if report.get("meta"):
        m = report["meta"]
        lines.append(f"meta: profile={m['profile_id']} core={m['source_core']} revision={m['source_revision']} "
                     f"fingerprint={m['source_fingerprint']:08x} flags={m['feature_flags']}")
    if report.get("region_filter"):
        lines.append(f"region: {report['region_filter']}")
    if report.get("region_count") is not None:
        lines.append(f"regions: {report['region_count']} blocks of {report.get('region_tiles', 0)} tiles, "
                     f"{report.get('region_spawns', 0)} spawns, {report.get('region_zones', 0)} zone ids"
                     + (f", {report['region_maps']} maps" if report.get("region_maps") else ""))
    if report.get("spawn_bytes") is not None:
        lines.append(f"region block bytes: {report['spawn_bytes']}")
    if report.get("teleports") is not None:
        lines.append(f"area-trigger teleports: {report['teleports']}")
    if report.get("maps") is not None:
        lines.append("spawn maps: " + ", ".join(str(m) for m in report["maps"]))
    if report.get("teleport_maps") is not None:
        lines.append("teleport target maps: " + ", ".join(str(m) for m in report["teleport_maps"]))
    lines.append("")
    lines.append(f"errors: {len(report['errors'])}")
    lines += ["  " + e for e in report["errors"][:200]]
    lines.append(f"warnings: {len(report['warn'])}")
    if report.get("caps") and report.get("counts"):
        over = [f"{k}={report['counts'][k]}/{report['caps'][k]}"
                for k in ("creatures", "spawns", "loot", "items", "quests")
                if report["counts"].get(k, 0) > report["caps"][k]]
        if over:
            lines.append("loader caps exceeded: " + ", ".join(over))
    if report.get("reference_loot"):
        lines.append(f"reference loot rows skipped (mincountOrRef<0): {report['reference_loot']}")
    if report["warn"]:
        unknown_items = sum(1 for w in report["warn"] if "unknown item" in w)
        unknown_creatures = sum(1 for w in report["warn"] if "unknown creature" in w)
        unknown_abilities = sum(1 for w in report["warn"] if "unknown ability" in w)
        other = len(report["warn"]) - unknown_items - unknown_creatures - unknown_abilities
        lines.append(f"warning categories: unknown item={unknown_items}, unknown creature={unknown_creatures}, "
                     f"unknown ability={unknown_abilities}, other={other}")
    lines += ["  " + w for w in report["warn"][:200]]
    if report.get("schema_missing"):
        lines.append("missing mapped columns (exporter defaults are used, no values invented):")
        for table, fields in sorted(report["schema_missing"].items()):
            lines.append(f"  {table}: {', '.join(fields)}")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    return report["errors"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sample", metavar="OUT", help="write the built-in sample pack")
    ap.add_argument("--sql", metavar="DIR", help="directory with vMaNGOS/CMaNGOS SQL dumps")
    ap.add_argument("--out", metavar="OUT")
    ap.add_argument("--map", type=int, default=0)
    ap.add_argument("--tiles", type=float, nargs=4, metavar=("X0", "Y0", "X1", "Y1"))
    ap.add_argument("--compress", action="store_true")
    ap.add_argument("--report", metavar="FILE")
    ap.add_argument("--verify", metavar="PACK", help="re-read a pack and validate it")
    ap.add_argument("--profile", choices=("vanilla", "turtle"), default="vanilla")
    ap.add_argument("--synthetic", action="store_true", help="explicitly label a Turtle sample as synthetic")
    ap.add_argument("--revision", default="", help="optional source database/core revision")
    ap.add_argument("--pack-version", type=int, choices=(2, 3), default=None,
                    help="W3DO version; default 3 for --sql, 2 for --sample")
    ap.add_argument("--region-tiles", type=int, default=2,
                    help="v3 region edge in terrain tiles (default 2, i.e. 1066 yd)")
    ap.add_argument("--all-maps", action="store_true",
                    help="v3: include spawns from every map (cross-map teleports); INFO starts at --map")
    ap.add_argument("--zone-map", metavar="FILE",
                    help="optional JSON map of region 'rx,ry' to zoneId overrides")
    args = ap.parse_args()
    pack_version = args.pack_version or (2 if args.sample else 3)

    if args.verify:
        version, sec = read_pack(args.verify)
        report = {"errors": [], "warn": []}
        missing = [t for t in ("INFO", "CREA", "SPWN", "BOTS") if t not in sec]
        report["errors"] += [f"missing section {t}" for t in missing]
        if not missing:
            if version >= 3:
                try:
                    spawns_v3 = read_v3_spawns(sec, report)
                except Exception as exc:
                    report["errors"].append(f"RIDX: {exc}")
                    spawns_v3 = []
                if spawns_v3 or not report["errors"]:
                    flat = Bin()
                    flat.u32(len(spawns_v3))
                    for (entry, x, y, z, o, respawn) in spawns_v3:
                        flat.u32(entry); flat.f32(x); flat.f32(y); flat.f32(z)
                        flat.f32(o); flat.u32(respawn); flat.u8(0)
                    sec = dict(sec)
                    sec["SPWN"] = bytes(flat.b)
                    validate_sections(sec, report, 2)
            else:
                validate_sections(sec, report, version)
        if report.get("meta"):
            report["profile"] = report["meta"]["profile_id"]
        errs = write_report(args.verify + ".report.txt", report)
        print(f"verified {args.verify} (version {version}): {len(errs)} errors")
        return 1 if errs else 0

    out = args.out or (args.sample if args.sample else None)
    if not out:
        ap.error("either --sample OUT or --sql DIR --out OUT is required")
    report = {"errors": [], "warn": [], "profile": args.profile}
    if args.sample:
        if args.profile == "turtle" and not args.synthetic:
            ap.error("a Turtle-labelled sample is synthetic: pass --synthetic explicitly")
        sec = build_sample(args.profile, args.synthetic)
        report["counts"] = dict(creatures=5, spawns=11, items=12, spells=15, quests=1)
        pack_version = args.pack_version or 2
        if pack_version >= 3:
            raw = bytes(sec["SPWN"])
            n = struct.unpack_from("<I", raw, 0)[0]
            records = []
            for i in range(n):
                base = 4 + i * 25
                entry = struct.unpack_from("<I", raw, base)[0]
                x, y, z, o = struct.unpack_from("<ffff", raw, base + 4)
                respawn = struct.unpack_from("<I", raw, base + 20)[0]
                records.append((i + 1, entry, args.map, x, y, z, o, respawn))
            container, index, regions = build_region_pack({}, records, args.map, args.region_tiles,
                                                           {}, args.compress, report)
            sec["SPWN"] = container
            sec["RIDX"] = index
            report["region_count"] = len(regions)
            report["region_spawns"] = sum(r["spawns"] for r in regions)
            report["spawn_bytes"] = len(container)
    else:
        raw_tables = load_sql_tables(args.sql)
        if not raw_tables:
            ap.error(f"no SQL tables found in {args.sql}")
        adapter = get_adapter(args.profile)
        try:
            tables = adapter.normalize(raw_tables)
        except AdapterError as exc:
            ap.error(str(exc))
        for required in ("creature_template", "creature"):
            if required not in tables:
                report["warn"].append(f"table '{required}' not found: that section will be empty")
        report["schema_missing"] = adapter.validate_columns(tables)
        sec = build_from_sql(tables, args.map, args.tiles, report, args.all_maps, pack_version >= 3)
        sec["META"] = meta_body(args.profile, adapter.source_family, args.revision)
        if pack_version >= 3:
            zone_overrides = {}
            if args.zone_map:
                loaded = json.loads(open(args.zone_map, "r", encoding="utf-8").read())
                zone_overrides = loaded.get("regions", loaded)
            spawn_records = report.pop("spawn_records", [])
            container, index, regions = build_region_pack(
                tables, spawn_records, args.map, args.region_tiles, zone_overrides,
                args.compress, report)
            sec["SPWN"] = container
            sec["RIDX"] = index
            report["region_count"] = len(regions)
            report["region_spawns"] = sum(r["spawns"] for r in regions)
            report["spawn_bytes"] = len(container)
            report["region_zones"] = len({r["zone"] for r in regions if r["zone"]})
            report["region_maps"] = len({r["map"] for r in regions})
            report["maps"] = sorted({r["map"] for r in regions})
            report["counts"]["spawns"] = len(spawn_records)
    write_pack(out, sec, compress=args.compress, version=pack_version,
               no_compress=("SPWN",) if pack_version >= 3 else ())
    version, back = read_pack(out)
    if version >= 3:
        spawns_v3 = read_v3_spawns(back, report)
        flat = Bin()
        flat.u32(len(spawns_v3))
        for (entry, x, y, z, o, respawn) in spawns_v3:
            flat.u32(entry); flat.f32(x); flat.f32(y); flat.f32(z)
            flat.f32(o); flat.u32(respawn); flat.u8(0)
        back = dict(back)
        back["SPWN"] = bytes(flat.b)
    report["errors"] += [f"missing section {t}" for t in ("INFO", "CREA", "SPWN", "BOTS") if t not in back]
    if not report["errors"]:
        validate_sections(back, report, 2 if version >= 3 else version)
    report_path = args.report or (out + ".report.txt")
    errs = write_report(report_path, report)
    print(f"wrote {out} ({os.path.getsize(out)} bytes); report: {report_path}; {len(errs)} errors, "
          f"{len(report['warn'])} warnings")
    return 1 if errs else 0


if __name__ == "__main__":
    sys.exit(main())
