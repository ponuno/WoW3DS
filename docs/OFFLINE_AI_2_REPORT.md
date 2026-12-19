# Companion AI 2.0 - PC test report

Date: 2026-11-17. Platform: Windows PC reference build (clang 23.1.5, `-O1` for the test,
`-O2` for the tools). **These are not New 3DS hardware results.**

## Commands

```bash
# full offline regression (existing script; use a C++20 compiler)
net/tests/run_offline.sh

# focused W3GR runtime test
build/offline/tactical_gru_test \
  build/offline/party.w3gr build/offline/party.w3gr.golden

# collect / train / evaluate
build/offline/w3doffline --gen-sequences build/offline/sequences.csv 20 \
  build/offline/offline_sample.w3do
python tools/offline_train/train_tactical_gru.py \
  --data build/offline/sequences.csv --out build/offline/party_trained.w3gr \
  --epochs 8 --chunk 32
python tools/offline_train/evaluate_tactical_gru.py \
  --model build/offline/party_trained.w3gr --data build/offline/sequences.csv \
  --holdout 6 --golden build/offline/party_trained.w3gr.golden

# combat comparison (same held-out encounters, fresh RNG per episode)
build/offline/w3doffline --bench-gru build/offline/party_trained.w3gr 12 \
  build/offline/offline_sample.w3do
```

## Results

### 1. Regression

| Suite | Result |
|---|---|
| `offline_test` (all pre-existing + AI 2.0 + W3SLM) | **268 checks, 0 failed** |
| `tactical_gru_test` | **58 checks, 0 failed** |

The pre-existing 208 checks (login, M3 fight, loot, party fight, save/migration/backup, W3NN
golden vectors, P6/P7.2) still pass. The new checks cover the AI lifecycle, four personalities,
directional relationships, event-driven changes, no time decay, emotion reactions, verified emotes,
bounded event queue, conversation/episode memory, relationship/personality round-trips, profile
isolation, torn-tail recovery, GRU integration, SMSG_EMOTE delivery, and social-intent quality
(a greeting must not receive a command acknowledgement).

### 2. W3GR format and parity

* file size **29 808 bytes** (the in-memory `TacticalPolicy` is 30 264 bytes including four states);
* load time **0.164 ms** on this PC;
* inference **3.245 us/decision** (200 000 calls, all four state slots exercised);
* C++/Python hidden-state and score parity: **0 mismatches**;
* corrupt payload, wrong gate order and truncated files are rejected;
* four states are independent; a reset clears only the requested companion; a 1 500-decision chain
  cap re-arms automatically.

At 5 Hz per companion (20 decisions/s) pure GRU cost is about 65 us/s on this PC. The 3DS multiplier
is unknown and must be measured.

### 3. Training (imitation of the deterministic teacher)

Dataset: 20 episodes, **80 sequences, 12 000 rows**, split 68 train / 12 held-out sequences
(10 200 / 1 800 decisions). 8 epochs, chunk 32, masked cross-entropy.

| Metric | Result |
|---|---|
| float held-out accuracy | **1.0000** |
| INT8 held-out accuracy | **1.0000** |
| illegal actions selected | **0** |
| decisions below C++ confidence threshold | **0** |
| golden mismatches | **0** |

The teacher on this synthetic sample uses ability, heal, retreat and occasional reposition; the
model reproduces that policy. This is an imitation result, not evidence of stronger tactics than
the teacher, and it does not cover interrupt/defensive/kiting scenarios well because the sample
does not exercise them.

A second evaluation on 6 newly collected episodes (3 600 fresh decisions) also reported **1.0000**
accuracy, **0** illegal picks and **0** low-confidence decisions.

### 4. Combat comparison (`--bench-gru`, 12 held-out encounters)

| Controller | Wins | Losses | Player deaths | Ally deaths | Damage taken | Healing | Decisions | us/step |
|---|---|---|---|---|---|---|---|---|
| Utility AI | 12 | 0 | 0 | 0 | 714 | 1 704 | 19 200 | 3.08 |
| W3GR 64-64-8 | 12 | 0 | 0 | 0 | 714 | 1 704 | 19 200 | 3.64 |

Both complete every encounter with identical outcomes on this small sample. "us/step" is the whole
20-second simulation divided by 19 200 recorded bot steps (4 bots x 4 800 sim steps), not the model
alone; the pure GRU microbenchmark is 3.245 us/inference. As with W3NN, **no tactical advantage is
claimed**.

### 5. Memory and persistence checks

* conversation turns, boss episode, relationship and preference records all appear in the archive;
* after leaving and re-entering the world, conversation memory is retrievable;
* a 9-byte torn write appended to the archive is detected, the file is compacted and the archive
  reopens with its valid records;
* relationship and personality blobs cannot be read with a different profile hash;
* the memory archive lives in `<save>.aimem`, separate from the P7.2 `<save>.mem` chat sidecar, so
  neither system overwrites the other;
* no unbounded structure was added to `OfflineSaveData`.

### 6. Emote verification

`SMSG_EMOTE` (0x103) is already parsed by `net/game_social.cpp` and mapped through
`EmoteTable::anim` in `net/tables.cpp`. Only ids present in that built-in 1.12 table are accepted.
The test checks that id 9999 is rejected by the resolver, that the world rejects it, and that
`/cheer` (4), `/bow` (2) and `/cry` (18) are accepted.

### 7. W3SLM / Brandon-Tiny feasibility

The experimental conversational model is the full **Brandon-Tiny-10M-Instruct** checkpoint,
exported to W3SLM v1 (INT8 weights, per-row scales, float activations, 192-token runtime KV cache,
SentencePiece BPE). It is not included in the 32 MB AI core budget; it is an optional CIA-only
feature.

| Test | Result |
|---|---|
| PC golden prompt, INT8 C++ vs PyTorch float | 8/8 greedy tokens identical |
| PC generation | ~600 tok/s |
| Azahar standalone `.3dsx` | 3.36 tok/s, 337 ms/token |
| Azahar **178 MB CIA**, in game | prefill 8.7 s; 18 tokens in 1.46 s; **11.65 tok/s** |
| 124 MB `.3dsx` | model does not fit the application heap (skipped/failed); CIA only |

The in-game test used `sdmc:/3ds/w3dproto/offline_chat.txt` -> `slm_reply.txt`. The reply quality of
the base checkpoint is poor (repeats/persona drift); fine-tuning is the next step. The measured
speed is emulator-only; real New 3DS timing still has to be recorded.

### 8. Static object sizes (PC layout)
| Object | Bytes |
|---|---|
| `TacticalPolicy` | 30 264 |
| `CompanionAI` | 10 048 |
| `WorldEventBus` | 9 248 |
| `DialogueManager` | 1 552 |
| `CompanionMemory` | 8 488 |
| `RelationshipEngine` | 308 |
| `PersonalitySystem` | 472 |
| `EmotionEngine` | 288 |

These are PC ABI sizes; the 3DS ARM layout should be close but must be measured.

## Outstanding limitations

* No New 3DS run: RAM high-water mark, frame-time impact, SD timing and long-session stability are
  unmeasured. The 32 MB budget is a design target, not a measured console value.
* The shipped tactical sample only imitates four teacher actions on the synthetic sample; broader
  encounter data is required before claiming tactical superiority or interrupt parity.
* The sample party is warrior/priest/mage/rogue from the current data pack. Hunter is supported by
  class classification and the generic ranged profile, but no pet/auto-shot implementation exists.
* The conversational model remains the existing compact character GRU, not a larger instruction
  model. Language generation runs only out of combat; no console timing is claimed.
* Emotes `/thank`, `/gasp` and `/proud` are not in the verified 1.12 built-in table and are mapped to
  the nearest verified animation rather than sent as invented ids.
* Memory retrieval is tag/kind/recency based, not embedding based.
