"""Export a trained candidate to `party_en.w3lang` plus golden vectors.

Package layout (little endian):

  header 32 B: magic 'W3LG', u16 version=1, u16 headerSize=32, u32 fileSize,
               u32 sectionCount, u32 crc32 (field zeroed while hashing), u32 flags,
               u32 reserved, u32 reserved
  TOC: sectionCount * { char tag[4], u32 offset, u32 size }

Sections:
  CONF  JSON model/training metadata
  VOCB  u16 count, then {u8 len, utf8 bytes} per character
  Q15W  int16 weights, fixed order, row-major
  TMPL  intent|personality|template lines
  INTT  intent|phrase|phrase lines
  PERS  id|name|class|personality|tags lines
  GOLD  u16 records; record = u16 ntok, u16 tokens[], f32 hidden[dim], f32 memory[dim],
        f32 logits[vocab]
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import zlib

import torch

from model import PureGRU
from templates import personality_lines, template_lines
from vocab import VOCAB, encode

SCALE = 4096.0   # range +/-8; TinyStories embeddings reach 5.8, so 8192 clipped them
ORDER = [
    "token_emb.weight", "pos_emb.weight",
    "gru_cell.weight_ih", "gru_cell.weight_hh", "gru_cell.bias_ih", "gru_cell.bias_hh",
    "priority_gate.weight", "priority_gate.bias",
    "memory_writer.weight", "memory_writer.bias",
    "ln_f.weight", "ln_f.bias",
    "head.weight", "head.bias",
]
GOLD_PROMPTS = [
    "<combat>\nPlayer: Brom, ready to pull?\n<bot><warrior><confident> ",
    "<social>\nPlayer: Mira, tell me a joke.\n<bot><mage><sarcastic> ",
    "<loot>\nPlayer: Rik, is this an upgrade?\n<bot><rogue><opportunistic> ",
]


def add_section(sections, tag, data):
    assert len(tag) == 4
    sections.append((tag, data))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", required=True)
    ap.add_argument("--corpus", default="build/offline/party_corpus")
    ap.add_argument("--out", default="build/offline/party_en.w3lang")
    ap.add_argument("--name", default="")
    ap.add_argument("--seed", type=int, default=20261117)
    args = ap.parse_args()

    sd = torch.load(args.model, map_location="cpu", weights_only=True)
    dim = int(sd["token_emb.weight"].shape[1])
    vocab = int(sd["token_emb.weight"].shape[0])
    block = int(sd["pos_emb.weight"].shape[0])
    if vocab != len(VOCAB):
        raise SystemExit(f"vocab mismatch: checkpoint {vocab}, shared {len(VOCAB)}")
    name = args.name or os.path.splitext(os.path.basename(args.model))[0]

    model = PureGRU(vocab, dim, block, dropout=0.0, use_pos=True)
    model.load_state_dict(sd)
    model.eval()

    # Quantise and dequantise back; the golden vectors are computed from exactly the weights
    # the C runtime will use (q / 8192), not from the FP32 checkpoint.
    qweights = {}
    clipped_total = 0
    sd_q = {}
    for key in ORDER:
        t = sd[key].float()
        q = torch.round(t * SCALE).clamp(-32768, 32767).to(torch.int16)
        clipped_total += int(((t * SCALE) > 32767).sum() + ((t * SCALE) < -32768).sum())
        qweights[key] = q
        sd_q[key] = (q.float() / SCALE)
    model.load_state_dict(sd_q)

    gold = []
    max_fp32_diff = 0.0
    for prompt in GOLD_PROMPTS:
        ids, _ = encode(prompt)
        h, m, logits = model.forward_states(torch.tensor(ids))
        # FP32 reference from the unquantised checkpoint is used only for the report.
        fp = PureGRU(vocab, dim, block, dropout=0.0, use_pos=True)
        fp.load_state_dict(sd)
        _, _, fp_logits = fp.forward_states(torch.tensor(ids))
        max_fp32_diff = max(max_fp32_diff, float((fp_logits - logits).abs().max()))
        gold.append((ids, h.tolist(), m.tolist(), logits.tolist()))

    sections = []
    report_metrics = {}
    rep_path = os.path.splitext(args.model)[0] + ".report.json"
    if os.path.exists(rep_path):
        with open(rep_path, encoding="utf-8") as f:
            rep = json.load(f)
        report_metrics = {k: rep.get(k) for k in
                          ("test_loss", "test_ppl", "avg_generation_ms", "repetition",
                           "personality_distinct", "params", "best_val")}
    conf = dict(
        name=name, vocab=len(VOCAB), dim=dim, block=block, use_pos=True,
        quant="q15", scale=SCALE, seed=args.seed,        position="add pos_emb[min(pos, block-1)] to token_emb at every token",
        anchors=False,
        metrics=report_metrics,
        clipping=clipped_total,
        golden_max_fp32_diff=round(max_fp32_diff, 6),
    )
    add_section(sections, "CONF", json.dumps(conf, sort_keys=True).encode("utf-8"))
    vb = bytearray(struct.pack("<H", len(VOCAB)))
    for ch in VOCAB:
        raw = ch.encode("utf-8")
        vb.append(len(raw))
        vb.extend(raw)
    add_section(sections, "VOCB", bytes(vb))
    qbytes = bytearray()
    for key in ORDER:
        qbytes.extend(qweights[key].contiguous().numpy().astype("<i2").tobytes())
    add_section(sections, "Q15W", bytes(qbytes))
    add_section(sections, "TMPL", template_lines().encode("utf-8"))
    intt = []
    cmd_path = os.path.join(args.corpus, "commands.json")
    if os.path.exists(cmd_path):
        with open(cmd_path, encoding="utf-8") as f:
            commands = json.load(f)
        for intent, phrases in sorted(commands.items()):
            intt.append(intent + "|" + "|".join(phrases))
    add_section(sections, "INTT", ("\n".join(intt) + "\n").encode("utf-8"))
    add_section(sections, "PERS", personality_lines().encode("utf-8"))
    gb = bytearray(struct.pack("<H", len(gold)))
    for ids, h, m, logits in gold:
        gb.extend(struct.pack("<H", len(ids)))
        gb.extend(struct.pack(f"<{len(ids)}H", *ids))
        gb.extend(struct.pack(f"<{len(h)}f", *h))
        gb.extend(struct.pack(f"<{len(m)}f", *m))
        gb.extend(struct.pack(f"<{len(logits)}f", *logits))
    add_section(sections, "GOLD", bytes(gb))

    header_size = 32
    toc_size = 12 * len(sections)
    offset = header_size + toc_size
    offsets = []
    for tag, data in sections:
        offsets.append((tag, offset, len(data)))
        offset += len(data)
        pad = (-offset) % 4
        offset += pad
    file_size = offset

    out = bytearray(file_size)
    struct.pack_into("<4sHHIIIII", out, 0, b"W3LG", 1, header_size, file_size,
                     len(sections), 0, 0, 0)
    # header is 4+2+2+4+4+4+4+4 = 28; add one reserved u32 to reach 32
    struct.pack_into("<I", out, 28, 0)
    pos = header_size
    for (tag, off, size) in offsets:
        struct.pack_into("<4sII", out, pos, tag.encode("ascii"), off, size)
        pos += 12
    for (tag, off, size), (_, data) in zip(offsets, sections):
        out[off:off + size] = data
        end = off + size
        while end % 4:
            out[end] = 0
            end += 1
    crc = zlib.crc32(bytes(out)) & 0xFFFFFFFF
    struct.pack_into("<I", out, 16, crc)
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(out)
    report = dict(conf, file_bytes=len(out), crc=crc, sections=[t for t, _, _ in offsets],
                  golden_records=len(gold))
    with open(args.out + ".report.json", "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
