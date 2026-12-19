#!/usr/bin/env python3
"""evaluate_tactical_gru.py - held-out evaluation of a quantised W3GR model.

Reports what matters for the game, not only imitation accuracy:
  * legal-action rate (must be 100 %: an illegal pick is a bug, the C++ mask also guards it),
  * per-role accuracy,
  * action distribution versus the teacher (does the GRU collapse to one action?),
  * the fraction of decisions below the C++ confidence threshold (those would fall back to
    W3NN/Utility AI on the console),
  * golden-vector parity.

Usage: python evaluate_tactical_gru.py --model party.w3gr --data sequences.csv [--holdout 6]
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import w3gr  # noqa: E402

FEATURES = 64
ACTIONS = 8
ACTION_NAMES = ["attack", "ability", "defensive", "heal", "interrupt", "reposition", "retreat", "hold"]
MIN_MARGIN = 64


def load(path, holdout):
    seqs = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(",")
            if len(parts) != 3 + FEATURES + 4:
                continue
            ep, bot = int(parts[0]), int(parts[1])
            if holdout and ep % holdout != 0:
                continue
            key = (ep, bot)
            if key not in seqs:
                seqs[key] = {"role": int(parts[6 + FEATURES]), "x": [], "a": [], "m": []}
            seqs[key]["x"].append([max(0, min(127, int(v))) for v in parts[3:3 + FEATURES]])
            seqs[key]["a"].append(int(parts[3 + FEATURES]))
            seqs[key]["m"].append(int(parts[4 + FEATURES]))
    return list(seqs.values())


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", required=True)
    ap.add_argument("--data", required=True)
    ap.add_argument("--holdout", type=int, default=5,
                    help="use episodes where ep %% holdout == 0; 0 = all")
    ap.add_argument("--golden", default="")
    args = ap.parse_args(argv)

    model = w3gr.from_bytes(open(args.model, "rb").read())
    seqs = load(args.data, args.holdout)
    correct = total = illegal = fallback = 0
    role_ok = [0] * 4
    role_n = [0] * 4
    picked = [0] * ACTIONS
    teacher = [0] * ACTIONS
    for s in seqs:
        state = w3gr.new_state()
        for x, want, mask in zip(s["x"], s["a"], s["m"]):
            scores = w3gr.step(model, state, x)
            best = None
            second = None
            for i in range(ACTIONS):
                if not ((mask >> i) & 1):
                    continue
                if best is None or scores[i] > scores[best]:
                    second, best = best, i
                elif second is None or scores[i] > scores[second]:
                    second = i
            if best is None:
                continue
            margin = scores[best] - scores[second] if second is not None else 0
            if margin < MIN_MARGIN:
                fallback += 1
            if (mask >> best) & 1:
                picked[best] += 1
            else:
                illegal += 1
            if 0 <= want < ACTIONS:
                teacher[want] += 1
            correct += int(best == want)
            total += 1
            if 0 <= s["role"] < 4:
                role_n[s["role"]] += 1
                role_ok[s["role"]] += int(best == want)

    print("model: %s (%d bytes)" % (args.model, os.path.getsize(args.model)))
    print("sequences: %d, decisions: %d" % (len(seqs), total))
    print("accuracy: %.4f" % (correct / max(1, total)))
    print("illegal picks: %d (must be 0)" % illegal)
    print("below confidence threshold: %d (%.1f%%, would fall back)" %
          (fallback, 100.0 * fallback / max(1, total)))
    for r, name in enumerate(["tank", "healer", "dps", "caster"]):
        print("  %-7s %.4f (%d)" % (name, role_ok[r] / max(1, role_n[r]), role_n[r]))
    print("model actions:")
    for i, name in enumerate(ACTION_NAMES):
        print("  %-11s %7d  (teacher %d)" % (name, picked[i], teacher[i]))
    golden_bad = 0
    if args.golden:
        golden_bad = w3gr.verify_golden(model, open(args.golden, encoding="utf-8").read())
        print("golden mismatches: %d" % golden_bad)
    return 1 if illegal or golden_bad else 0


if __name__ == "__main__":
    sys.exit(main())
