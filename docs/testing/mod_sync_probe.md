# In-Game Probe Plan: Mod Synchronization Hypotheses (`build 40444`)

Purpose: Verify runtime behavior that static analysis of *Transport Fever 3* (`build 40444`, GOG, Windows x64) leaves open in [`docs/research/mod_sync.md`](../research/mod_sync.md).

Rules (per [`docs/testing/README.md`](README.md)):
- Run only inside the batched local test session on a **copy** of a save; exit the game **without saving**.
- Target install: `C:\GOG Games\Transport Fever 3\`. Leave other installs untouched.
- Record raw logs/screenshots locally under `C:\Users\Daniel\mf3_re\`; back up `%APPDATA%\Transport Fever 3\save\` and `settings.lua` before testing Mod Hub subscriptions, and unsubscribe/restore test mods afterward.
- Tag all observations in the report as `[GAME]`, `[STAT]`, or `[HYPOTHESIS]`.

---

## Prerequisites

1. Pick one small, harmless public `mod.io` test mod (not currently in the local `C:\Users\Public\mod.io\10640\mods\` set; record its numeric `modhubModId` and `modId`).
2. Prepare a temporary duplicate copy of a tiny existing `UserMods` test mod (e.g. `mf3_spike`) with the same `modId` inside `%APPDATA%\Transport Fever 3\staging_area\` only for Probe 5, and remove it immediately after collecting logs.

---

## Probe 1: Privileged Script Context & `ModManagementMode`

**Goal:** Determine where `api.modhub.*` can execute without throwing `"API can only be used by privileged (non-moddable) scripts"` and what `ModManagementMode` permits downloads.

1. Test invoking a benign read-only privileged function (`api.modhub.getBackendIDs()` and `api.modhub.getUserInfo(backendId)`) from:
   - a `--script` console/startup script run (`TransportFever3.exe --script ...`),
   - a Main Menu UI/React replacement or menu script context,
   - an in-game `ModEntryPointExtension` callback (expected failure `[STAT]` because `CGameUI` passes `privileged = 0`).
2. Compare `api.modhub.getModManagementState(backendId)` in the Main Menu (`ModManagementMode.Full`) vs paused in-game (`ModManagementMode.Restricted` / `Disabled`). Note whether calling `api.modhub.setModManagementMode(backendId, Full)` in-game triggers the `UserProfile::Step` assertion observed statically at `0x140d2c710`.

**Pass / Record:** Exact contexts where `api.modhub.*` succeeds vs throws, and whether `ModManagementMode` restrictions block `subscribeModAsync` / downloading.

---

## Probe 2: `ModRep` Refresh Without Process Restart

**Goal:** Verify whether a newly subscribed Mod Hub mod can be loaded in the same `TransportFever3.exe` process without restarting the game.

1. Start TF3 on Main Menu, signed into Mod Hub (`getUserInfo(backendId) ~= nil`). Capture `before_mods = mr:getInstalledMods()`.
2. Record timestamps (`os.clock` / wall time) and call:
   - `id = api.type.modhub.ModId.new(); id.value = "<test_modhub_id>"`
   - `req = api.type.modhub.SubscribeModRequest.new(id)`
   - `api.modhub.subscribeModAsync(backendId, req, callback)`
3. Poll `api.modhub.getModSubscriptionState(backendId, id)` and `api.modhub.getModInstallState(backendId, id)` until `InstallState.Installed` (value `3`). Check whether callback errors or disk files under `C:\Users\Public\mod.io\10640\mods\<id>\` appear.
4. Immediately check `mr:exists(modId)` and `mr:getInstalledMods()` before calling any refresh:
   - **Step A (no refresh):** Does `ModRep` already list `<modId>`?
   - **Step B (`app.refreshMods()`):** Call `app.refreshMods()`, wait 1–2 ticks/frames, and re-check `mr:exists(modId)` and `stdout.txt` (`Refreshing Mods`, `new ModHubMod was installed...`).
   - **Step C (`restartModBackendAsync`):** If Step B still returns `false`, call `api.modhub.restartModBackendAsync(backendId, cb)`, re-check `mr:exists(modId)` and `app.refreshMods()`.
5. Pass the newly installed `<modId>` into `info = api.type.SaveGameDetails.new(saveData.info)` and invoke `app.loadGame(saveId, false, info)` in the same session. Check `+ Active mods:` in `stdout.txt`.
6. If any step above fails to mount `<modId>`, restart `TransportFever3.exe` once and re-run `app.loadGame` to confirm `RESTART_REQUIRED` fallback works cleanly.

**Pass / Record:** Exact step (A, B, C, or process restart) at which `ModRep:exists` becomes `true` and `app.loadGame` mounts the mod in `+ Active mods:`.

---

## Probe 3: Missing-Mod Query Latency & `GetModInstallInfo` Assert Guard

**Goal:** Ensure querying missing/unsubscribed mods does not freeze the UI (`MPFever` Issue #92 pattern) and verify safe guard conditions.

1. Measure wall-clock elapsed time (`getApplicationTime` or C++ high-resolution timer across 50 iterations) for:
   - `mr:exists(missingModId)`
   - `api.modhub.getModSubscriptionState(backendId, missingHubId)`
   - `api.modhub.getModInstallState(backendId, missingHubId)`
   - `api.modhub.getInstalledMods(backendId)`
   - `mr:getInstalledMods()`
2. Verify separately whether calling `api.modhub.getModInstallInfo(backendId, missingHubId)` crashes due to the `it != m_data->installations.end()` assert (`0x1438ac0f0`) or returns cleanly when gated by `getModInstallState(...) == Installed`. (Guard test with non-production probe only; keep normal code gated on `Installed`.)

**Pass / Record:** Per-call latency distribution (`ms`), presence or absence of UI stalls, and safe call order.

---

## Probe 4: Logged-Out / Offline `mod.io` Behavior

**Goal:** Capture exact return values and error payloads when Mod Hub credentials are absent or network access is unavailable.

1. Log out of Mod Hub in Main Menu (or test a clean profile without Mod Hub login / with offline network on GOG).
2. Verify `api.modhub.getUserInfo(backendId)` returns `nil`.
3. Attempt `api.modhub.subscribeModAsync(backendId, req, cb)` and poll `getModInstallState(backendId, id)`:
   - Record `AsyncResult:isSuccess()`, `AsyncResult:getError().code`, `debugMessage`, `localizedMessage`, and `fields`.
   - Record `InstallState` transitions (e.g., `None`, `DownloadPending`, `MiscError`).
4. Check `C:\Users\Public\mod.io\10640\metadata\state.json` on disk before and after.

**Pass / Record:** Exact error code/strings and `InstallState` values for mapping to `MODHUB_NOT_LOGGED_IN` vs `MODHUB_UNAVAILABLE`.

---

## Probe 5: `staging_area` Override, Cache File Stability, and `modParams` Parity

**Goal:** Close remaining filesystem & `app.loadGame` edge cases.

1. **Duplicate `modId` precedence:** With the same `modId` present simultaneously in `%APPDATA%\Transport Fever 3\staging_area\` and `%APPDATA%\Transport Fever 3\mods\` (or `C:\Users\Public\mod.io\10640\mods\`), launch the game, inspect `ModRep:getModSource(modId)`, load the save copy, and inspect `stdout.txt` (`UserProfile::RefreshMods` / `+ Active mods:`) to confirm which backend wins and whether `RefreshMods` emits duplicate warnings.
2. **Generated files after install/load:** Compare recursive SHA-256 of the newly subscribed `C:\Users\Public\mod.io\10640\mods\<id>\` directory immediately after download vs after loading and exiting a save copy (check whether `texture_metadata_cache.lua` or `_content.json` is created or modified locally).
3. **`app.loadGame` `SaveGameDetails` override:** Load a save copy while passing a modified `info.mods` order and non-default 1-based `info.modParams` (keeping `info.modParams[""]` intact) into `app.loadGame(saveId, false, info)`. Verify the resulting `+ Active mods:` and `mod params:` blocks in `stdout.txt` match the supplied arguments verbatim.

**Pass / Record:** Observed `modSource` winner on duplicates, list of any files created/changed on disk under `mods/<id>/`, and exact `mod params:` log excerpt.
