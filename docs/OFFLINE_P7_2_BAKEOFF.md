# Offline P7.2 - hybrid conversational AI bake-off

Date: 2026-11-17. Host: Windows, PyTorch 2.15 CPU; C++ tests with MSYS2 UCRT64.
Data: `build/offline/party_corpus` (14,000 original WoW3DS examples, 80/10/10 split by
conversation). All candidates use the same 98-character TinyStories vocabulary, block 256,
response-only loss, and the same test prompts.

## 1. Repository audit (P7.2.1)

The upstream `tinystoriespuregru.pt` is a 211,147-parameter Pure GRU:

```
token_emb [98,124]  pos_emb [256,124]
gru_cell.weight_ih [372,248]  weight_hh [372,124]  bias_ih/hh [372]
priority_gate [1,124] + bias   memory_writer [124,124] + bias
ln_f [124]  head [98,124] + bias
```

Training and the C reference disagree in three ways:

1. `trainwithoutattention.py` adds `pos_emb[t]` to the token embedding. The C `step()` loads
   `pos_emb` but never adds it. **Our runtime adds it for every consumed token, with a defined
   position counter (`min(pos, block-1)`), matching Python.**
2. The upstream anchor mechanism (`character_vault`, `global_context`, a W_hh multiplier) is
   inference-only, not trained. **It is disabled (`anchors=false`) and is not part of the model.**
3. The upstream Q15 export uses scale 8192 (±4). The fine-tuned checkpoint has embedding
   weights up to 5.8, so 54 weights were clipped. **Our exporter uses scale 4096 (±8), 0
   clipped weights, and the scale is stored in `CONF` so C never hardcodes a different value.**

LayerNorm is applied to the hidden state before the head in both training and C inference.
Dropout is training-only.

## 2. Candidates

| Candidate | Init | Dim | Params | Test loss | Test ppl | PC generation |
|---|---|---:|---:|---:|---:|---:|
| Deterministic templates | none | - | 0 | - | - | <0.1 ms |
| A-D64 (GRU-S) | scratch | 64 | 70,627 | 0.1561 | 1.1689 | 6.88 ms |
| A-D124 (GRU-M) | scratch | 124 | 211,147 | 0.1497 | 1.1615 | 9.88 ms |
| A-D160 (GRU-L) | scratch | 160 | 330,019 | 0.1480 | 1.1595 | 10.37 ms |
| **B-D124 (TinyStories fine-tune)** | checkpoint | 124 | 211,147 | **0.1427** | **1.1534** | **7.62 ms** |
| Mixed-data GRU-M | B + TinyStories text | 124 | 211,147 | not run (dataset absent) | - | - |

Track C (mixed data) was not run: the upstream repository does not include
`TinyStories-valid.txt`, and the optional track was only justified if A and B showed different
strengths. B is better on both grammar and persona consistency, so the mixed track was skipped
and is documented as future work.

## 3. Qualitative result

Held-out prompts after training:

- A-D64: `I have it.`, `If I must.`, `I will kick.` (coherent fragments, frequent typos on
  longer lines).
- A-D124: `I am on it.`, `I have stander still do.` (better first tokens, still unstable past
  a few characters).
- A-D160: `I will scout it well.`, `I have seen better views.`, `I am not stand it first.`
  (mixed; the extra size did not buy coherent endings).
- B-D124: `Try to keep up.`, `If I must.`, `I will keep watch.`, `I was in the area.`,
  `I will take the soft one.` (coherent, in-character, persona-specific).

B wins the balanced scorecard: same parameter count and memory as A-D124, lower test loss,
visibly better free generation, and it beats the 330k-parameter GRU-L on both quality and
latency. A-D64 is the efficiency fallback but its responses are noticeably less natural.

## 4. Quantization

`quant_bench.py` evaluates the selected checkpoint after quantize/dequantize:

| Format | Val loss | Test loss | Test ppl | Notes |
|---|---:|---:|---:|---|
| FP32 | 0.499193 | 0.142676 | 1.1534 | reference |
| Q15 (scale 4096) | 0.499149 | 0.142711 | 1.1534 | shipped; 0 clipped weights |
| INT8 per-tensor | 0.503346 | 0.147875 | 1.1594 | 0.5 % worse |
| INT8 per-row | 0.499528 | 0.142911 | 1.1536 | quality-preserving |

Q15 is the production format: the package is 432,972 bytes, the runtime dequantizes once at
load and uses float activations. The INT8 per-row experiment preserves quality but a genuine
integer INT8 kernel was not shipped: Q15 already fits the 12 MB budget and the PC latency
(6.5 ms/reply) leaves a large margin for the New 3DS. A full integer INT8 kernel is listed as
future work rather than claiming a measurement we did not make.

## 5. C runtime and parity

`net/offline/party_lang.cpp`:

- load + CRC + section bounds: 3.2 ms PC, ~849 KB retained heap (mostly float weights);
- no allocation during generation: fixed 192-dim stack buffers, 98-token logits;
- golden vectors: hidden/memory/logits from the Q15-dequantized model; max logit error
  **1e-5** on the PC;
- generation: 6.53 ms average, 7.62 ms worst over 20 replies at 110 characters (PC);
- sampling: deterministic xorshift seed, temperature 0.65, top-k 20, newline stop,
  non-ASCII/tag characters forbidden.

These are host numbers. The New 3DS measurement remains required; the budget target is
<1 s per reply and <12 MB for the subsystem, and the model itself is 433 KB.

## 6. Command engine

`net/offline/party_brain.cpp` is a deterministic parser, never the neural model:

- 60 held-out paraphrases in `tools/party_lang/intent_eval.txt` -> **100 % intent accuracy**
  (the PC test prints the set size and score);
- companion resolution prefers explicit names over class/role words;
- single-target intents without a companion return clarification;
- commands execute through the authoritative `World` API (commands, inventory, roles, loot);
- factual answers (`mana`, `health`, `why not attacking`, `ready`, gear/bag) are templates
  filled from live entity data;
- the LM is only used for flavour chat, with a deterministic template fallback when the package
  is missing or generation is empty/tag-leaking.

## 7. Selection

**Selected: B-D124 (TinyStories Pure GRU fine-tune), Q15, `party_en.w3lang` 433 KB.**

Reasons: best held-out loss and visibly best English; same size and latency class as scratch
GRU-M; personality tags directly beside `<bot>` produce four distinguishable voices; the
deterministic command/grounding layer protects correctness where a 0.2M model is unreliable.

Artifacts:

```
tools/party_lang/party_en.w3lang        release package (433 KB, CRC in header)
tools/party_lang/party_en.w3lang.report.json
build/offline/party_models/B-D124.pt    selected checkpoint
build/offline/party_models/B-D124.report.json
build/offline/party_models/quant_report.json
```

## 8. Limitations

- No New 3DS hardware timing yet; PC only.
- Track C mixed training not run (TinyStories text not present).
- Genuine integer INT8 kernel not shipped; Q15 is the production path.
- The neural model is a 0.2M char GRU: it is a flavour generator, not a general chatbot.
  Grounding and commands are deterministic by design.
