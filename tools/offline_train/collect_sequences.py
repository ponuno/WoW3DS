#!/usr/bin/env python3
"""collect_sequences.py - collect ordered per-companion sequences from the real engine.

The C++ tool `w3doffline --gen-sequences` records one row per 200 ms decision:
    episode,bot,step,features(64),action,mask,reward,role

This script either runs that tool or validates an existing file, then prints a compact report
(sequences, steps, action histogram, class imbalance). No training happens here.

Usage:
  python collect_sequences.py --tool build/offline/w3doffline --pack pack.w3do --episodes 80 \
                              --out sequences.csv
  python collect_sequences.py --inspect sequences.csv
"""
import argparse
import subprocess
import sys

FEATURES = 64
ACTIONS = ["attack", "ability", "defensive", "heal", "interrupt", "reposition", "retreat", "hold"]


def inspect(path):
    seqs = set()
    steps = 0
    hist = [0] * 8
    roles = [0] * 4
    bad = 0
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(",")
            if len(parts) != 3 + FEATURES + 4:
                bad += 1
                continue
            try:
                seqs.add((int(parts[0]), int(parts[1])))
                action = int(parts[3 + FEATURES])
                role = int(parts[6 + FEATURES])
                if 0 <= action < 8:
                    hist[action] += 1
                if 0 <= role < 4:
                    roles[role] += 1
                steps += 1
            except ValueError:
                bad += 1
    print("sequences: %d" % len(seqs))
    print("steps: %d (bad rows: %d)" % (steps, bad))
    for i, name in enumerate(ACTIONS):
        pct = (100.0 * hist[i] / steps) if steps else 0.0
        print("  %-11s %6d  %5.1f%%" % (name, hist[i], pct))
    print("roles tank/healer/dps/caster: %s" % roles)
    if steps:
        rare = min(hist)
        print("rarest action count: %d%s" % (rare, "  (consider more scenarios)" if rare < 200 else ""))
    return 0 if steps else 1


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", default="")
    ap.add_argument("--pack", default="")
    ap.add_argument("--episodes", type=int, default=80)
    ap.add_argument("--out", default="sequences.csv")
    ap.add_argument("--inspect", default="")
    args = ap.parse_args(argv)

    if args.inspect:
        return inspect(args.inspect)
    if not args.tool:
        ap.error("--tool or --inspect is required")
    cmd = [args.tool, "--gen-sequences", args.out, str(args.episodes)]
    if args.pack:
        cmd.append(args.pack)
    print("running:", " ".join(cmd))
    r = subprocess.run(cmd)
    if r.returncode != 0:
        return r.returncode
    return inspect(args.out)


if __name__ == "__main__":
    sys.exit(main())
