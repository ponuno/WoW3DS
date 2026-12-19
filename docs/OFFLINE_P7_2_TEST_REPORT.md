# Offline P7.2 test report

Date: 2026-11-17. Host: Windows, MSYS2 UCRT64, PyTorch 2.15 CPU. Device: devkitARM build
succeeded; New 3DS runtime measurements are still pending.

## 1. Full suite

```
bash net/tests/run_offline.sh
```

Result:

```
M3 LOCAL COMBAT: PASS
OFFLINE CORE: 192 checks, 0 failed -> PASS
golden vectors: 28, mismatches 0
OFFLINE TESTS PASSED
```

The driver builds `offline_test` with the real client sources, exports the `.w3do` pack, copies
`tools/party_lang/party_en.w3lang`, then runs the end-to-end session through `GameSession`.
177 of the 192 checks are in the P6 report's areas; the P7.2 additions are below.

## 2. P7.2 checks

| Check | Result |
| --- | --- |
| Language package loads from `party_en.w3lang` | PASS |
| Header, version, section bounds and CRC32 | PASS |
| Golden hidden/memory/logits vs Python Q15 | PASS, max logit error 1e-5 |
| Generation produces a non-empty ASCII reply <=120 chars | PASS |
| Four personality profiles present | PASS |
| `{pct}` grounding template present | PASS |
| 60 held-out intent paraphrases | **60/60, 100 %** |
| Natural mana question -> real value | PASS |
| "Everyone, fall back" -> all companions retreat | PASS |
| "Brom, give me all your junk" -> item transferred, one owner | PASS |
| "Mira, why aren't you attacking?" -> radius/mana/target reason | PASS |
| "Brom, switch to healer" -> role and stats recalculated | PASS |
| "Rik, protect the healer" -> defensive behavior | PASS |
| Flavour reply produced (neural or template) | PASS |
| Explicit per-companion memory recorded | PASS |
| Memory sidecar round-trip keeps the last exchange | PASS |
| Player hit -> party engages the attacker | PASS |
| Companion hit -> that companion fights back | PASS |
| Passive companions still refuse retaliation | PASS |

The parser tests use `tools/party_lang/intent_eval.txt` (held-out paraphrases, not the training
phrases). The full suite also re-runs all P6 checks: progression, item ownership/equipment, loot
rate/protection, commands, v1 migration, quest/vendor loop, proximity aggro and animation state.

## 3. Console log check (2026-11-17)

The SD logs from the device were inspected:

- `offline_trace.txt` confirms `startOffline: language package loaded`, a successful world
  entry and `beginOffline map=0`.
- `perf_events.txt` shows the offline sim at **0.08–0.14 ms average, max 0.34–2.18 ms** per
  frame with 16 entities and policy loaded.
- `report.txt` reports 59.2 average FPS, 18 frames over 33 ms.
- `crash.txt` is **not** from P7.2: it says `stage 6.31`. There is no new P7.2 crash log.
- Startup/login stalls (4–6 s) and occasional "between frames" stalls (linear free ~32 MB,
  VRAM 16 KB) are present in the logs; they are asset/streaming stalls, not the chat model.
- The previous build had no per-reply chat timing. The perf line now appends
  `chat <ms>, lang <count>/<ms>` so the next console run records the actual command+generation
  time.

## 4. PC performance

`build/offline/w3lang_bench.exe build/offline/party_en.w3lang`:

```
load: 3.22 ms, memory 849468 B, golden PASS (max logit 0.00001)
generation: avg 6.53 ms, max 7.62 ms over 20 replies
```

Package: 432,972 bytes. Model: 211,147 parameters, dim 124, Q15 scale 4096, 0 clipped weights.

These are host numbers. The 12 MB subsystem ceiling, <1 s response and 20 Hz combat isolation
are design constraints; they must be confirmed on a New 3DS.

## 5. Quantization comparison

`tools/party_lang/quant_bench.py` (selected checkpoint, test split):

| Format | Val | Test | Ppl |
|---|---:|---:|---:|
| FP32 | 0.499193 | 0.142676 | 1.1534 |
| Q15 scale 4096 | 0.499149 | 0.142711 | 1.1534 |
| INT8 per-tensor | 0.503346 | 0.147875 | 1.1594 |
| INT8 per-row | 0.499528 | 0.142911 | 1.1536 |

Q15 is shipped. INT8 per-row preserves quality, but a genuine integer INT8 kernel is not shipped;
the Q15 path already meets the budget and is bit-validated.

## 6. Builds and artifacts

```
proto3ds/w3dproto.3dsx                 (make -j8, exit 0)
proto3ds/w3dproto.cia
tools/party_lang/party_en.w3lang       432,972 B
build/offline/party_models/B-D124.pt  selected checkpoint
```

The 3DS login loads `sdmc:/3ds/w3dproto/party_en.w3lang`; if it is missing, the brain uses
templates and logs `language package missing; deterministic templates only`.

## 7. Not covered yet

- New 3DS load time, peak RAM, worst-case latency, heap fragmentation, FPS impact.
- Track C mixed training (TinyStories text not in the repository).
- Save-persistent character memory is a compact `<save>.mem` sidecar (last exchange +
  relationship); richer structured game-event memory is future work.
- Full integer INT8 C kernel.
- Human preference study beyond the sample/persona review.

## 8. Reproduce

```
export PATH=/c/msys64/ucrt64/bin:$PATH
bash net/tests/run_offline.sh
build/offline/w3lang_bench.exe build/offline/party_en.w3lang
python tools/party_lang/quant_bench.py build/offline/party_models/B-D124.pt
```

Expected: `OFFLINE CORE: 192 checks, 0 failed`, golden `PASS`, `OFFLINE TESTS PASSED`.
