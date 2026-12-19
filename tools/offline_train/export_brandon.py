#!/usr/bin/env python3
"""export_brandon.py - export Brandon-Tiny-10M-Instruct to the W3SLM runtime format.

This is an offline PC tool. It reads the HuggingFace safetensors checkpoint, quantises the unique
weights to INT8 with per-row scales, and writes one compact file for the 3DS runtime:

    <out>.w3slm   W3SLM v1: config, prompt/golden ids, SentencePiece pieces, INT8 weights

The runtime supports the full architecture used by this checkpoint: 24 logical layers with 12
shared blocks, GQA, RoPE, SwiGLU, RMSNorm, DenseFormer depth averaging, value residual and four
register tokens.

Usage:
  python export_brandon.py --model-dir C:/models/brandon --out build/offline/party_slm.w3slm
  python export_brandon.py --model-dir ... --checkpoint brandon_wow.pt --out ...
"""
import argparse
import json
import math
import os
import struct
import sys

import torch
from safetensors.torch import load_file

try:
    import sentencepiece as spm
except Exception:
    spm = None

MAGIC = 0x4D4C5333   # '3SLM' little-endian
VERSION = 1
DIM = 256
LAYERS = 24
UNIQUE = 12
HEADS = 8
KV_HEADS = 2
HEAD_DIM = DIM // HEADS
VOCAB = 8192
HIDDEN = 720
MAX_SEQ = 512
REGISTERS = 4

PROMPTS = [
    "Hi",
    "How are you feeling?",
    "What should we do now?",
    "Tell me about the fight.",
    "Do you remember the wolf?",
]


def q8_rows(mat):
    """Return (int8 rows, per-row float scales). mat is [rows, cols]."""
    m = mat.float()
    maxabs = m.abs().amax(dim=1).clamp_min(1e-8)
    scale = (maxabs / 127.0).tolist()
    q = torch.round(m / (maxabs[:, None] / 127.0)).clamp(-127, 127).to(torch.int8)
    return q, scale


def write_f32(f, values):
    f.write(struct.pack("<" + "f" * len(values), *[float(v) for v in values]))


def pad4(f):
    pos = f.tell()
    while pos % 4:
        f.write(b"\0")
        pos += 1


def export(model_dir, out_path, checkpoint):
    cfg_path = os.path.join(model_dir, "config.json")
    with open(cfg_path, encoding="utf-8") as f:
        cfg = json.load(f)
    assert cfg["dim"] == DIM and cfg["n_layers"] == LAYERS and cfg["hidden_dim"] == HIDDEN
    assert cfg["vocab_size"] == VOCAB and cfg["n_heads"] == HEADS and cfg["n_kv_heads"] == KV_HEADS

    sd = load_file(os.path.join(model_dir, "model.safetensors"))
    # The HF file contains the shared unique blocks and the 24 logical layer views. Use the
    # unique blocks only (layers 0,2,4,... are the 12 shared blocks).
    if checkpoint:
        obj = torch.load(checkpoint, map_location="cpu")
        state = obj.get("model", obj)
        sd = {k: v.float() for k, v in state.items()}

    def w(name):
        return sd[name].float()

    # tokenizer
    if spm is None:
        raise SystemExit("sentencepiece is required")
    sp = spm.SentencePieceProcessor()
    sp.Load(os.path.join(model_dir, "tokenizer.model"))
    assert sp.GetPieceSize() == VOCAB
    pieces = [sp.IdToPiece(i) for i in range(VOCAB)]

    # Prompt/golden ids from the float model (for the runtime smoke test). This import is heavy and
    # optional; if the model code is not available we still export weights with no golden.
    prompt_ids = []
    golden_ids = []
    src = os.environ.get("BRANDON_SRC", "")
    if src and os.path.isdir(src):
        sys.path.insert(0, src)
        try:
            from model import TinyLlama, ModelConfig
            mc = ModelConfig(dim=DIM, n_layers=LAYERS, n_heads=HEADS, n_kv_heads=KV_HEADS,
                             vocab_size=VOCAB, hidden_dim=HIDDEN, max_seq_len=MAX_SEQ,
                             dropout=0.0, weight_tying=True, norm_eps=1e-5, rope_theta=10000.0,
                             block_sharing=True, n_predict=1, dense_former=True,
                             value_residual=True, n_registers=REGISTERS, n_loops=1)
            fm = TinyLlama(mc)
            fstate = {k: v for k, v in sd.items() if not k.startswith("_unique_layers.")}
            fm.load_state_dict(fstate, strict=False)
            fm.eval()
            system = "You are a companion in a World of Warcraft party."
            def seg(s):
                # Match training: each ChatML segment is encoded separately, so SentencePiece adds
                # its leading word marker before every special token.
                return sp.encode(s)
            ids = (seg("<|im_start|>system\n") + seg(system) + seg("<|im_end|>\n") +
                   seg("<|im_start|>user\n") + seg(PROMPTS[0]) + seg("<|im_end|>\n") +
                   seg("<|im_start|>assistant\n"))
            prompt_ids = ids
            t = torch.tensor([ids])
            with torch.no_grad():
                out = fm.generate(t, max_new_tokens=8, temperature=0.0,
                                  stop_tokens=[sp.PieceToId("<|im_end|>"), sp.PieceToId("<|eos|>")])
            golden_ids = out[0, len(ids):].tolist()
        except Exception as e:
            print("golden generation skipped:", e)

    with open(out_path, "wb") as f:
        f.write(struct.pack("<IHHHHHHHHHHHHII",
                            MAGIC, VERSION, 1, DIM, LAYERS, UNIQUE, HEADS, KV_HEADS,
                            VOCAB, HIDDEN, MAX_SEQ, REGISTERS, HEAD_DIM,
                            len(prompt_ids), len(golden_ids)))
        f.write(struct.pack("<" + "H" * len(prompt_ids), *prompt_ids))
        f.write(struct.pack("<" + "H" * len(golden_ids), *golden_ids))

        # vocabulary pieces (length-prefixed UTF-8) and their merge scores
        f.write(struct.pack("<I", VOCAB))
        for piece in pieces:
            raw = piece.encode("utf-8")
            f.write(struct.pack("<H", len(raw)))
            f.write(raw)
        write_f32(f, [float(sp.GetScore(i)) for i in range(VOCAB)])
        pad4(f)

        # token embeddings (tied output)
        q, scales = q8_rows(w("tok_embeddings.weight"))
        f.write(q.numpy().tobytes())
        pad4(f)
        write_f32(f, scales)
        pad4(f)

        # unique transformer blocks
        for b in range(UNIQUE):
            n = 2 * b
            pre = f"layers.{n}."
            write_f32(f, w(pre + "attention_norm.weight").tolist())
            for name, rows in (("attention.wq.weight", DIM), ("attention.wk.weight", KV_HEADS * HEAD_DIM),
                               ("attention.wv.weight", KV_HEADS * HEAD_DIM), ("attention.wo.weight", DIM)):
                q, scales = q8_rows(w(pre + name))
                assert q.shape == (rows, DIM)
                f.write(q.numpy().tobytes())
                pad4(f)
                write_f32(f, scales)
                pad4(f)
            write_f32(f, w(pre + "ffn_norm.weight").tolist())
            for name, rows in (("feed_forward.w1.weight", HIDDEN), ("feed_forward.w2.weight", DIM),
                               ("feed_forward.w3.weight", HIDDEN)):
                q, scales = q8_rows(w(pre + name))
                cols = HIDDEN if name.endswith("w2.weight") else DIM
                assert q.shape == (rows, cols)
                f.write(q.numpy().tobytes())
                pad4(f)
                write_f32(f, scales)
                pad4(f)

        write_f32(f, w("norm.weight").tolist())
        write_f32(f, w("dwa_weights").reshape(-1).tolist())
        write_f32(f, w("register_tokens").reshape(-1).tolist())

    print("wrote", out_path, os.path.getsize(out_path), "bytes")
    print("prompt ids", prompt_ids)
    print("golden ids", golden_ids)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model-dir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--checkpoint", default="")
    args = ap.parse_args()
    export(args.model_dir, args.out, args.checkpoint)


if __name__ == "__main__":
    main()
