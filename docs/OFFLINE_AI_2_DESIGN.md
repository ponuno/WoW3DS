# Companion AI 2.0 - design and integration

Status: **implemented and tested on the PC reference build.** The New 3DS hardware run is still
pending (M8); no console performance claim is made here. The existing `World`, `OfflineSession`,
`PartyBots`, `W3NN` and save formats remain compatible.

This milestone adds six cooperating subsystems around the existing authoritative simulation:

```
World (50 ms fixed step, only source of truth)
  |  verified WorldEvents (bounded ring, 64 entries)
  v
WorldEventBus
  |- tactical GRU (shared W3GR model, four independent hidden states)
  |- HumanMovementController (formation, range, kite, retreat, facing)
  |- PersonalitySystem (immutable base traits + bounded expression)
  |- RelationshipEngine (directed trust / affinity / respect / tension)
  |- EmotionEngine (dominant state, priority, cooldown) + EmoteResolver
  |- CompanionMemory (conversation / episode / relationship / preference on SD)
  \- DialogueManager (scheduler, shared language model, templates)
        |
        v
World::say / World::sendEmote -> existing SMSG_MESSAGECHAT / SMSG_EMOTE
```

Nothing in the AI layers writes combat state. Tactical decisions still pass through the
legal-action mask, the emergency rules and `World`'s action entry points. Dialogue can never cast,
move or loot.

---

## 1. Files

| Path | Responsibility |
|---|---|
| `net/offline/events/world_event.hpp/.cpp` | semantic event schema + bounded ring and metadata |
| `net/offline/tactical_gru.hpp/.cpp` | W3GR v1 loader, INT8/Q14 forward pass, four states |
| `net/offline/tactical_gru_lut.hpp` | checked-in 513-entry sigmoid/tanh tables (bit-exact on every platform) |
| `net/offline/movement/human_movement.hpp/.cpp` | movement states, kiting, retreat, smooth facing, stuck recovery |
| `net/offline/movement/party_formation.hpp/.cpp` | role slots, bounded per-character variation, ally avoidance |
| `net/offline/personality/companion_personality.hpp/.cpp` | four archetypes, trait drift, versioned sidecar |
| `net/offline/personality/relationship_engine.hpp/.cpp` | directed 5x5 relationship matrix and event rules |
| `net/offline/emotions/emotion_engine.hpp/.cpp` | emotions, priorities, cooldowns, emote gate |
| `net/offline/emotions/emote_resolver.hpp/.cpp` | verified emote whitelist and semantic mapping |
| `net/offline/memory/companion_memory.hpp/.cpp` | journaled SD archive, tail recovery, indexed retrieval |
| `net/offline/dialogue/dialogue_manager.hpp/.cpp` | priority queue, prompt builder, templates, hygiene |
| `net/offline/companion_ai.hpp/.cpp` | lifecycle coordinator owned by `OfflineSession` |
| `net/tests/tactical_gru_test.cpp` | golden parity, state isolation, resets, format rejection |
| `tools/offline_train/w3gr.py` | container, quantisation, reference forward, golden vectors |
| `tools/offline_train/tactical_gru.py` | PyTorch model + W3GR exporter |
| `tools/offline_train/collect_sequences.py` | run/validate `--gen-sequences` and report imbalance |
| `tools/offline_train/train_tactical_gru.py` | masked cross-entropy, reward weighting, truncated BPTT |
| `tools/offline_train/evaluate_tactical_gru.py` | legal rate, per-role accuracy, fallback share, golden |

The 3DS Makefile and `run_offline.sh` include the new source directories. The PC test still builds the
same client sources; no online file was changed.

---

## 2. World events

`WorldEvent` carries: sequence, simulation time, type, importance, world profile, source/target GUID,
value, data, keyword tag and a 96-byte verified text line. The ring is fixed at 64 entries; a slow
consumer loses the **oldest** event and increments `dropped()`. Every event is published by `World`
from a change it already applied:

| Event | Published when |
|---|---|
| `AiCombatStarted/Ended` | the party's combat membership changes in `World::step` |
| `AiDamageTaken/Dealt` | `applyDamage` applied party damage |
| `AiHeal` | `applyHeal` restored health |
| `AiRescue` | a heal took an ally from below 20 % to at least 40 % |
| `AiProtected` | `taunt` moved a creature off the healer onto the tank |
| `AiBotDied / AiPlayerDied / AiBossDefeated` | `onDeath` |
| `AiResurrected` | `respawn`/`revive` for a party unit |
| `AiQuestAccepted/Completed`, `AiLevelUp` | the corresponding World call |
| `AiLoot`, `AiEquipped` | a successful `claimLoot` / `equipFromBag` |
| `AiPlayerChat`, `AiCompanionSpoke` | the existing chat path |
| `AiCommand`, `AiCompanionChanged` | `setPartyCommand`, companion role change |
| `AiEmote` | `World::sendEmote` after whitelist validation |

`OfflineSession::handleChat` calls `CompanionAI::pump` immediately so a player turn and the reply are
archived before the next frame. The frame hook drains the rest after `World::step`.

---

## 3. Tactical intelligence (W3GR v1)

Model: `64 -> Dense 64 (ReLU) -> GRU 64 -> 8`. One shared model; `TacticalPolicy` owns four `GruState`
values (128 bytes each). States are reset on a new session, profile/world switch, companion death or
role change, player death, major encounter transition, and every 1 500 decisions (5 minutes at 5 Hz).

Decision order in `botThink`:

1. passive / hold-DPS / stay / retreat overrides (unchanged),
2. deterministic emergency rules (heal < 30 %, taunt off the healer, retreat < 20 %),
3. the 64-feature state,
4. the GRU with this companion's hidden state,
5. confidence check (`top1 - top2 >= 64` Q14) and the legal-action mask,
6. W3NN v1 on the first 24 legacy features,
7. the Utility AI teacher.

Any non-legal, low-confidence or invalid answer falls through; it is never clamped into a different
action. The model cannot bypass cooldowns, resources, range, target validity or threat.

### Feature layout

Indices 0-23 are the original W3NN contract (unchanged and passed verbatim). 24-63 add healer/mage/
DPS health, party alive count, healer power, cast progress, target rank/health, hostiles near the
healer, recent damage on healer/player, target geometry, power type, role and class one-hots,
available tools, combat/recovery state, cohesion, formation error, facing, threat share and level.
The full table is in `offline_bots.hpp`.

### Fixed point and file format

* weights INT8; stored `q` represents `q / (127 * 2^shift)`;
* activations Q14 (16384 = 1.0); biases Q14;
* INT32 accumulators; `div127` uses symmetric rounding; shifts are arithmetic (floor), identical in
  C++ and Python;
* sigmoid/tanh are 513-entry checked-in tables (`tactical_gru_lut.hpp`);
* no allocation in inference (the model is a fixed 29 808-byte payload; `sizeof(TacticalPolicy)` is
  30 264 bytes including four states and metadata).

Header (96 bytes): magic `W3GR`, version, sizes 64/64/8, feature layout 2, gate order `z,r,n`,
activation width 14, weight/bias byte counts, FNV-1a checksum, training sample count, feature hash,
flags, creation time, encoder/gate/output shifts. Payload: `encW i8[64][64]`, `encB i16[64]`,
`wx i8[3][64][64]`, `wh i8[3][64][64]`, `gruB i16[3][64]`, `outW i8[8][64]`, `outB i16[8]`.

`kGruMaxSteps` bounds the chain. `loadBuffer` rejects wrong size, magic, version, dimensions, layout,
gate order, activation width, section sizes, shift range and checksum.

---

## 4. Human movement

`HumanMovementController` states: `Idle, Follow, Approach, MaintainRange, Strafe, Kite, Retreat,
Regroup, ProtectAlly`. The tactical layer chooses an intent; the controller chooses the point and the
stop radius. It only calls `World::moveEntity`, so speed, terrain and authoritative position remain in
the simulation.

* formation slots: tank ahead, healer behind-right, ranged on the flanks, melee DPS on the sides;
* deterministic slow variation (`sin(time/7.1 s + index)`, 0.18-0.55 yd) instead of random jitter;
* ally avoidance pushes a slot out of another companion's footprint;
* ranged units orbit at the edge of their spell range and kite when the target closes;
* melee units hold swing reach (4.2 yd approach threshold, 3.8 yd arrival) rather than strafing out of
  range;
* retreat moves toward the player, offset away from the threat;
* `ProtectAlly` stands between the healer and the attacker when the tank taunts;
* facing turns at up to 4 rad/s while stationary; `World::tickBot` drives it every 50 ms;
* a 600 ms progress watchdog adds one lateral detour after repeated no-progress orders;
* per-companion reaction latency is deterministic (tank first, healer last).

Ranged/melee classification is class-driven (warrior/rogue melee; hunter/mage/warlock/druid ranged)
with a data-driven fallback on damaging spell range. The shipped sample party is
warrior/priest/mage/rogue; a hunter in a data pack uses the same generic ranged profile.

---

## 5. Personality and relationships

Base traits (immutable): bravery, compassion, humour, curiosity, independence, sociability.
Archetypes are selected by class, then role: warrior, priest, mage, hunter, rogue. The four shipped
companions therefore have distinct voices and reaction modifiers.

Expression drift is bounded to +/-20 and rate-limited to one change per 1.5 s per companion. Verified
events only: heals/rescues raise compassion, victories raise bravery, quests raise curiosity, a death
raises compassion. The language model cannot rewrite the base profile.

Relationships use indices `0 = player, 1..4 = companion` and four directed dimensions, all bounded
0-100:

| Event | Effect |
|---|---|
| heal | target -> healer trust/affinity/respect +1, healer -> target affinity +1 |
| rescue | saved ally -> rescuer +4 trust / +5 affinity / +4 respect, tension -2; witnesses respect +1 |
| tank peels a mob off the healer | healer -> tank +3 trust / +3 respect / +2 affinity |
| boss defeated | every directed pair +2 trust/respect/affinity, tension -1 |
| quest completed | every directed pair +1 respect/affinity |
| death | survivors' affinity toward the fallen +1 (shared hardship, no blame) |
| player command | the commanded companion -> player +1 trust/respect (rate-limited) |

There is **no time decay**. `noteIgnoredRequest` exists for an explicit parser signal and is the only
path that raises tension outside combat events.

Persistence: `<save>.rel` (versioned, checksummed, profile-hash-bound) and `<save>.per` (expression,
also profile-bound). Writes use `.tmp` -> `.bak` -> rename. A different profile hash is refused, so
Vanilla and Turtle can never share a relationship or personality file.

---

## 6. Emotions and emotes

Emotions: calm, happy, sad, angry, surprised, grateful, confident, curious, worried, excited,
affectionate. Each has intensity, priority, expiry and a 7 s per-emotion cooldown. A new reaction only
replaces a weaker one; stronger states are never interrupted by lower-priority events. Personality
modifies intensity (bravery reduces worry, compassion increases grief/gratitude, humour lifts joy,
affinity raises affection); relationship affinity/tension modify gratitude/sadness/anger.

Emote gate: dominant emotion, intensity >= 45, one emote per companion per 9 s, and **no emote while
any party member is below 35 % health**. That prevents cosmetic animation during a critical moment.

### Verified emote whitelist

Audit trail: `net/game_social.cpp` parses `SMSG_EMOTE` (0x103) as `u32 emote + u64 guid`;
`proto3ds/source/unit_state.cpp` maps it through `EmoteTable::anim`; `net/tables.cpp` contains the
1.12 built-in ids. The resolver only accepts ids present in that table:

`talk 1, bow 2, wave 3, cheer 4, exclamation 5, question 6, eat 7, dance 10, laugh 11, sleep 12,
sit 13, rude 14, roar 15, kneel 16, kiss 17, cry 18, chicken 19, beg 20, applaud 21, shout 22,
flex 23, shy 24, point 25, salute 27`.

Semantic mapping: happy/excited -> cheer (4), grateful -> bow (2), surprised -> exclamation (5),
sad -> cry (18), confident -> flex (23), curious/worried -> question (6), angry -> roar (15),
affectionate -> kiss (17). `/thank`, `/gasp` and `/proud` are **not** in the verified table, so the
resolver maps those semantics to the closest verified animation instead of inventing an id. A model
suggestion is scanned for a whitelisted name or a numeric id; unknown ids return 0 and are never sent.

`World::sendEmote` validates again and emits `SimEvent::Emote`; `OfflineSession` writes
`SMSG_EMOTE` with the handler's exact layout.

---

## 7. Long-term memory

Archive: `<save>.aimem` (separate from the legacy `<save>.mem` chat sidecar). Fixed 128-byte records
with their own FNV checksum; a 32-byte versioned header carries the profile hash.

Four record kinds: conversation, episode, relationship, preference. Records are appended and flushed.
The loader scans at most the last 1 MB, validates each record, and compacts the file atomically
(`.tmp` -> rename) if a torn tail is found; valid records before the tail are preserved. A different
profile hash moves the file to `.corrupt` and starts a fresh archive.

RAM holds only the 64 newest records (8 KB) plus counters. `recent(who)` is ring-only;
`retrieve(who, kind, tag)` uses the ring first and then a bounded backward scan (256 records), so the
archive can exceed the 32 MB budget without loading into RAM. Party-wide lines (`who = 255`) are
visible to every companion's context.

`buildMemoryContext` returns at most six short lines: three recent conversation turns, two matching
episodes/relationship memories, and their keyword tags. That is the whole retrieval payload passed to
the dialogue layer.

---

## 8. Conversational AI

One shared `PartyLanguage` instance (the existing 0.2 M-parameter Q15 Pure GRU package,
`party_en.w3lang`) is reused. No per-companion model copy is loaded.

`DialogueManager`:

* fixed 8-entry priority queue with due times;
* at most one model generation per 2.5 s;
* **model generation only out of combat**; combat/social lines use deterministic templates, so a slow
  generation can never delay a fight;
* prompt = scenario tag + emotion + `<bot><class><style>` + up to six memory lines + short
  relationship clause + final style tag;
* output sanitised to printable ASCII, whitespace collapsed, max 90 characters, tags stripped;
* duplicate suppression (4 hashes per companion, 20 s window);
* any whitelisted emote word in the reply is validated before it can be sent;
* deterministic per-archetype templates when the package is missing, generation fails or the line is
  a duplicate.

Autonomous chatter: a greeting on entering the world, then one musing every ~40-70 s out of combat
and only when the party is above 55 % health. Event lines are queued by `scheduleReaction` (combat
start, heal gratitude, rescue, death, victory, quest, loot, level) with priorities and delays.

Social-intent policy: greetings and thanks are answered from the deterministic personality templates,
never from the character model. Chat/joke replies may use the model, but a reply that is a command
acknowledgement ("On it", "Understood", "Following", ...) or an echo of the player is rejected and
replaced by a template. This prevents the common failure where a 0.2M character model answers "Hi"
with a combat acknowledgement.

The detailed command/grounded-answer path remains P7.2 `PartyBrain`; this layer does not replace it.

---

## 9. OfflineSession lifecycle

`OfflineSession` owns `CompanionAI` and `TacticalPolicy`.

`enterWorld`:
1. restore items/quests/stats (unchanged),
2. `CompanionAI::begin`: configure personalities/relationships, reset emotions/movement/dialogue,
   open the memory archive, load `.rel`/`.per` sidecars, reset all four GRU states, queue the greeting,
3. publish the W3GR pointer if the model is loaded.

`update`:
1. drain client packets, `World::step`, dispatch SMSG events (unchanged),
2. `CompanionAI::update`: drain WorldEvents, update personalities/relationships/emotions, archive,
   schedule reactions, run at most one dialogue turn and one emotion emote,
3. periodic party stats/movement/save (unchanged).

`leaveWorld`: `CompanionAI::end` saves state and closes the archive, then the normal save and the
legacy brain sidecar run; the W3GR pointer is unpublished but the loaded model is kept for re-entry
and reset by the next `begin`.

`loadTacticalModel(path)` is optional; a missing/invalid file leaves W3NN and the Utility AI in
control. `login.cpp` tries the profile path, then the legacy `sdmc:/3ds/w3dproto/party.w3gr` for
Vanilla.

---

## 10. Memory budget

Measured PC-side object sizes (`-fdump-record-layouts`):

| Component | Bytes |
|---|---|
| `TacticalPolicy` (29 808-byte W3GR payload + four states + metadata) | 30 264 |
| whole `CompanionAI` (personality, relationships, emotions, memory ring, dialogue queue) | 10 048 |
| `WorldEventBus` inside `World` | 9 248 |
| existing `party_en.w3lang` runtime | ~849 000 |
| language package on SD | 432 972 |
| **added AI RAM above the existing client** | **~49.6 KB + the existing language runtime** |

The 32 MB target is therefore not at risk from the added deterministic systems; the language package
is the dominant item and is already below 1 MB. This does **not** validate the 3DS wall-clock cost;
generation remains the item to measure on hardware. The model is only generated out of combat and
under a scheduler, so a slow generation cannot stall the 20 Hz simulation.

---

## 11. Testing

```bash
net/tests/run_offline.sh
```

New in this milestone:

* `tactical_gru_test`: W3GR load/checksum rejection, 58 checks including C++/Python golden hidden and
  score parity, independent states, per-companion resets, legacy 24-feature boundary.
* `offline_test` (268 checks): the existing 208 plus AI lifecycle, four personalities, directional
  relationships, verified heal event, no time decay, emotion reaction, verified emote whitelist,
  bounded event bus, conversation/episode memory, relationship/personality round-trips, profile
  isolation, torn-tail recovery, GRU integration and policy unpublish on leave.
* `offline_train/sample/party.w3gr`: trained on 20 collected episodes, 8 epochs, 12 000 rows;
  held-out 1 800 decisions, 100 % float, 100 % INT8, 0 illegal, 0 golden mismatches. This is an
  imitation result on a synthetic sample, not a claim of better combat than the teacher.

See `docs/OFFLINE_AI_2_REPORT.md` for the measured numbers.

---

## 12. Limitations and next steps

* New 3DS hardware timing, RAM high-water mark and long-session stability are still to be measured.
* The shipped sample party is warrior/priest/mage/rogue (the SQL/sample data's fourth class). A hunter
  is supported by the generic ranged profile and class one-hot, but no hunter-specific ability logic
  exists yet (no pet, no auto-shot).
* The language model is the existing compact character GRU flavour generator, not
  Brandon-Tiny-10M-Instruct. Its quality is deliberately bounded; facts and commands come from the
  deterministic layer. A larger instruction model was not evaluated for 3DS memory/CPU.
* Emotes are limited to the verified 1.12 built-in ids; `/thank`, `/gasp` and `/proud` are mapped to
  the nearest verified animation rather than invented.
* Memory retrieval is tag/kind/recency indexed, not embedding-based. That is intentional for RAM and
  CPU; it is the documented next improvement if semantic recall proves insufficient.
* The tactical sample model predicts only the four actions the synthetic teacher used (ability, heal,
  retreat and a little reposition). More scenarios (interrupts, defensive tools, ranged kiting) are
  needed before claiming broad tactical parity. The legal mask and Utility AI remain safe fallbacks.
* No line of sight, no pathfinding around geometry; movement is incremental steering, as before.

---

## 13. W3SLM: Brandon-Tiny conversational model (experimental)

Target: **178 MB CIA only**. The 124 MB `.3dsx` mode does not have enough free application
memory for an 11 MB model plus the streamed world; the CIA has room.

Implemented:

* `net/offline/slm/brandon_slm.hpp/.cpp` — W3SLM v1 loader and incremental INT8 inference for the
  full Brandon-Tiny architecture: 24 logical layers from 12 shared blocks, GQA (8/2 heads), RoPE,
  RMSNorm, SwiGLU, DenseFormer depth averaging, value residual, four register tokens, tied
  embeddings/output, SentencePiece BPE tokenizer.
* `tools/offline_train/export_brandon.py` — safetensors -> INT8 W3SLM (per-row scales), sample
  prompt/golden ids, vocabulary and scores.
* `net/tools/brandon_bench.cpp` — PC/3DS benchmark.
* `CompanionAI` — free-form player chat is routed to the SLM when it is loaded; commands,
  grounded answers and combat lines remain deterministic. On the 3DS generation runs on a worker
  thread (`threadCreate`, 96 KB stack) so the main/render thread is not blocked.
* `OfflineSession::loadSpeechModel()` + `ProfilePaths::speechModel`:
  `sdmc:/3ds/w3dproto/party_slm.w3slm` (or the profile-specific path).

Runtime stats are written to `slm_reply.txt` / `slm_bench.txt` on 3DS:
`gen`, `prefill_ms`, `gen_ms`, `gen_tps`.

Measured (Azahar, emulator, not hardware):

| Test | Result |
|---|---|
| standalone 3DS build, 55-token prompt | 3.36 tok/s, ~337 ms/token |
| inside the 178 MB CIA, same model | prefill 8.7 s, 18 tokens in 1.46 s (**11.65 tok/s**) |
| PC | ~600 tok/s, prefill 109 ms |

The in-game CIA is faster than the standalone `.3dsx` because the CIA runs in the New 3DS
178 MB / 804 MHz mode. These are still emulator numbers; real-hardware timing is pending.

Quality: the base checkpoint is coherent English but hallucinates and ignores persona; it needs
fine-tuning on the WoW3DS companion corpus (the existing 14k examples can be converted to ChatML).
The engine speed and memory path are the feasibility result; dialogue quality is not claimed.

Golden check: the PC C++ INT8 runtime matches the PyTorch float model on the exported greedy
prompt for the first **8/8** tokens. The 3DS mark is the same model/format; the in-game log
(`slm_reply.txt`) is the source of truth for device speed.
