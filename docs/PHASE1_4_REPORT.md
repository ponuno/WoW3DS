# Phase 1–4 implementation report

Date: 2026-11-17. Target: New Nintendo 3DS. The starter package's contract is in
`docs/PHASE1_4_IMPLEMENTATION.md`; this file records what was actually changed and tested.

## Baseline and numbering

The tree already had P6 (save v2 with item instances, W3DO v2 with item/loot fields) and P7.2
(conversational AI). The package was written against a v1 tree, so the implementation keeps
backward compatibility while moving forward:

- save identity is **save v3** (v1/v2 still load; empty identity is legacy Vanilla);
- W3DO `META` is added to **W3DO v2** (v1 and legacy v2 without META are unlabelled Vanilla);
- the existing `.w3do` payloads are not reinterpreted.

## Phase 1 — profile paths, identity and login/UI

Implemented:

- `net/offline/offline_profile.hpp` (from the starter package, extended with a profile-specific
  `languageModel` path and `offlineProfileAcceptsPack`).
- Independent `ProfilePaths` for Vanilla and Turtle: roots, world pack, sample pack, save, neural
  policy, language package, `assets/`, and Vanilla-only legacy inputs.
- `LoginFlow::offlineProfile_`, config key `offline_profile`, parse/save in `login.cfg`.
- `GlueAction::ToggleOfflineProfile`; the bottom-left login button now shows
  `World: Vanilla` / `World: Turtle` and toggles the profile. The top-screen **Offline** button
  launches the selected profile.
- `startOffline()` resolves the selected paths, creates `profiles/<id>/saves` and
  `profiles/<id>/assets`, loads the profile pack/model/language package, and migrates the old
  Vanilla save once (keeping `.legacy.bak`).
- Turtle with no pack fails with an actionable message; it never falls back to the Vanilla
  sample. Vanilla may use `world.w3do`, `world_sample.w3do`, the old global pack, or the built-in
  sample, in that order.
- Pack/profile mismatch is rejected before character selection.

The renderer's global `map*.w3dp` streamer is deliberately not switched in this stage (the
starter package explicitly defers the asset resolver); `assets/` is created and reserved per
profile. This is the one part of "separate resource paths" that remains a follow-up.

## Phase 2 — save identity and migration

Implemented:

- `OfflineSaveData::profileId` and **save v3**.
- v1/v2 saves decode with an empty profile ID; Vanilla accepts and writes v3; Turtle rejects
  legacy unlabelled saves.
- A save whose identity differs from the selected profile fails closed with a clear error before
  character selection.
- New saves write the selected profile ID; `.bak`/corrupt quarantine behavior is preserved.
- The one-time Vanilla migration copies `sdmc:/3ds/w3dproto/offline/profile.w3d` to the Vanilla
  profile save and keeps `.legacy.bak`.

Tests: profile paths differ, Vanilla save v3, Turtle↔Vanilla save rejection, legacy v1 Vanilla
migration, Turtle rejects legacy, Vanilla rejects Turtle.

## Phase 3 — W3DO v2 META and v1 compatibility

Implemented:

- `WorldData` identity fields and a `META` decoder:
  `u16 metadataVersion, str profileId, str sourceCore, str sourceRevision, u32 fingerprint, u32 flags`.
- v2 pack loader accepts `META`; duplicate section tags are rejected; v1/v2 bounds preserved.
- v1 packs remain readable as unlabelled Vanilla; a real 3,088-byte v1 sample is kept at
  `tools/offline_data/sample/northshire_v1.w3do` and loaded by the test suite.
- Exporter: `--profile {vanilla,turtle}`, `--synthetic` (Turtle sample only), `--revision`, META
  emission, duplicate-section and META validation, `--verify` report.
- Sample packs: Vanilla v2 (META vanilla) and a **synthetic** Turtle v2 used only for profile
  tests. No real Turtle database is fabricated.

Tests: Vanilla META, Turtle META, v1 pack load, duplicate-section rejection, exporter verify.

## Phase 4 — SQL adapter boundary

Implemented:

- `tools/offline_data/adapters/` (`MangosAdapter`, `TurtleAdapter`, `get_adapter`), with the
  circular-import bug fixed.
- Exporter uses `get_adapter(args.profile).normalize(load_sql_tables(...))`; Turtle accepts the
  verified MaNGOS table family and errors with the observed table names for unknown schemas.
- `tools/offline_data/test_adapters.py`: 5 checks, all pass.
- `run_offline.sh` runs the adapter tests and generates the synthetic Turtle pack for the
  acceptance suite.

Real Turtle SQL import is **not** claimed: the actual Turtle dump/CREATE TABLE definitions are
still required before custom table/column mappings can be added. Vanilla SQL import is unchanged.

## Test and build results

```
ADAPTERS: 5 checks, 0 failed -> PASS
M3 LOCAL COMBAT: PASS
OFFLINE CORE: 208 checks, 0 failed -> PASS
OFFLINE TESTS PASSED
```

`proto3ds` `make -j8`: **exit 0** (New 3DS build, including the login/profile UI changes).
`w3dproto.3dsx` 10,215,892 bytes; `w3dproto.cia` 9,171,904 bytes.

## Deployment (Vanilla profile, SD and Azahar)

```
H:/3ds/w3dproto/profiles/vanilla/world_sample.w3do   4,651 B (META vanilla)
H:/3ds/w3dproto/profiles/vanilla/party.w3nn             628 B
H:/3ds/w3dproto/profiles/vanilla/party_en.w3lang    432,972 B
H:/3ds/w3dproto/profiles/vanilla/saves/               (created; legacy save migrates here)
H:/3ds/w3dproto/profiles/vanilla/assets/              (created)
H:/3ds/w3dproto/profiles/turtle/saves|assets/         (created; no pack installed)
H:/cias/w3dproto-offline-2026-11-17.cia
```

The same layout was copied to the Azahar virtual SD. The synthetic Turtle sample is **not**
deployed to the console: it exists only in `build/offline` for tests.

## Commits

- baseline: `5e2390c` (P6/P7.2 tree)
- Phase 1–2: `84122c2` — independent profiles/paths and save identity
- Phase 3: `b71ec69` — W3DO v2 META and v1 compatibility
- Phase 4: `8b50525` — SQL adapters, acceptance tests and documentation

## Still requires verification / follow-up

1. Real New 3DS profile switch: no large allocation, no duplicated world pack, button redraw.
2. Real Turtle world pack exported from the owner's Turtle SQL (`META.profileId=turtle`).
3. Streamer/asset resolver switch to `profiles/<id>/assets` (explicitly deferred by the package).
4. Turtle-specific class/race/spell semantics in the offline simulation.
5. Optional per-character save files and party/companion persistence (separate follow-up; the
   current save is one profile save with a roster).
