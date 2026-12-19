# PartyBot neural policy — training pipeline

The runtime controller on the console is the deterministic Utility AI in
`net/offline/offline_bots.cpp`. This folder trains the optional tiny MLP that can replace its
*tactical category choice*, while the legal-action mask and the emergency rules stay deterministic.

## 1. Record the teacher

```bash
build/offline/w3doffline --gen-data teacher.csv 60 build/offline/offline_sample.w3do
```

`--gen-data` runs the real `World` and Party Director (never the model), randomises the encounter
(including a fifth of episodes starting wounded), and records one CSV row per subsampled bot
decision:

```
f0..f23, action, legal_mask, reward, role
```

The reward is the episode outcome (+1 party survived, −1 player died, 0 otherwise) written into every
row of that episode.

## 2. Train and export

```bash
python tools/offline_train/train_policy.py \
  --data build/offline/teacher.csv --out build/offline/party.w3nn --epochs 40
```

or, with PyTorch installed:

```bash
python tools/offline_train/train_policy_torch.py \
  --data build/offline/teacher.csv --out build/offline/party.w3nn --epochs 60
```

Both produce the same `W3NN` file, the bit-exact `.golden` vectors and a `.report` JSON. The stdlib
trainer exists because the development PC used for this milestone has no PyTorch; it implements a
24→16→8 MLP with momentum SGD, then quantises with the helper both paths share (`w3nn.py`).

## 3. Verify

```bash
python - <<'PY'
import sys; sys.path.insert(0, "tools/offline_train")
import w3nn
m = w3nn.from_bytes(open("build/offline/party.w3nn", "rb").read())
print("mismatches", w3nn.verify_golden(m, open("build/offline/party.w3nn.golden").read()))
PY
```

`net/tests/run_offline.sh` does this automatically and then runs the C++ runtime against the same
golden vectors.

Copy `party.w3nn` to `sdmc:/3ds/w3dproto/offline/party.w3nn` to enable it on the console. If the file
is missing or invalid, the deterministic AI is used; a bad model can never stop the game.

A trained sample policy (the one produced by the command above on the sample dataset, 628 bytes) is
checked in as `tools/offline_train/sample/party.w3nn`, together with its `.golden` vectors and
`.report`. It imitates the deterministic teacher at 99.2 % on the held-out split.

## Design notes

* Inputs are the documented 24-feature contract, INT8 in `[0,127]` (fraction of 1).
* Weights are INT8 with a per-layer power-of-two shift; biases are INT32 in units of 127²·b.
* The legal-action mask is applied after inference. Emergency heals, taunts, retreats and invalid
  targets are decided before the model runs.
* Training never sees a framebuffer; it sees the same tactical features the runtime has.
* The benchmark (`w3doffline --bench`) compares deterministic and MLP controllers on held-out
  encounters. On the sample dataset both complete 20/20; no behavioural advantage was demonstrated,
  so the deterministic controller remains the default.

---

# W3GR: the recurrent tactical policy (Companion AI 2.0)

`W3NN` stays the 24-feature compatibility fallback. The new recurrent path is **W3GR v1**:

```
64 features -> Dense 64 (ReLU) -> GRU 64 -> 8 tactical categories
```

One shared model, four independent GRU hidden states. Weights are INT8, activations Q14, and the
Python reference (`w3gr.py`, also exposed as `w3gru.py`) executes exactly the same integer
expressions as `net/offline/tactical_gru.cpp`.

## Collect ordered sequences

```bash
build/offline/w3doffline --gen-sequences build/offline/sequences.csv 80 build/offline/offline_sample.w3do
python tools/offline_train/collect_sequences.py --inspect build/offline/sequences.csv
```

Rows are `episode, bot, step, features(64), action, mask, reward, role`. Each `(episode, bot)`
pair is one ordered sequence for truncated BPTT. The teacher is still the deterministic Utility AI.

## Train, quantise, export

```bash
python tools/offline_train/train_tactical_gru.py \
  --data build/offline/sequences.csv --out build/offline/party.w3gr \
  --epochs 8 --chunk 32
```

The trainer uses masked cross-entropy (illegal actions get `-inf`), weights wipe episodes a little
more heavily, and reports float and INT8 held-out accuracy. Export writes `party.w3gr` (29 808
bytes) and `party.w3gr.golden`.

## Evaluate what matters

```bash
python tools/offline_train/evaluate_tactical_gru.py \
  --model build/offline/party.w3gr --data build/offline/sequences.csv \
  --holdout 6 --golden build/offline/party.w3gr.golden
```

It reports legal-action rate (must be 100 %), per-role accuracy, action distribution and the share
of decisions below the C++ confidence threshold (those fall back to W3NN, then Utility AI).

## Runtime parity

```bash
build/offline/tactical_gru_test build/offline/party.w3gr build/offline/party.w3gr.golden
```

The C++ test checks the golden vectors, four independent states, per-companion resets, the 1 500-step
chain cap, the checksum, and the 64/24 feature compatibility boundary.

A trained sample (8 epochs, 20 episodes, 100 % held-out float and INT8 accuracy, 0 illegal actions,
0 golden mismatches) is checked in as `tools/offline_train/sample/party.w3gr` with its `.golden` and
`.report`. Accuracy on this small synthetic teacher set is not a claim of 3DS combat quality; the
legal mask and deterministic fallbacks remain authoritative.
