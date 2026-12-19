#!/usr/bin/env python3
"""tactical_gru.py - the PyTorch model and the W3GR exporter.

The runtime is INT8/Q14 (see w3gr.py). Training happens in float; export quantises once and the
golden vectors are produced from the quantised model, so C++ parity is measured on exactly the
bytes the console will load.

Model shape: 64 -> Linear(64) + ReLU -> GRU(64) -> Linear(8).
PyTorch stores GRU gates in (r, z, n) order; W3GR stores (z, r, n), and the exporter reorders rows.
"""
import os
import sys

try:
    import torch
    from torch import nn
except Exception:  # pragma: no cover - the runtime/export path does not need torch
    torch = None
    nn = None

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import w3gr  # noqa: E402

_Base = nn.Module if nn is not None else object


class TacticalGRU(_Base):
    def __init__(self, inputs=64, hidden=64, outputs=8):
        super().__init__()
        if nn is None:
            raise RuntimeError("PyTorch is required to build TacticalGRU")
        self.encoder = nn.Linear(inputs, hidden)
        self.gru = nn.GRU(hidden, hidden, batch_first=True)
        self.head = nn.Linear(hidden, outputs)

    def forward(self, x, h=None):
        e = torch.relu(self.encoder(x))
        out, h = self.gru(e, h)
        return self.head(out), h


def _numpy(t):
    return t.detach().cpu().numpy()


def _reorder_gru(w):
    """PyTorch (r,z,n) -> W3GR (z,r,n)."""
    h = w.shape[0] // 3
    return __import__("numpy").concatenate([w[h:2 * h], w[0:h], w[2 * h:3 * h]], axis=0)


def export(model, path, train_samples=0, golden_cases=None):
    """Quantise a trained TacticalGRU and write a W3GR v1 file (+ optional golden vectors)."""
    if torch is None:
        raise RuntimeError("PyTorch is required to export a trained model")
    model.eval()
    enc_w = _numpy(model.encoder.weight).tolist()
    enc_b = _numpy(model.encoder.bias).tolist()
    wx = []
    wh = []
    gb = []
    wih = _reorder_gru(_numpy(model.gru.weight_ih_l0))
    whh = _reorder_gru(_numpy(model.gru.weight_hh_l0))
    bih = _reorder_gru(_numpy(model.gru.bias_ih_l0))
    bhh = _reorder_gru(_numpy(model.gru.bias_hh_l0))
    for g in range(3):
        wx.append(wih[g * 64:(g + 1) * 64].tolist())
        wh.append(whh[g * 64:(g + 1) * 64].tolist())
        gb.append([float(bih[g * 64 + i] + bhh[g * 64 + i]) for i in range(64)])
    out_w = _numpy(model.head.weight).tolist()
    out_b = _numpy(model.head.bias).tolist()

    packed = w3gr.quantize(enc_w, enc_b, wx, wh, gb, out_w, out_b)
    packed["train_samples"] = int(train_samples)
    blob = w3gr.to_bytes(packed)
    with open(path, "wb") as f:
        f.write(blob)
    if golden_cases:
        with open(path + ".golden", "w", encoding="ascii", newline="\n") as f:
            f.write(w3gr.golden_text(packed, golden_cases))
    return packed, blob


def load_checkpoint(path, model=None):
    if torch is None:
        return model
    obj = torch.load(path, map_location="cpu")
    if model is None:
        model = TacticalGRU()
    model.load_state_dict(obj["model"] if isinstance(obj, dict) and "model" in obj else obj)
    return model
