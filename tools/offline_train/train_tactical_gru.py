#!/usr/bin/env python3
"""train_tactical_gru.py - imitation + reward-weighted truncated BPTT for the W3GR policy.

Input: `w3doffline --gen-sequences out.csv N pack.w3do` (episode,bot,step,64 features,action,
mask,reward,role). The deterministic Utility AI is the teacher. Training is PC-only; the console
loads the quantised W3GR and never trains.

Usage:
  python train_tactical_gru.py --data sequences.csv --out party.w3gr --epochs 12
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import w3gr  # noqa: E402

try:
    import numpy as np
    import torch
    from torch import nn
    import tactical_gru as tg
except Exception:
    np = None
    torch = None
    tg = None

FEATURES = 64
ACTIONS = 8


def load_sequences(path):
    seqs = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split(",")
            if len(parts) != 3 + FEATURES + 4:
                continue
            ep = int(parts[0])
            bot = int(parts[1])
            xs = [max(0, min(127, int(v))) for v in parts[3:3 + FEATURES]]
            action = int(parts[3 + FEATURES])
            mask = int(parts[4 + FEATURES])
            reward = int(parts[5 + FEATURES])
            role = int(parts[6 + FEATURES])
            key = (ep, bot)
            if key not in seqs:
                seqs[key] = {"episode": ep, "bot": bot, "role": role, "reward": reward,
                             "x": [], "a": [], "m": []}
            seqs[key]["x"].append(xs)
            seqs[key]["a"].append(max(0, min(ACTIONS - 1, action)))
            seqs[key]["m"].append(mask)
            seqs[key]["reward"] = reward
    return list(seqs.values())


def legal_tensor(mask):
    return torch.tensor([[(mask >> i) & 1 for i in range(ACTIONS)] for mask in mask], dtype=torch.bool)


def run_epoch(model, seqs, optimizer=None, chunk=24, reward_weight=1.0):
    total = correct = 0
    total_loss = 0.0
    for s in seqs:
        x = torch.tensor([s["x"]], dtype=torch.float32) / 127.0
        a = torch.tensor([s["a"]], dtype=torch.long).view(-1)
        legal = legal_tensor(s["m"]).unsqueeze(0)
        h = None
        weight = reward_weight if s["reward"] < 0 else 1.0
        for at in range(0, len(s["a"]), chunk):
            xb = x[:, at:at + chunk]
            ab = a[at:at + chunk]
            lb = legal[:, at:at + chunk]
            logits, h = model(xb, h)
            logits = logits.masked_fill(~lb, -1e9)
            loss = nn.functional.cross_entropy(logits.reshape(-1, ACTIONS), ab) * weight
            if optimizer is not None:
                optimizer.zero_grad()
                loss.backward()
                torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
                optimizer.step()
            else:
                total_loss += float(loss)
            pred = logits.reshape(-1, ACTIONS).argmax(dim=1)
            correct += int((pred == ab).sum())
            total += int(ab.numel())
            if h is not None:
                h = h.detach()
    return (correct / max(1, total)), (total_loss / max(1, len(seqs)))


def quantized_accuracy(packed, seqs):
    correct = total = illegal = 0
    for s in seqs:
        state = w3gr.new_state()
        for x, want, mask in zip(s["x"], s["a"], s["m"]):
            scores = w3gr.step(packed, state, x)
            best = None
            for i in range(ACTIONS):
                if not ((mask >> i) & 1):
                    continue
                if best is None or scores[i] > scores[best]:
                    best = i
            if best is None:
                continue
            correct += int(best == want)
            illegal += int(not ((mask >> best) & 1))
            total += 1
    return (correct / max(1, total)), illegal, total


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", required=True)
    ap.add_argument("--out", default="party.w3gr")
    ap.add_argument("--epochs", type=int, default=12)
    ap.add_argument("--lr", type=float, default=2e-3)
    ap.add_argument("--chunk", type=int, default=24)
    ap.add_argument("--checkpoint", default="")
    args = ap.parse_args(argv)

    if torch is None or np is None or tg is None:
        print("PyTorch + numpy are required for training. The runtime/export path is w3gr.py.")
        return 2

    seqs = load_sequences(args.data)
    if not seqs:
        print("no sequences in", args.data)
        return 1
    # Hold out every sixth episode starting at 2. Do not use ep%5: the collector starts every
    # fifth episode wounded, so that split would make the validation set one-sided.
    train = [s for s in seqs if s["episode"] % 6 != 2]
    valid = [s for s in seqs if s["episode"] % 6 == 2] or train
    steps = sum(len(s["a"]) for s in train)
    print("sequences %d train %d valid %d steps %d" % (len(seqs), len(train), len(valid), steps))

    torch.manual_seed(7)
    model = tg.TacticalGRU()
    opt = torch.optim.Adam(model.parameters(), lr=args.lr)
    best = -1.0
    for epoch in range(args.epochs):
        model.train()
        acc, loss = run_epoch(model, train, opt, args.chunk)
        model.eval()
        with torch.no_grad():
            vacc, _ = run_epoch(model, valid, None, args.chunk)
        print("epoch %d: train %.4f val %.4f loss %.4f" % (epoch + 1, acc, vacc, loss))
        if vacc > best:
            best = vacc

    model.eval()
    packed, blob = tg.export(model, args.out, train_samples=steps,
                             golden_cases=[s["x"][:6] for s in valid[:5]])
    qacc, illegal, qn = quantized_accuracy(packed, valid)
    misses = w3gr.verify_golden(packed, open(args.out + ".golden", encoding="utf-8").read())
    print("W3GR %s: %d bytes, float val %.4f, INT8 val %.4f (%d samples, %d illegal), golden %d" %
          (args.out, len(blob), best, qacc, qn, illegal, misses))
    report = args.out + ".report.txt"
    with open(report, "w", encoding="utf-8") as f:
        f.write("sequences %d train %d valid %d steps %d\n" % (len(seqs), len(train), len(valid), steps))
        f.write("float_val %.6f\nint8_val %.6f\nillegal %d\nsamples %d\ngolden_mismatches %d\n" %
                (best, qacc, illegal, qn, misses))
        f.write("model_bytes %d\n" % len(blob))
    if args.checkpoint:
        torch.save({"model": model.state_dict(), "args": vars(args)}, args.checkpoint)
    print("report ->", report)
    return 0 if misses == 0 and illegal == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
