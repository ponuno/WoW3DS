"""Quantization comparison for the selected P7.2 candidate (FP32 / Q15 / INT8)."""
from __future__ import annotations

import json
import os
import sys

import torch

sys.path.insert(0, os.path.dirname(__file__))
from model import PureGRU
from train_party_lm import batch_from, eval_loss, load_rows, pack
from vocab import VOCAB


def quant_dequant(sd, mode):
    out = {}
    for k, t in sd.items():
        f = t.float()
        if mode == "fp32":
            out[k] = f
        elif mode == "q15":
            q = torch.round(f * 4096.0).clamp(-32768, 32767)
            out[k] = q / 4096.0
        elif mode == "int8":
            # symmetric per-tensor
            s = float(f.abs().max()) / 127.0
            if s <= 0:
                out[k] = f
            else:
                q = torch.round(f / s).clamp(-127, 127)
                out[k] = q * s
        elif mode == "int8row":
            if f.dim() >= 2:
                s = f.abs().amax(dim=1, keepdim=True) / 127.0
                s[s == 0] = 1.0
                q = torch.round(f / s).clamp(-127, 127)
                out[k] = q * s
            else:
                s = float(f.abs().max()) / 127.0
                out[k] = f if s <= 0 else torch.round(f / s).clamp(-127, 127) * s
    return out


def main():
    model_path = sys.argv[1] if len(sys.argv) > 1 else "build/offline/party_models/B-D124.pt"
    data = sys.argv[2] if len(sys.argv) > 2 else "build/offline/party_corpus"
    sd = torch.load(model_path, map_location="cpu", weights_only=True)
    dim = int(sd["token_emb.weight"].shape[1])
    block = int(sd["pos_emb.weight"].shape[0])
    test = pack(load_rows(os.path.join(data, "test.jsonl")), block)
    val = pack(load_rows(os.path.join(data, "val.jsonl")), block)
    result = {}
    for mode in ("fp32", "q15", "int8", "int8row"):
        m = PureGRU(len(VOCAB), dim, block, dropout=0.0)
        m.load_state_dict(quant_dequant(sd, mode))
        m.eval()
        v = eval_loss(m, val, list(range(len(val))))
        t = eval_loss(m, test, list(range(len(test))))
        result[mode] = dict(val=round(v, 6), test=round(t, 6), ppl=round(float(torch.exp(torch.tensor(t))), 4))
    print(json.dumps(result, indent=2))
    resources = os.path.join(os.path.dirname(model_path), "quant_report.json")
    with open(resources, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2)


if __name__ == "__main__":
    main()
