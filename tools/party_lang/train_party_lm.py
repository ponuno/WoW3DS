"""Train one P7.2 candidate.

Tracks:
  A  scratch on the WoW3DS corpus
  B  fine-tune tools/party_lang/upstream/tinystoriespuregru.pt (dim 124)
  C  mixed WoW3DS + optional TinyStories text (--tinystories FILE)

All tracks share the 98-character vocabulary, block size 256 and the same split.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import random
import sys
import time
from collections import Counter

import torch
import torch.nn as nn

from model import PureGRU, load_checkpoint
from vocab import VOCAB, encode

sys.stdout.reconfigure(encoding="utf-8", errors="replace")
ASCII_FORBIDDEN = [i for i, c in enumerate(VOCAB) if not c.isascii()]

torch.set_num_threads(max(1, min(8, os.cpu_count() or 4)))


def load_rows(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                rows.append(json.loads(line))
    return rows


def encode_text(text, block):
    ids, _ = encode(text)
    if len(ids) > block:
        ids = ids[:block]
    return ids


def pack(rows, block):
    out = []
    for r in rows:
        text = r["text"]
        ids = encode_text(text, block)
        if len(ids) < 4:
            continue
        cut = text.rfind("<bot>")
        keep = 0
        if cut >= 0:
            end = text.find("> ", cut)
            keep = (end + 2) if end >= 0 else cut + 6
        keep = min(keep, len(ids) - 1)
        out.append((torch.tensor(ids, dtype=torch.long), keep))
    return out


def batch_from(seqs, idxs, pad=0):
    batch = [seqs[i] for i in idxs]
    t = max(len(s) for s, _ in batch)
    x = torch.full((len(batch), t), pad, dtype=torch.long)
    y = torch.full((len(batch), t), pad, dtype=torch.long)
    m = torch.zeros((len(batch), t), dtype=torch.float32)
    for i, (s, keep) in enumerate(batch):
        l = len(s) - 1
        x[i, :l] = s[:-1]
        y[i, :l] = s[1:]
        # Only the response characters (and its newline) contribute to the loss; prompt
        # reconstruction is context, not the skill we are training.
        if keep < l:
            m[i, max(0, keep - 1):l] = 1.0
    return x, y, m


@torch.no_grad()
def eval_loss(model, seqs, idxs, batch=64):
    model.eval()
    total = 0.0
    n = 0
    for i in range(0, len(idxs), batch):
        chunk = idxs[i:i + batch]
        x, y, m = batch_from(seqs, chunk)
        _, loss = model(x, y, m)
        total += float(loss) * len(chunk)
        n += len(chunk)
    model.train()
    return total / max(1, n)


def spectral_leash(model, limit=0.95):
    with torch.no_grad():
        w = model.gru_cell.weight_hh
        for gate in w.chunk(3, 0):
            sr = float(torch.linalg.eigvals(gate).abs().max())
            if sr > limit:
                gate.mul_(limit / sr)
        wm = model.memory_writer.weight
        sr = float(torch.linalg.eigvals(wm).abs().max())
        if sr > limit:
            wm.mul_(limit / sr)


def strip_generated(text):
    text = "".join(ch if ch.isascii() else " " for ch in text)
    text = text.replace("\n", " ").strip()
    for tag in ("Player:", "<bot>", "<"):
        if tag in text:
            text = text.split(tag)[0].strip()
    return " ".join(text.split())[:150]


def repetition(text, n=4):
    words = text.split()
    if len(words) < n:
        return 0.0
    grams = [" ".join(words[i:i + n]) for i in range(len(words) - n + 1)]
    c = Counter(grams)
    return 1.0 - len(c) / max(1, len(grams))


COMP_STYLE = {
    "warrior": ("warrior", "confident"),
    "priest": ("priest", "supportive"),
    "mage": ("mage", "sarcastic"),
    "rogue": ("rogue", "opportunistic"),
}


def make_prompt(tags, prompt, prior=None, who="warrior"):
    cls, pers = COMP_STYLE.get(who, COMP_STYLE["warrior"])
    parts = [tags]
    for turn in prior or []:
        parts.append("Player: " + turn["prompt"])
        parts.append(f"<bot><{cls}><{pers}> " + turn["response"])
    parts.append("Player: " + prompt)
    parts.append(f"<bot><{cls}><{pers}> ")
    return "\n".join(parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--track", choices=["A", "B", "C"], required=True)
    ap.add_argument("--dim", type=int, default=124)
    ap.add_argument("--data", default="build/offline/party_corpus")
    ap.add_argument("--tinystories", default="")
    ap.add_argument("--out", default="build/offline/party_models")
    ap.add_argument("--name", default="")
    ap.add_argument("--steps", type=int, default=1800)
    ap.add_argument("--batch", type=int, default=48)
    ap.add_argument("--block", type=int, default=256)
    ap.add_argument("--lr", type=float, default=1e-3)
    ap.add_argument("--weight-decay", type=float, default=0.01)
    ap.add_argument("--dropout", type=float, default=0.12)
    ap.add_argument("--seed", type=int, default=20261117)
    ap.add_argument("--patience", type=int, default=5)
    ap.add_argument("--eval-every", type=int, default=150)
    ap.add_argument("--mixed", type=float, default=0.15)
    args = ap.parse_args()

    name = args.name or f"{args.track}-D{args.dim}"
    os.makedirs(args.out, exist_ok=True)
    random.seed(args.seed)
    torch.manual_seed(args.seed)

    train = pack(load_rows(os.path.join(args.data, "train.jsonl")), args.block)
    val = pack(load_rows(os.path.join(args.data, "val.jsonl")), args.block)
    test = pack(load_rows(os.path.join(args.data, "test.jsonl")), args.block)

    if args.track == "C" and args.tinystories:
        extra = []
        with open(args.tinystories, encoding="utf-8", errors="ignore") as f:
            buf = ""
            for line in f:
                buf += line
                if len(buf) >= args.block * 2:
                    chunk = buf[:args.block]
                    extra.append(torch.tensor(encode_text(chunk, args.block), dtype=torch.long))
                    buf = buf[args.block:]
        if extra:
            k = int(len(train) * args.mixed / max(1e-6, 1.0 - args.mixed))
            train = train + [extra[i % len(extra)] for i in range(max(0, k))]

    model = PureGRU(len(VOCAB), args.dim, args.block, dropout=args.dropout)
    if args.track == "B":
        if args.dim != 124:
            raise SystemExit("Track B requires --dim 124 for tinystoriespuregru.pt")
        ckpt = os.path.join(os.path.dirname(__file__), "upstream", "tinystoriespuregru.pt")
        load_checkpoint(model, ckpt)
        lr = min(args.lr, 2.5e-4)
    else:
        lr = args.lr
    params = sum(p.numel() for p in model.parameters())
    opt = torch.optim.AdamW(model.parameters(), lr=lr, weight_decay=args.weight_decay)

    val_idx = list(range(len(val)))
    best = float("inf")
    best_step = 0
    stale = 0
    history = []
    t0 = time.time()
    model.train()
    for step in range(1, args.steps + 1):
        idxs = [random.randrange(len(train)) for _ in range(args.batch)]
        x, y, mask = batch_from(train, idxs)
        _, loss = model(x, y, mask)
        opt.zero_grad(set_to_none=True)
        loss.backward()
        nn.utils.clip_grad_norm_(model.parameters(), 1.0)
        opt.step()
        if step % 50 == 0:
            spectral_leash(model)
        if step % args.eval_every == 0 or step == args.steps:
            v = eval_loss(model, val, val_idx)
            history.append(dict(step=step, train=float(loss), val=v))
            print(f"{name} step {step}: train {float(loss):.4f} val {v:.4f} ({time.time()-t0:.0f}s)", flush=True)
            if v < best - 1e-4:
                best, best_step, stale = v, step, 0
                torch.save(model.state_dict(), os.path.join(args.out, f"{name}.pt"))
            else:
                stale += 1
                if stale >= args.patience:
                    print(f"{name}: early stop at {step}", flush=True)
                    break

    # Load the best checkpoint for evaluation.
    best_path = os.path.join(args.out, f"{name}.pt")
    if os.path.exists(best_path):
        model.load_state_dict(torch.load(best_path, map_location="cpu", weights_only=True))

    test_loss = eval_loss(model, test, list(range(len(test))))
    ppl = math.exp(min(20.0, test_loss))
    samples = []
    lat = []
    # Deterministic generation on held-out prompts.
    test_rows = load_rows(os.path.join(args.data, "test.jsonl"))
    for i, row in enumerate(test_rows[:12]):
        tags = f"<{row['scenario_tag'].replace('_','')}>"
        prompt = make_prompt(tags, row["prompt"], row.get("context"), who=row["speaker"])
        ids = encode_text(prompt, args.block)
        t = time.time()
        out = model.generate(torch.tensor(ids), max_new=120, temperature=0.65, top_k=20,
                             seed=args.seed + i, forbidden=ASCII_FORBIDDEN)
        lat.append((time.time() - t) * 1000.0)
        text = strip_generated("".join(VOCAB[t] for t in out))
        samples.append(dict(prompt=row["prompt"], expected=row["response"], got=text,
                            personality=row["personality"], repetition=round(repetition(text), 3)))
    # Personality separation: same prompt, four styles, tags directly beside <bot>.
    persona = []
    for comp in ("warrior", "priest", "mage", "rogue"):
        prompt = make_prompt("<social>", "Tell me a joke.", who=comp)
        ids = encode_text(prompt, args.block)
        out = model.generate(torch.tensor(ids), max_new=100, temperature=0.7, top_k=20,
                             seed=args.seed + 7, forbidden=ASCII_FORBIDDEN)
        persona.append(dict(who=comp, text=strip_generated("".join(VOCAB[t] for t in out))))
    distinct = len({p["text"] for p in persona if p["text"]}) / 4.0
    rep = sum(s["repetition"] for s in samples) / max(1, len(samples))
    leak = sum(1 for s in samples if "<" in s["got"] or "Player:" in s["got"] or not s["got"])
    report = dict(
        name=name, track=args.track, dim=args.dim, params=params, steps=best_step,
        best_val=best, test_loss=test_loss, test_ppl=ppl, train_seconds=round(time.time() - t0, 1),
        avg_generation_ms=round(sum(lat) / max(1, len(lat)), 2),
        repetition=round(rep, 3), tag_or_empty=leak, personality_distinct=round(distinct, 3),
        samples=samples, personas=persona, history=history,
        config=dict(lr=lr, batch=args.batch, block=args.block, weight_decay=args.weight_decay,
                    dropout=args.dropout, seed=args.seed, mixed=args.mixed if args.track == "C" else 0.0),
    )
    with open(os.path.join(args.out, f"{name}.report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2)
    with open(os.path.join(args.out, f"{name}.config.json"), "w", encoding="utf-8") as f:
        json.dump(report["config"] | dict(dim=args.dim, vocab=len(VOCAB), use_pos=True), f, indent=2)
    print(json.dumps({k: v for k, v in report.items() if k not in ("samples", "personas", "history")}, indent=2))
    print("samples:")
    for s in samples[:4]:
        print("  P:", s["prompt"], "\n  E:", s["expected"], "\n  G:", s["got"])
    print("personas:")
    for p in persona:
        print(" ", p["who"], ":", p["text"])


if __name__ == "__main__":
    main()
