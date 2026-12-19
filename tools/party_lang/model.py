"""Pure GRU with memory gate, matching upstream `trainwithoutattention.py`.

Frozen architecture (P7.2):
  token embedding + positional embedding
  GRUCell(input = token || memory, hidden)
  priority gate p = sigmoid(Wp h + bp)
  candidate = tanh(Wc h + bc)
  memory = (1-p) * memory + p * candidate
  LayerNorm(h) -> character head

The C runtime must add the positional embedding at the current position and must not use
the upstream anchor trick unless it is explicitly enabled as a separate feature.
"""
from __future__ import annotations

import math

import torch
import torch.nn as nn
from torch.nn import functional as F


class PureGRU(nn.Module):
    def __init__(self, vocab_size: int, dim: int, block: int, dropout: float = 0.1,
                 use_pos: bool = True):
        super().__init__()
        self.dim = dim
        self.block = block
        self.use_pos = use_pos
        self.token_emb = nn.Embedding(vocab_size, dim)
        self.pos_emb = nn.Embedding(block, dim) if use_pos else None
        self.dropout = nn.Dropout(dropout)
        self.gru_cell = nn.GRUCell(dim * 2, dim)
        self.priority_gate = nn.Linear(dim, 1)
        self.memory_writer = nn.Linear(dim, dim)
        self.ln_f = nn.LayerNorm(dim)
        self.head = nn.Linear(dim, vocab_size)

    def forward(self, idx, targets=None, loss_mask=None):
        b, t = idx.shape
        tok = self.token_emb(idx)
        if self.use_pos:
            pos = torch.arange(t, device=idx.device).clamp_max(self.block - 1)
            x = self.dropout(tok + self.pos_emb(pos)[None, :, :])
        else:
            x = self.dropout(tok)
        h = torch.zeros(b, self.dim, device=idx.device, dtype=x.dtype)
        m = torch.zeros(b, self.dim, device=idx.device, dtype=x.dtype)
        outs = []
        for step in range(t):
            combined = torch.cat([x[:, step, :], m], dim=1)
            h = self.gru_cell(combined, h)
            p = torch.sigmoid(self.priority_gate(h))
            cand = torch.tanh(self.memory_writer(h))
            m = (1.0 - p) * m + p * cand
            outs.append(h)
        rnn = torch.stack(outs, dim=1)
        logits = self.head(self.ln_f(rnn))
        loss = None
        if targets is not None:
            flat = logits.reshape(b * t, -1)
            tgt = targets.reshape(b * t)
            if loss_mask is None:
                loss = F.cross_entropy(flat, tgt)
            else:
                mask = loss_mask.reshape(b * t).to(flat.dtype)
                ce = F.cross_entropy(flat, tgt, reduction="none")
                loss = (ce * mask).sum() / mask.sum().clamp_min(1.0)
        return logits, loss

    @torch.no_grad()
    def generate(self, prompt_ids, max_new: int = 120, temperature: float = 0.65,
                 top_k: int = 20, stop_token: int = 0, seed: int = 1, forbidden=None):
        """Sample after the prompt; logits at h_t predict the next character.

        The prompt is consumed once. The first sampled token comes from the state after the
        last prompt token, exactly like the training loss at position t predicts t+1.
        """
        self.eval()
        gen = torch.Generator(device=prompt_ids.device).manual_seed(seed)
        ids = list(int(x) for x in prompt_ids)
        h = torch.zeros(1, self.dim, device=prompt_ids.device)
        m = torch.zeros(1, self.dim, device=prompt_ids.device)
        for pos, tok in enumerate(ids):
            x = self.token_emb(torch.tensor([tok], device=prompt_ids.device))
            if self.use_pos:
                x = x + self.pos_emb(torch.tensor([min(pos, self.block - 1)], device=prompt_ids.device))
            h = self.gru_cell(torch.cat([x, m], dim=1), h)
            p = torch.sigmoid(self.priority_gate(h))
            m = (1.0 - p) * m + p * torch.tanh(self.memory_writer(h))
        pos = len(ids)
        out = []
        for _ in range(max_new):
            logits = self.head(self.ln_f(h))[0]
            if top_k and top_k < logits.numel():
                v, _ = torch.topk(logits, top_k)
                logits = torch.where(logits < v[-1], torch.full_like(logits, -1e9), logits)
            probs = F.softmax(logits / max(1e-4, temperature), dim=-1)
            if forbidden:
                for f in forbidden:
                    probs[f] = 0.0
            nxt = int(torch.multinomial(probs, 1, generator=gen).item())
            if nxt == stop_token and out:
                break
            out.append(nxt)
            x = self.token_emb(torch.tensor([nxt], device=prompt_ids.device))
            if self.use_pos:
                x = x + self.pos_emb(torch.tensor([min(pos, self.block - 1)], device=prompt_ids.device))
            h = self.gru_cell(torch.cat([x, m], dim=1), h)
            p = torch.sigmoid(self.priority_gate(h))
            m = (1.0 - p) * m + p * torch.tanh(self.memory_writer(h))
            pos += 1
            if pos >= self.block:
                break
        return out

    @torch.no_grad()
    def forward_states(self, prompt_ids):
        """Return (hidden, memory, logits) after consuming prompt_ids (FP32 reference)."""
        self.eval()
        h = torch.zeros(1, self.dim)
        m = torch.zeros(1, self.dim)
        for pos, tok in enumerate(int(x) for x in prompt_ids):
            x = self.token_emb(torch.tensor([tok]))
            if self.use_pos:
                x = x + self.pos_emb(torch.tensor([min(pos, self.block - 1)]))
            h = self.gru_cell(torch.cat([x, m], dim=1), h)
            p = torch.sigmoid(self.priority_gate(h))
            m = (1.0 - p) * m + p * torch.tanh(self.memory_writer(h))
        logits = self.head(self.ln_f(h))[0]
        return h[0].clone(), m[0].clone(), logits.clone()


def load_checkpoint(model: PureGRU, path: str):
    sd = torch.load(path, map_location="cpu", weights_only=True)
    want = model.state_dict()
    missing = [k for k in want if k not in sd]
    extra = [k for k in sd if k not in want]
    if missing or extra:
        raise SystemExit(f"checkpoint mismatch: missing={missing} extra={extra}")
    for k, v in sd.items():
        if want[k].shape != v.shape:
            raise SystemExit(f"shape mismatch {k}: {tuple(want[k].shape)} vs {tuple(v.shape)}")
    model.load_state_dict(sd)
    return model
