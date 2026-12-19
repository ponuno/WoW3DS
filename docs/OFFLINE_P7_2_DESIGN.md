# Offline P7.2 - hybrid conversational party AI

P7.2 adds a small English conversational layer to the four offline companions without changing
online mode, `GameSession` authority or the deterministic Utility AI. The design is hybrid:

```
player text
   |
   +-- deterministic command engine (intents, entities, validation, World actions)
   |        |
   |        +-- grounded templates from live game state
   |
   +-- one shared Pure GRU (personality-tagged prompt) -> flavour reply
            |
            +-- deterministic template fallback
```

The model creates personality. The game engine supplies facts. The command engine controls
actions.

## 1. Files

| Path | Role |
| --- | --- |
| `tools/party_lang/gen_corpus.py` | 14,000 original English WoW3DS examples with metadata and conversation splits |
| `tools/party_lang/model.py` | Pure GRU (token + positional embedding, memory gate, writer, LayerNorm) |
| `tools/party_lang/train_party_lm.py` | Track A scratch / Track B TinyStories fine-tune / optional Track C mix |
| `tools/party_lang/export_w3lang.py` | Q15 package, vocabulary, templates, intents, personalities, golden vectors |
| `tools/party_lang/quant_bench.py` | FP32 / Q15 / INT8 quality comparison |
| `tools/party_lang/vocab.py` | the exact 98-character TinyStories vocabulary |
| `tools/party_lang/templates.py` | deterministic grounded-response templates and profiles |
| `net/offline/party_lang.hpp/.cpp` | package loader, CRC, Q15 dequantization, bounded generation, golden self-test |
| `net/offline/party_brain.hpp/.cpp` | parser, entity resolution, safety, memory, LM prompt construction, World hooks |
| `net/tools/w3lang_bench.cpp` | PC load/memory/parity/latency harness |
| `tools/party_lang/party_en.w3lang` | release package (English only) |

## 2. Dataset and tokenizer

- 14,000 examples, split 11,213 / 1,534 / 1,253 by conversation, never by line.
- Categories: combat, exploration/travel, social, equipment, personalities, memory, commands,
  status questions, trade.
- Metadata per example: speaker, personality, scenario, emotion, context turn, intended
  response, intent.
- The corpus uses only the 98-character TinyStories vocabulary (`<`, `>`, `'`, digits and
  punctuation included); every example is validated against it.
- Tag format: `<scenario>` on the first line and the style tag directly beside the response:
  `<bot><mage><sarcastic> ...`. This is what makes the four voices distinguishable after a
  short prompt.
- Command paraphrases are exported to `commands.json` and embedded in the package (`INTT`).

## 3. Model and language package

- One shared Pure GRU for all companions, 124 dimensions (211,147 parameters) selected.
- Token embedding + positional embedding at every token; GRU cell with memory input; priority
  gate; memory writer; LayerNorm; character head.
- Positional embeddings are added by the C runtime. The upstream C reference omitted them; this
  is the P7.2 parity fix.
- The upstream anchor trick is inference-only and disabled.
- `party_en.w3lang` (433 KB): header + CRC32, `CONF`, `VOCB`, `Q15W`, `TMPL`, `INTT`, `PERS`,
  `GOLD`. Q15 scale 4096 (0 clipped weights), dequantized once at load.
- The loader validates magic, version, file size, section bounds and CRC. Generation uses fixed
  stack buffers and never allocates.

## 4. Command engine and safety

`PartyBrain::parse` maps English to one of the fixed intents (follow, stay, assist, focus, tank,
heal me, hold DPS, release, regroup, prepare, passive/defensive/aggressive, retreat, give junk,
give/take/equip/unequip, auto-equip, role, loot mode/rate/rare, status mana/health/gear/bag,
inventory, why-not-attacking, ready, greet, thanks, joke, chat).

Pipeline:

1. normalise text, resolve companion by explicit name first, then class/role;
2. match the most specific intent (questions and management before generic combat words);
3. extract item/number/target;
4. ambiguous single-target requests return a clarification, never a guess;
5. execute through `World` (`setAllPartyCommands`, `transferItem`, `equipFromBag`, roles, loot,
   `focusGuid`, ...);
6. fill a deterministic template from live values or ask the LM for flavour.

The LM never executes an action and never supplies a number. `status_mana`, `status_health`,
`why_not_attacking`, `ready`, gear/bag and give/take answers are built from the `World` state.

Held-out intent set: 60 paraphrases, 100 % accuracy in the PC test.

## 5. Game knowledge

The brain reads the player and companion entities directly:

- health, power and maximums, power type;
- class, role, level, alive state;
- equipment ids and bag ids through the item registry;
- target guid, victim, casting state, hold-DPS/passive/defensive mode, distance;
- loot settings and player money;
- item templates and names from the pack.

Examples:

```
Player: Mira, how much mana do you have?
World: power 64 / 100, no encounter
Reply: 64% mana. Try not to waste it.

Player: Mira, why aren't you attacking?
World: victim 0, player target 32 yd away
Reply: That target is out of range. Move closer.
```

## 6. Memory

Explicit, bounded, per companion:

- 8 recent player/companion turns, used to build the next prompt (60 s context window);
- last reply and timestamp for duplicate suppression;
- a relationship counter for future shared-event memory;
- event cooldowns (7 s) and duplicate filters (20 s) for loot/level-up/wipe lines.

The GRU hidden state is **not** used as persistent storage; each generation starts clean and the
memory is supplied in the prompt. The engine resets when the world is left. A small sidecar
`<save>.mem` stores the last exchange and relationship per companion at `leaveWorld` and loads
it again at `enterWorld`, so the conversation survives a game restart without another save-format
migration. Richer structured game-event memory (bosses, loot history, assistance) is future work.

## 7. Personalities

One model, four profiles:

| Companion | Class | Style |
| --- | --- | --- |
| Brom | warrior | confident, protective, direct, tactical |
| Elara | priest | supportive, calm, caring, cautious |
| Mira | mage | intelligent, sarcastic, curious, slightly arrogant |
| Rik | rogue | opportunistic, independent, sarcastic, greedy |

Tags `[class][personality]` are inserted immediately before the response, and each profile has
its own templates for grounding and fallbacks. The bake-off's persona probe produced four
distinct lines for the same prompt.

## 8. Integration

- Party chat text (without a `/` command) goes to `World::handlePartyChat` -> `PartyBrain::handle`.
- The reply is emitted as a normal `SMSG_MESSAGECHAT` from the companion, so the existing chat UI,
  names and chat log are unchanged.
- The old canonical parser is retained as `handleLegacyPartyChat` for reference; P7.2 routes
  through the brain, which covers the P6 commands used by the regression suite.
- The 3DS loads `sdmc:/3ds/w3dproto/party_en.w3lang` at offline start. If the file is missing or
  corrupt, the brain still answers from deterministic templates and the game runs normally.
- Retaliation: `applyDamage` records the last hostile attacker on the player and every companion.
  `chooseTarget` gives that attacker priority for 6 seconds before the normal follow/stay/
  defensive rules, so a hit on the player or on any companion starts the fight immediately.
  `passive` and `hold dps` are checked first and still override retaliation.
- The offline perf line now appends `chat <ms>, lang <generated>/<last ms>` so the next console
  run measures the real command+generation cost.
- No network access, no changes to online packets, no change to the 20 Hz simulation.

## 9. Performance (PC measured; 3DS pending)

| Metric | Value |
| --- | --- |
| Package | 432,972 bytes |
| Runtime memory (float weights + buffers) | ~849 KB |
| Load + validation | 3.2 ms |
| Generation | 6.53 ms avg / 7.62 ms max per 110-char reply |
| Golden max logit error (C vs Python Q15) | 1e-5 |
| Combat simulation | untouched (separate 20 Hz step) |

The New 3DS numbers must be measured on hardware; the subsystem is well under the 12 MB ceiling
and the response budget, but the report does not present PC figures as device results.

## 10. Testing

- `offline_test`: language package load, CRC, golden vectors, generation, four profiles,
  grounded templates, 60-phrase intent accuracy, natural-language actions, memory.
- `run_offline.sh` copies the release package into `build/offline` and passes it to the test.
- `w3lang_bench`: load, memory, parity and generation timing on the host.
- `quant_bench.py`: FP32/Q15/INT8 quality comparison.

## 11. Deliberate gaps

- English only (`party_en.w3lang`); the format and tag scheme are localisation-ready.
- No Track C mixed training (TinyStories text not in the repository); the optional experiment
  is documented.
- Genuine integer INT8 kernel not shipped; Q15 is the production path and INT8 was evaluated in
  simulation with per-row scales.
- Save-persistent character memory is a compact sidecar (last exchange + relationship); richer
  structured game-event memory and learned intent classification (fastText) are future work;
  the deterministic parser is the safety baseline.
- The 0.2M char GRU is a flavour generator. It is intentionally not trusted for facts or
  commands.
