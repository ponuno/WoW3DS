# WoW3DS offline profiles — implementation slice for phases 1–4

> **Adaptation note for this tree (post-P6/P7.2):** P6 already uses save version 2 for item
> instances and W3DO version 2 for item/loot metadata. Profile identity therefore advances the
> save to **version 3** (v1/v2 remain readable and migrate only into Vanilla), and `META` is added
> to **W3DO v2** (legacy v2/v1 packs without `META` are unlabelled Vanilla). The acceptance
> criteria below are implemented with those numbers; see `docs/PHASE1_4_REPORT.md` for the
> changes and test results.

## Repository audit

The current offline path is hard-coded in `proto3ds/source/login.cpp`:

- `kOfflinePackPath` points to `sdmc:/3ds/w3dproto/offline.w3do`.
- `kOfflineSamplePath` points to `offline_sample.w3do`.
- `kOfflineSavePath` points to `offline/profile.w3d`.
- `kOfflineModelPath` points to `offline/party.w3nn`.
- `LoginFlow::startOffline()` always loads the same pack and calls `OfflineSession::setup()` with the same save path.

`OfflineSession` and the W3DO loader are currently 1.12.1-oriented. The online login flow already knows about Turtle's 1.18.1 auth build 7272 / world build 5875, but that does not make the offline simulation Turtle-compatible.

## Profile contract

`net/offline/offline_profile.hpp` is the common path/identity contract. The login screen should persist:

```ini
offline_profile=vanilla
```

or:

```ini
offline_profile=turtle
```

The touchscreen's current bottom-left Offline button should become a profile toggle. The top-screen Offline button should continue to launch the selected profile. This keeps the current main-menu flow intact.

### Required `LoginFlow` changes

1. Include `offline/offline_profile.hpp`.
2. Add `ProfileId offlineProfile_ = ProfileId::Vanilla;`.
3. Parse `offline_profile` in `LoginFlow::init()`.
4. Write it in `saveConfig()`.
5. Handle a new `GlueAction::ToggleOfflineProfile` by switching `offlineProfile_`, saving config and touching the UI.
6. Add `offlineProfileName` to `GlueModel`; display `World: Vanilla` / `World: Turtle` on the touchscreen.
7. In `startOffline()`, resolve `const ProfilePaths& paths = profilePaths(offlineProfile_)`, create the profile root plus `saves/` and `assets/`, and load `paths.worldPack`.
8. Vanilla may fall back to the built-in sample and may migrate the old global Vanilla pack/save. Turtle must not silently load the Vanilla sample: if its `world.w3do` is absent, show an actionable message that a Turtle pack must first be exported.
9. Pass `paths.savePath` and the profile key to `OfflineSession::setup()`.
10. Load the neural model from `paths.aiModel`.

Do not switch the renderer's global `map*.w3dp` paths until the streamer/asset resolver has been changed to accept an asset root. The profile path contract reserves `assets/` for that follow-up; a UI that selects Turtle while still streaming Vanilla map packs would be misleading.

## Save identity and migration

The save format should advance from version 1 to version 2. Add a bounded `profileId` string to `OfflineSaveData` and serialize it after `playTimeSec`.

- Version 1 saves decode with an empty profile ID.
- An empty profile ID may be migrated only when opening the Vanilla profile.
- A non-empty ID that differs from the selected profile must fail closed with a clear error.
- Turtle must never accept a legacy v1 save.
- New saves always write the selected profile ID.

The current Vanilla save at `sdmc:/3ds/w3dproto/offline/profile.w3d` can be moved to the new Vanilla path once, preserving a `.legacy.bak` copy. Never move it into the Turtle directory.

## W3DO v2 metadata

Keep the current section table and all existing section encodings. Add one optional `META` section in version 2:

```text
u16 metadataVersion = 1
str profileId             "vanilla" or "turtle"
str sourceCore            e.g. "vMaNGOS", "CMaNGOS", "Turtle"
str sourceRevision        optional database/core revision
u32 sourceFingerprint     FNV-1a over the normalized source metadata
u32 featureFlags          exporter/runtime capability flags
```

Rules:

- W3DO v1 remains readable and is treated as unlabelled Vanilla data only.
- W3DO v2 requires `META`.
- The selected profile must match `META.profileId`.
- Unknown section tags remain skippable.
- Do not reinterpret the existing `INFO`, `CREA`, `SPWN`, `LOOT`, `ITEM`, `SPEL`, `QUES`, `BOTS`, or `HOST` payloads in v2.
- Keep the 64-section / 64-MiB bounds and add duplicate-section rejection.

## SQL adapter boundary

The adapter package included here normalizes known table names without pretending that every fork has identical columns.

- `MangosAdapter` is the current Vanilla vMaNGOS/CMaNGOS table-name boundary.
- `TurtleAdapter` is intentionally strict. It accepts the same verified MaNGOS table family and reports the observed table names when the schema is unknown.
- Do not infer a Turtle schema from the client version. The actual Turtle database dump or `CREATE TABLE` definitions are required before adding custom table/column mappings.

Integrate it in `export_offline_data.py` after `load_sql_tables()`:

```python
from adapters import get_adapter
tables = get_adapter(args.profile).normalize(load_sql_tables(args.sql))
```

Add `--profile {vanilla,turtle}` and write the corresponding `META` section. `--sample` should default to Vanilla; a Turtle-labelled sample must be explicitly synthetic and must not be described as a real Turtle database export.

## Phase acceptance tests

1. Vanilla and Turtle paths resolve to different roots, world packs, saves and AI models.
2. Changing the selected profile persists after restarting the app.
3. Vanilla W3DO v1 still loads.
4. W3DO v2 with `META.profileId=vanilla` loads only in Vanilla.
5. W3DO v2 with `META.profileId=turtle` loads only in Turtle.
6. A Turtle launch with no Turtle world pack fails with a clear message; it never falls back to the Vanilla sample.
7. A Vanilla v1 save migrates to a Vanilla v2 save.
8. A Vanilla save copied into Turtle is rejected before character selection.
9. A Turtle save copied into Vanilla is rejected.
10. Online Vanilla and Turtle login/protocol flows remain unchanged.
11. On New 3DS, the profile switch itself performs no large allocation and does not duplicate the world pack in RAM.

## Explicitly not complete in this slice

- Switching `streamer.cpp` and all world-asset consumers to a profile-specific `.w3dp` root.
- Real Turtle SQL import, until the exact Turtle schema is inspected.
- Turtle-specific class/race/spell semantics in the offline simulation.
- W3DO v2 C++/Python serialization and save-v2 migration integration.
- A successful New 3DS build/performance run.

These are implementation tasks, not assumptions.
