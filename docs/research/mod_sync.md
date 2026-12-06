# Mod Synchronization Specification and TF3 Verification (`build 40444`)

Status: Research & verified specification (`docs` only, no code changes).  
Target game: *Transport Fever 3* (`build 40444`, GOG, Windows x64).  
Target mod-sync architecture: v1 (MVP auto-sync over `mod.io`) + v2+ extension blueprint.

Verification tags used in this document:
- **`[STAT]`** — directly verified by inspecting TF3 script definitions (`api/tealdef`, `base/tealdef`, `base/content/*.zip`), filesystem contents (`C:\GOG Games\Transport Fever 3\`, `C:\Users\Public\mod.io\10640\`, `%APPDATA%\Transport Fever 3\`), `.sav` binary headers, `TransportFever3.exe`, or existing `MultiFever3` source files.
- **`[GAME]`** — observed in a running game session (only cited when backed by existing recorded observations, e.g. `docs/spike_40444.md`, `docs/MOD_SET.md`).
- **`[HYPOTHESIS]`** — design proposal or inferred runtime behavior not yet directly proven.
- **`[TO VERIFY]`** — requires in-game verification in the target environment (`docs/testing/mod_sync_probe.md`).

> **Clean-room and `net/` ownership notes:** Under `D-57` (`AGENTS.md` §1, `docs/DECISIONS.md`), adapting GPL-3.0 code from `MPFever` with full attribution is permitted, whereas `SwiftFever` and `FeverLink3` remain strictly forbidden. Any protocol or state-machine changes under `net/` (or coupled changes in `core/net/`) are handed off as a dedicated prompt to the external `net/` agent (`AGENTS.md` §5 item 10).

---

## 1. Version Scope

| Area | v1 (MVP) | v2+ (Extension) |
| :--- | :--- | :--- |
| **Allowed mod sources** | `builtin`, `dlc`, `modhub` (`mod.io`, game ID `10640` `[STAT]`), `mp_self` (the multiplayer mod itself) `[HYPOTHESIS]` | + `local` (non-Mod Hub mods) |
| **Fetching missing mods** | Automatic subscription via `api.modhub` `[HYPOTHESIS]` (see `[STAT]` privileged/menu constraints in §7) | + optional chunked P2P host → join transfer (opt-in) |
| **Host local mods** | Hard block on opening the lobby (fail-fast) | Host consent + join consent (size + code execution warning) |
| **Personal mods (UI-only)** | Disabled (100% identical mod list required) | Curated allowlist of strictly cosmetic/UI-only mods |
| **DLC** | 100% match required; no file transfer (`[STAT]` `autoActivate: true` on shipped DLCs) | Unchanged (hard legal/DRM boundary) |
| **Load order & `modParams`** | Enforced identically from host save `[STAT]` | Unchanged |

---

## 2. Manifest Schema (`ModSyncManifest`)

The manifest includes `protocolVersion`, `capabilities`, `source`, and `contentHash` from v1 so that v2 extensions do not require breaking the manifest structure `[HYPOTHESIS]`.

```json
{
  "protocolVersion": 1,
  "capabilities": ["modhub_sync"],
  "mpMod": {
    "modId": "my_mp_mod",
    "version": "1.0.0",
    "contentHash": "sha256:..."
  },
  "requiredDlcs": [
    {
      "modId": "urbangames_dlc_example",
      "revision": 1
    }
  ],
  "activeMods": [
    {
      "loadOrder": 0,
      "modId": "author_mod_name",
      "source": "modhub",
      "modhubModId": 1234567,
      "revision": 4,
      "cosmetic": false,
      "totalSizeBytes": 48234496,
      "fileCount": 142,
      "contentHash": "sha256:..."
    }
  ],
  "modParams": {
    "author_mod_name": {
      "spawn_rate": 1,
      "enable_feature": 0
    }
  }
}
```

### Field Rules and TF3 Build 40444 Reconciliation

- `activeMods` preserves the exact engine load order (`loadOrder` `0..N-1`; the engine runs `preRunScript`, `runScript`, and `postRunScript` in activation order; `[STAT]` `api/type/mod.d.tl:83-85`, `MOD_SET.md` §4). Note: in `.sav` `GameModDesc` vectors (`[STAT]`, §7.2), shipped DLCs (`urbangames_deluxe_upgrade_pack`, `urbangames_preorder_pack`) appear first inside the save's mod vector with `modSource = "DLC"`; if moved into `requiredDlcs`, DLC sorting vs save order must stay consistent with `mod_manifest.hpp`.
- `source` values in this specification: `builtin`, `dlc`, `modhub`, `mp_self` (plus `local` in v2). `[STAT]` Corresponding TF3 `modSource` strings in `GameModDesc` / `.sav` / `TransportFever3.exe` are `"BuiltInMods"`, `"DLC"`, `"mod.io"`, `"UserMods"`, and `"StagingArea"`.
- `modhubModId`: `[STAT]` For `mod.io` packages, `Modhub.ModId.value` (`api/type/modhub.d.tl:91-96`) is a decimal string ID (and numeric `ID` in `C:\Users\Public\mod.io\10640\metadata\state.json`). For non-ModHub packages inside `GameModDesc` (`api/type/mod.d.tl:55-68` and `.sav` headers), TF3 stores a prefixed string such as `"DLC,urbangames_deluxe_upgrade_pack"`, `"BuiltInMods,release/urbangames_no_costs"`, or `"UserMods,mf3_spike"`. Using `integer | null` (only set for `source == "modhub"`) avoids conflating `mod.io` numeric IDs with TF3's internal composite `modhubModId` string.
- `cosmetic`: `[STAT]` `Mod.ModDesc.cosmetic : boolean` exists in `api/type/mod.d.tl:95` (for instance `true` on shipped DLCs `urbangames_deluxe_upgrade_pack/mod.json` and `urbangames_preorder_pack/mod.json`).
- `mpMod`: validated prior to the rest of `activeMods`. `[HYPOTHESIS]` Note that in live saves (`MF3_PREP.sav`, `Sonda`), MF3 mods themselves (e.g. `mf3_spike_1`, `mf3_bridge_1`, `mf3_resync_1`) are ordinary enabled `UserMods` entries in the save header unless hidden or handled outside the mod folder; preflight validation should avoid rejecting the active session's own `mp_self` entry as an unsupported local mod.
- `modParams`: maps `modId` to key–value option selections matching TF3's save representation (`[STAT]` `SaveGameDetails.modParams : {string : {string : integer}}` in `api/type.d.tl:201`). See §7.2 for **1-based vs 0-based** indexing and base game settings under key `""`.
- **Wire encoding note (`net/`):** Current `MultiFever3` wire protocol (`docs/PROTOCOL.md` §1) uses canonical binary little-endian frames with zero floats rather than raw JSON payloads. Converting `ModSyncManifest` to a binary `MsgType` follows repo conventions while keeping the exact logical schema above.

---

## 3. Deterministic `contentHash` (`SHA-256`)

A matching `revision` integer in `mod.json` does not detect local edits or silent file substitutions (`[STAT]` e.g., local modifications inside an installed folder do not change `revision`). Both host and join compute `contentHash`:

1. Scan the physical mod directory returned by the engine (`api.modhub.getModInstallInfo()` for ModHub mods or disk discovery / `ModRep` resolution — see §7.1 for `ModRep::GetModDir` limitations).
2. Skip non-gameplay OS/VCS/log metadata files: `.DS_Store`, `Thumbs.db`, `desktop.ini`, `.git/`, and `.log` files.
3. Record each remaining file's path relative to the mod root in UTF-8 with `/` separators (the external spec normalizes paths to lowercase on Windows).
4. Sort paths lexicographically (bytewise over UTF-8).
5. Compute `SHA-256` over records formatted as:
   `<rel_path>\0<file_size_decimal>\0<file_sha256_hex>\n`.
6. Cache results in memory per `(path, dir_mtime, file_count)` and run hashing on a worker thread off the main UI/game thread.

### `[STAT]` Reconciliation With `MultiFever3` (`game_bridge/src/mod_collect.cpp` & `core/modset/mod_manifest.cpp`)

Direct comparison against the existing MF3 implementation on `main` and PR 37 (`D-83`) highlights four concrete divergences that must be resolved during implementation:

1. **File inclusion scope (critical for `mod.io` installs):**
   - Existing `mod_collect.cpp:118-127` hashes **only** `mod.json` and files under `content/**` excluding `_content.json` and `texture_metadata_cache.lua`. It ignores top-level `strings.json`, `readme.md`, `_metadata/`, `maps/`, and `tealdef/`.
   - Scanning all 68 installed mods in `C:\Users\Public\mod.io\10640\mods\` (`[STAT]`) shows:
     - 68/68 have `mod.json` and `content/`.
     - 40/68 have `texture_metadata_cache.lua`.
     - 15/68 have `_content.json`.
     - Many have top-level `strings.json` and `readme.md` (e.g. `6422905`).
   - Because `docs/MOD_SET.md:65` identified `_content.json` and `texture_metadata_cache.lua` as engine-generated/cook cache artifacts that can differ across installs, hashing everything except `.DS_Store`/`.git`/`.log` would cause false hash mismatches if the engine regenerates `texture_metadata_cache.lua` or `_content.json`. Either retain the `mod.json` + `content/` (minus `_content.json` and `texture_metadata_cache.lua`) rule from `mod_collect.cpp`, or verify experimentally `[TO VERIFY]` whether `mod.io` installs ever regenerate those files locally.
2. **Lowercase normalization vs case-sensitive canonical paths:** `core/modset/mod_manifest.cpp` (`is_valid_package_path`) currently validates UTF-8 case-sensitively without lowercasing. Lowercasing paths on Windows only works safely if case-folding collisions are rejected and cross-OS parity is preserved (Linux test presets run on case-sensitive filesystems).
3. **Directory `mtime` cache invalidation:** On Windows NTFS, modifying a file inside `content/...` does **not** update the root mod directory's `mtime` (`[HYPOTHESIS]` standard NTFS behavior). A cache key must check recursive file sizes/mtimes (or `state.json` / mod revision + directory walk metadata) rather than relying solely on root `dir_mtime` and `file_count`.
4. **Canonical byte format:** `core/include/mf3/core/modset/mod_manifest.hpp` already uses streaming `ISha256` (`BCrypt` on Windows) over canonical length-prefixed binary records `"MF3MSET\0"` (format 2) rather than text lines `<rel_path>\0<size>\0<hex>\n`; the choice of canonical record syntax only affects internal consistency as long as both peers run identical rules.

---

## 4. Handshake Messages (`Host <-> Join`)

| Message | Direction | Payload |
| :--- | :--- | :--- |
| `HELLO` | Join → Host | `protocolVersion`, `capabilities`, `mpMod` (`version`, `contentHash`), `modhubLoggedIn` (bool) |
| `MOD_MANIFEST` | Host → Join | Full `ModSyncManifest` object |
| `MOD_SYNC_STATUS` | Join → Host | State (`CHECKING`, `DOWNLOADING`, `VERIFYING`, `READY`, `FAILED`), progress (`completed`/`total`, active `modId`), error code list |
| `START_SESSION` | Host → Join | Signal to invoke `app.loadGame` with final `activeMods` order and `modParams` (sent only after all clients report `READY`) |

> **Transport & `net/` impact:** See §8 for how these messages interact with `MultiFever3`'s existing 4 KiB pre-handshake limit, `HELLO_REQ`/`HELLO_ACCEPT`, and `JOIN_READY`/`SESSION_START`.

---

## 5. State Machine

### Host

1. `VALIDATE_SAVE` — Read active mods, DLCs, and `modParams` from the selected save (`[STAT]` possible directly from `.sav` header before loading; see §7.2).
2. `CLASSIFY_SOURCES` — Classify each entry into `builtin` / `dlc` / `modhub` / `mp_self` (using `ModRep` / `GameModDesc.modSource` and `api.modhub.getInstalledMods()`).
3. `REJECT_UNSUPPORTED` — If any mod originates from `staging_area` (`"StagingArea"`) or local `UserMods` outside `modhub`/`mp_self`, block lobby creation and list blocking `modId` values.
4. `BUILD_MANIFEST` — Compute `contentHash` on a background thread and construct `ModSyncManifest`.
5. `LOBBY_WAIT` — Send `MOD_MANIFEST` to each join client after valid `HELLO`; keep session start disabled until all connected clients report `READY`.
6. `LAUNCH` — Broadcast `START_SESSION` and load the save (`app.loadGame`).

### Join

1. `HANDSHAKE` — Send `HELLO`, receive `MOD_MANIFEST`.
2. `PREFLIGHT_CHECK`:
   - `protocolVersion` or `mpMod` mismatch → `FAILED` (`MP_MOD_MISMATCH`).
   - Any missing entry from `requiredDlcs` → `FAILED` (`MISSING_DLC`).
3. `DIFF_LOCAL_MODS` — Compare `activeMods` against local `ModRep` and `api.modhub`:
   - `MATCH` — matching `modId` and identical `contentHash`.
   - `SHADOWED_BY_STAGING` — `modId` present in `staging_area` (hypothesized to shadow Mod Hub copy `[TO VERIFY]`) → `FAILED` (`STAGING_OVERRIDE`).
   - `MISSING_MODHUB` — not installed locally, has `modhubModId` → enqueue for download.
   - `HASH_MISMATCH` — installed locally with different `contentHash` → check Mod Hub update or fail with mismatch.
4. `MODHUB_SUBSCRIBE` (if download queue is non-empty):
   - Check Mod Hub session (`api.modhub.getUserInfo(backendId) ~= nil` `[STAT]`; missing session → `FAILED` with `MODHUB_NOT_LOGGED_IN`). `[TO VERIFY]` Whether a saved session is strictly needed for public downloads.
   - Invoke `api.modhub.subscribeModAsync(backendId, SubscribeModRequest.new(modhubModId), cb)` `[STAT]` for missing mods.
   - Poll `api.modhub.getModSubscriptionState(backendId, modhubModId)` and `api.modhub.getModInstallState(backendId, modhubModId)` `[STAT]` (or `getModManagementState`), streaming progress via `MOD_SYNC_STATUS`.
   - **Constraint `[STAT]`:** Because `UserProfile::Step` (`0x140d2c710`) asserts that `ModManagementMode` is never `Full` while `isInGame` is true, Mod Hub downloads must run in the **Main Menu** prior to loading a world, from a privileged script or native orchestrator (§7.1).
5. `POST_INSTALL_VERIFY`:
   - Re-check `ModRep` visibility (calling `app.refreshMods()` `[STAT]` if needed) and recompute `contentHash`.
   - If the hash after downloading the latest version from `mod.io` still differs from the host's manifest → `FAILED` (`HOST_OUTDATED_MOD`).
   - If files exist on disk (`getModInstallInfo` / `state.json`), but `ModRep` does not register the mod → attempt `api.modhub.restartModBackendAsync(backendId, cb)` (if appropriate) or transition to `RESTART_REQUIRED` `[TO VERIFY]`.
6. `READY` — Emit `MOD_SYNC_STATUS(READY)` and await `START_SESSION`.
7. `ACTIVATE` — Invoke `app.loadGame(saveId, isMapEditor, saveDetails)` `[STAT]` using the host-specified `activeMods` load order and `modParams`.

---

## 6. Error Matrix and UI Messages

| Error Code | Cause | Action | UI Message Template |
| :--- | :--- | :--- | :--- |
| `HOST_UNSUPPORTED_LOCAL_MOD` | Host save includes a non-Mod Hub or `staging_area` mod | Block lobby creation on host | `The selected save uses unsupported v1 local mods: <modId list>. Disable them before starting a session.` |
| `MP_MOD_MISMATCH` | Client and host run different MP mod versions or hashes | Disconnect | `Incompatible multiplayer mod version (client: X, host: Y). Update to the matching version.` |
| `MISSING_DLC` | Client lacks a required DLC | Block start in lobby | `Missing required DLCs: <list>. Enable them or load a save without those DLCs.` |
| `MODHUB_NOT_LOGGED_IN` | Client is not authenticated with Mod Hub and lacks required mods | Pause sync | `Log in to Mod Hub (Main Menu -> Mods) to automatically download N missing mods.` |
| `MODHUB_UNAVAILABLE` | Mod removed from `mod.io` or Mod Hub network failure | Fail sync | `Unable to download <modId> (ID: <modhubModId>) from Mod Hub — the mod may have been removed or a network error occurred.` |
| `STAGING_OVERRIDE` | Local `staging_area` copy shadows the Mod Hub mod | Block start in lobby | `Mod <modId> exists in staging_area and overrides the Mod Hub version. Remove or move it temporarily.` |
| `HOST_OUTDATED_MOD` | Client fetched the latest `mod.io` release, but host hash still differs | Block start in lobby | `Version mismatch for <modId> (downloaded Mod Hub hash differs from host). The host must update the mod in Mod Hub.` |
| `RESTART_REQUIRED` | Engine did not refresh `ModRep` after installing new mods | Save `pending_join` state + prompt restart | `Downloaded N mods from Mod Hub. A one-time game restart is required — joining will resume automatically after restart.` |

---

## 7. Confirmed Facts vs Hypotheses (TF3 Build 40444 Audit)

### 7.1 API Signatures and Script Privilege Verification (`api/tealdef`, `base/tealdef`, `gui.zip`, `TransportFever3.exe`)

> Note: `base/tealdef` contains gameplay/UI types (`game_script`, `react`, `mission`), while `api.*` and `app.*` definitions live in `api/tealdef` (`api/modhub.d.tl`, `api/type/modhub.d.tl`, `api/type/mod.d.tl`, `api/type.d.tl`, `api/engine.d.tl`, `app.d.tl`). `[STAT]`

#### `api.modhub.*` (`C:\GOG Games\Transport Fever 3\api\tealdef\api\modhub.d.tl`)

All six functions cited by the external specification exist in `api/modhub.d.tl`, **but differ materially in parameter types and privilege gating** compared to the unverified draft:

| Function | Exact Teal Signature `[STAT]` | Source & Line | Critical Findings `[STAT]` |
| :--- | :--- | :--- | :--- |
| `getInstalledMods` | `function(Modhub.BackendId) : {Modhub.ModId}` | `api/modhub.d.tl:64` | Requires `BackendId` (`integer`); returns `{Modhub.ModId}`, not raw integers or `Mod.ModId`. Marked `privileged api, not available to mods` (`L63`). |
| `getModInstallInfo` | `function(Modhub.BackendId, Modhub.ModId) : Modhub.ModInstallInfo` | `api/modhub.d.tl:66` | Returns `ModInstallInfo { installPath : string, runtimeRevision : integer }` (`api/type/modhub.d.tl:125-128`). Privileged (`L65`). `ModioModHubBackend::GetModInstallInfo` (`0x1438ac0f0`) asserts `it != m_data->installations.end()`, so calling it for a non-installed mod must be guarded by `getModInstallState` `[STAT]`/`[TO VERIFY]`. |
| `subscribeModAsync` | `function(Modhub.BackendId, Modhub.SubscribeModRequest, function(Modhub.AsyncResult<Modhub.SubscriptionData>)) : Modhub.UniquePendingRequestId` | `api/modhub.d.tl:41` | Takes `Modhub.SubscribeModRequest.new(modhubModId)` (`api/type/modhub.d.tl:370-374`), where `modhubModId` is `Modhub.ModId { value : string }`, NOT raw integer. Privileged (`L35`). |
| `getModSubscriptionState` | `function(Modhub.BackendId, Modhub.ModId) : boolean` | `api/modhub.d.tl:60` | Requires `BackendId` + `Modhub.ModId`. Privileged (`L59`). |
| `getModInstallState` | `function(Modhub.BackendId, Modhub.ModId) : Modhub.InstallState` | `api/modhub.d.tl:62` | `InstallState` enum (`0..9`): `None`, `Downloading`, `UpdatePending`, `Installed`, `DownloadPending`, `InstallationPending`, `UninstallPending`, `Extracting`, `InsufficientSpace`, `MiscError` (`api/type/modhub.d.tl:112-123`). Privileged (`L61`). |
| `restartModBackendAsync` | `function(Modhub.BackendId, function(Modhub.AsyncResult<Modhub.RestartModBackendData>)) : Modhub.UniquePendingRequestId` | `api/modhub.d.tl:51` | Takes `BackendId` + callback. Used in game UI only on download retry (`gui.zip!gui/menu/mod_manager_react_util.tl:648`), not for normal refresh. Privileged (`L46`). |

Supporting `api.modhub` helpers verified `[STAT]`:
- `getBackendIDs : function() : {Modhub.BackendId}` (`api/modhub.d.tl:9`, privileged) and `getBackendIdForSource : function(string) : Modhub.BackendId` (`api/modhub.d.tl:11`, privileged) — obtain the backend ID for `"mod.io"` (`mod_selector_page.tl:165,462`).
- `getUserInfo : function(Modhub.BackendId) : Modhub.UserInfo` (`api/modhub.d.tl:14`, privileged) — `mod_selector_page.tl:166,463` checks `api.modhub.getUserInfo(backendId) ~= nil` to test whether the player is signed in.
- `getModManagementState : function(Modhub.BackendId) : Modhub.ModManagementState` (`api/modhub.d.tl:74`, privileged; `{ uploading, busy, totalPending, pending, finished, progress, currentModId }` in `api/type/modhub.d.tl:213-221`).
- `getModHubModIdForModId : function(Mod.ModId) : Modhub.ModId` (`api/modhub.d.tl:88`, NOT marked privileged in `api/modhub.d.tl`; converts `Mod.ModId` to `Modhub.ModId`).
- `setModManagementMode : function(Modhub.BackendId, Modhub.ModManagementMode)` (`api/modhub.d.tl:58`, privileged; enum `Disabled=0`, `Restricted=1`, `Full=2` in `api/type/modhub.d.tl:106-110`).

**Binary Privilege and In-Game Management Findings (`[STAT]` `TransportFever3.exe`):**
1. **Mods cannot call privileged `api.modhub.*` directly:** `FUN_1410d2850` registers `api.modhub.*` with a boolean `privileged` capture (`param_3`). All privileged wrappers (`FUN_1410c0df0`, `FUN_1410cab80`, `FUN_1410ce690`) check `*param_1 == '\0'` and abort with `"API can only be used by privileged (non-moddable) scripts"`.
   - `UI::CMenuUI::CMenuUI` (`FUN_140693420`) passes `privileged = 1` to `Lua_Menu_App`.
   - `UI::CGameUI` (`FUN_140659220 -> FUN_1406a5300`) hardcodes **`privileged = 0`** (`false`), meaning in-game scripts (`ModEntryPointExtension`, `D-64`) cannot call `api.modhub.*`.
   - `UI::react::ScriptComponentRoot::ReloadInterfaces` (`FUN_1427ec140 -> FUN_1406a5300`) passes `param_3` dynamically; whether a modded React replacement can reach `privileged = 1` or `--script` exposes privileged APIs is `[TO VERIFY]`.
   - Consequence: if mods lack privileged Lua access, mod downloads/subscriptions must be driven either from C++ (`game_bridge/`) or via a privileged main-menu mechanism, or by directly interacting with `mod.io` SDK/native APIs `[TO VERIFY]`.
2. **In-game `ModManagementMode::Full` crashes with an assertion:** `UserProfile::Step` (`FUN_140d2c710`, `UserProfile.cpp:0x2b1`) asserts `!isInGame || backend->GetModManagementMode() != modhub::ModManagementMode::Full`. Accordingly, `gui/menu/main_menu.tl:540-568` enables `Full` only outside an active game, and `gui/main/pause_menu.tl:288-317` switches backends to `Restricted` or `Disabled` while in-game.
   - `UnsubscribeModAsync` (`0x142f9e000`) asserts `modManagementMode != Disabled` and `(GetModInstallState != Installed || modManagementMode == Full)`.
   - `UploadModAsync` (`0x142fa0000`) asserts `modManagementMode != Disabled`.
   - `SubscribeModAsync` (`0x142f9dd20`) has no top-level mode assertion in the virtual wrapper itself, but whether background downloading executes in `Restricted` or `Disabled` mode (`UpdateActualModManagement` `0x142fa2900`) is `[TO VERIFY]`.

#### `app.getUserProfile():getModRep()` (`api/type.d.tl` & `app.d.tl`)

- `app.getUserProfile : function() : UserProfile` (`[STAT]` `app.d.tl:123`).
- `UserProfile.getModRep : function(UserProfile) : ModRep` (`[STAT]` `api/type.d.tl:3478`).
- `ModRep` methods (`[STAT]` `api/type.d.tl:3036-3046`):
  - `getInstalledMods(ModRep) : {Mod.ModId}` (`L3037`)
  - `exists(ModRep, Mod.ModId) : boolean` (`L3038`)
  - `getModDesc(ModRep, Mod.ModId) : Mod.ModDesc` (`L3039`)
  - `getModSize(ModRep, Mod.ModId) : Mod.ModSize` (`L3040`)
  - `getGameModDesc(ModRep, Mod.ModId) : Mod.GameModDesc` (`L3041`)
  - `getModSource(ModRep, Mod.ModId) : string` (`L3042`)
  - `wouldForceActivateAchievements(ModRep, {Mod.ModId}) : boolean` (`L3043`)
  - `couldAchievementsBeEarned(ModRep, {Mod.ModId}) : boolean` (`L3044`)
- **Missing Lua method `[STAT]`:** `ModRep` in Teal has **no** filesystem directory getter (both `ModRep` in `api/type.d.tl:3036-3046` and `Mod.ModDesc` in `api/type/mod.d.tl:70-96` omit path fields). In C++, `ModRep::GetModDir` (`0x142fdb960`, `ModRep.cpp:0x136`) exists and reads path from the cached `ModDesc` at offset `+0x1c8`.
- **Mod list refresh (`[STAT]`):** `app.refreshMods : function()` (`app.d.tl:176`) invokes `UserProfile::RefreshMods` (`0xd2a310`) and is used by `gui/menu/main_page.tl:304` and `gui/menu/mod_manager_react_util.tl:4026`.

#### `app.loadGame(...)`, Active Mod List, and `modParams` (`app.d.tl`, `api/type.d.tl`, `gui.zip`)

- Signature (`[STAT]` `app.d.tl:75`):
  ```teal
  loadGame : function(saveId : SaveGameId, isMapEditor : boolean, info? : SaveGameData.SaveGameDetails, isTutorialInit? : boolean)
  ```
- Active mod list and `modParams` structure (`[STAT]` `api/type.d.tl:196-205`):
  ```teal
  record SaveGameDetails
      new : function(SaveGameDetails) : SaveGameDetails
      metadata : GameMetadata
      mods : {Mod.ModId}
      configDict : {{string, string}}
      modParams : {string : {string : integer}}
      campaign : string
      mission : string
  end
  ```
- Usage in TF3 UI (`[STAT]` `gui.zip!gui/menu/savegame_react_util.tl:1646-1662`):
  The load screen fetches `savegameData` asynchronously via `app.getSavegameInfo(saveId)` (`app.d.tl:107`), clones `info = api.type.SaveGameDetails.new(savegameData.info)`, optionally mutates `info.mods` (`{Mod.ModId}` in load order) and `info.modParams`, and calls `app.loadGame(saveId, false, info)`. Note: `info.modParams` also carries base game settings under key `""`, which must be preserved (`settings.lua` and `.sav` inspection `[STAT]`).
- For a new game, `app.startGame2` (`app.d.tl:60`) accepts `mods : {Mod.ModId}`, `configDict`, and `modParams : {string : {string : integer}}`.
- Inside an active simulation, mods can read active `modParams` via `api.engine.config.getModParams : function() : { string : table }` (`[STAT]` `api/engine.d.tl:1807`, `mod 6422905/content/capacity/config.lua:17`).

---

### 7.2 Filesystem Locations & Save Format Verification (`build 40444`)

#### Mod Storage Locations `[STAT]`

| Source | Path on Windows (GOG build `40444`) | `modSource` string | Observations `[STAT]` |
| :--- | :--- | :--- | :--- |
| **Built-in mods** | `C:\GOG Games\Transport Fever 3\mods\release\<folder>\` | `"BuiltInMods"` | 13 folders (only active when enabled in save / `activeModsState`, not auto-activated). |
| **DLCs** | `C:\GOG Games\Transport Fever 3\dlcs\<folder>\` | `"DLC"` | 2 folders (`urbangames_deluxe_upgrade_pack`, `urbangames_preorder_pack`); both have `"autoActivate": true`, `"cosmetic": true`, `"severityRemove": "Warning"`. |
| **User local mods** | `%APPDATA%\Transport Fever 3\mods\<folder>\` | `"UserMods"` | Contains user mods (must have `mod.json`) plus non-mod directory `texture_cache\`. |
| **Staging area** | `%APPDATA%\Transport Fever 3\staging_area\` | `"StagingArea"` | Directory exists on disk (currently empty). `gui/menu/mod_manager_react_util.tl:5004` recognizes `"StagingArea"`; `LocalModHubBackend::GetStagingModForRemoteMod` (`0x1438a5178`) binds staging to `modSource == "mod.io"`. |
| **Mod Hub (`mod.io`)** | `C:\Users\Public\mod.io\10640\mods\<modhubModId>\` | `"mod.io"` | 68 installed mod folders verified locally alongside `C:\Users\Public\mod.io\10640\metadata\state.json` (contains `Mods[]` with keys `ID`, `PathOnDisk`, `SizeOnDisk`, `State`, `SubscriptionCount`, `Profile`, etc.). Every folder has `mod.json` + `content/`; 40/68 have `texture_metadata_cache.lua`; 15/68 have `_content.json`; 0 contain `.dll`/`.exe`/`.bat`/`.ps1`/`.cmd`/`.so`/`.log`/`.git`/`.DS_Store`/`Thumbs.db`/`desktop.ini`. |

#### Save File (`.sav`) Mod List and `modParams` Format `[STAT]`

Decompression of local build `40444` saves (`MF3_PREP.sav`, `MF3_TEST_A1.sav`, `autosave_Sonda_sync_stage_a_1900-02-17.sav`) confirms:
- **Container:** zstd-compressed stream; decompressed header begins with magic `tf**` (`74 66 2a 2a`) and `uint32` save version `605` (prior scenario `tutorial_temperate_1.sav` uses `599`).
- **Variable header before `mod_count`:** Preceding `GameModDesc[]`, the header contains `scriptMetadata` key–value entries (for instance `"company"` bool `true`, `"level"` `tag=2` double `1.0`). Consequently, `mod_count` is **not** at a fixed constant offset (`0x59` in `MF3_PREP.sav` and `Sonda`, compared to `0x5d` noted in earlier `modset_40444_static.md`/`docs/MOD_SET.md:71`).
- **`GameModDesc` vector (`uint32 mod_count`):** Ordered entries containing `uint32` length-prefixed UTF-8 strings `(modId, modSource, modhubModId, name)` followed by two `uint32` integers (`unk=0`, `severityRemove` `0|1|2`). Notably, active DLCs (`"DLC"`) appear at the head of this ordered vector inside `.sav` (resolving open item `N3` in `docs/MOD_SET.md`).
- **Details block & `modParams`:** Following the achievement flag (`uint8`) and RGB24 thumbnail (`640x360`, 691,200 bytes) + scenario/metadata fields (`~0xa8e00`), the stream stores `SaveGameDetails.mods` (`uint32 count` + `modId` strings), `configDict` (`uint32 count` + key/value strings such as `climate`, `economy`, `nameList`), and **`modParams`** (`uint32 mod_count`, per entry: `modId` string, `uint32 param_count`, key string + Lua value where numeric values are encoded as `uint8/uint32 tag=2` + IEEE-754 `f64` double). Both empty-table mods (`count = 0`) and base game settings under `""` (`count = 32` in `MF3_PREP.sav`) are present.

#### `modParams` Indexing: `0-based` vs `1-based` `[STAT]`

- In `mod.json`, `"defaultIndex"` is **`0-based`** (e.g. `C:\Users\Public\mod.io\10640\mods\6422905\mod.json`: `"monorailCapacity"` defines `"values": ["50", ..., "500"]` with `"defaultIndex": 15` selecting `"200"`).
- In the TF3 Mod Manager UI (`gui.zip!gui/menu/mod_manager_react_util.tl:5943-5962`), `paramForUI` **intentionally omits `numbers`** (`scriptParam.numbers` is dropped), and `script_param_util.tl:75-85` falls back to **`1-based`** indices (`value >= 1 and value as integer or 1`). Live mod `6422905/content/capacity/config.lua:10-12,35` explicitly notes this (`-- TF3's mod manager stores the 1-based selected index; it ignores numbers`) and defaults `monorailCapacity` to `16`.
- In `settings.lua` (`mainMenuState.activeModsParamsState`) and `.sav` (`modParams` `f64` values), mod options are stored **`1-based`** (while base-game parameters under `""` that pass through `new_game_or_map_settings_page.tl` with `.numbers`—such as `advancedOptions.*` or `map.size`—store numeric values from `.numbers` rather than plain indices; e.g., `MF3_PREP.sav` stores `advancedOptions.cargoIncome = 3.0`, `reforestation = 2.0`, `settings.lua` stores `["map.size"] = 2`).
- Therefore, passing `SaveGameDetails.modParams` unchanged from host `.sav` into `app.loadGame` preserves exact indices/values without `0-based` vs `1-based` drift, whereas translating raw `mod.json` `defaultIndex` values into `modParams` requires adding `+1` (or selecting `numbers[defaultIndex + 1]` if a base setting uses `numbers`).

---

### 7.3 Claim-by-Claim Classification (External Section 7)

#### Confirmed `[STAT]`

1. **Mod Hub repository and absence of Steam Workshop `[STAT]`:** There are no Steam Workshop APIs in `api/tealdef` or `base/tealdef`. `mod.io` game ID `10640` exists locally at `C:\Users\Public\mod.io\10640\mods\<modhubModId>\` with `C:\Users\Public\mod.io\10640\metadata\state.json`, and `ModioModHubBackend` (`TransportFever3.exe` `0x1438ac058`) integrates `https://mod.io/` directly. Cross-store behavior on Steam/Epic builds remains `[TO VERIFY]` on non-GOG installs.
2. **Mod identifier is `modId` inside `mod.json`, not folder name `[STAT]`:** `api/type/mod.d.tl:11-17` (`Mod.ModId.name`), `docs/MOD_SET.md:64`, and all 68 installed `mod.io` numeric directories (`<id>\mod.json` declaring string `"modId"`, e.g. `6422905\mod.json` -> `"budok_stop_capacity_tf3_1"`).
3. **API existence with signature corrections `[STAT]`:**
   - `app.getUserProfile():getModRep()` (`app.d.tl:123`, `api/type.d.tl:3478,3036-3046`) exposes `getInstalledMods` and `getModDesc` (plus `exists`, `getModSize`, `getGameModDesc`, `getModSource`), though **not** directory paths (`ModRep::GetModDir` `0x142fdb960` is C++-only).
   - `api.modhub.{getInstalledMods, getModInstallInfo, subscribeModAsync, getModSubscriptionState, getModInstallState, restartModBackendAsync}` exist (`api/modhub.d.tl:41,51,60,62,64,66`), **but** all six require `Modhub.BackendId` (`integer`) and `Modhub.ModId` (`{ value : string }`), and are marked **`privileged api, not available to mods`** (enforced in C++ `FUN_1410d2850` / `FUN_1410c0df0` / `FUN_1410cab80`).
4. **Saves store ordered active mods and `modParams`, and `app.loadGame` accepts them `[STAT]`:** Confirmed by `.sav` header inspection (`tf**` v605 `GameModDesc[]` + `SaveGameDetails` + `modParams`), `api/type.d.tl:196-205`, `app.d.tl:75`, and `gui.zip!gui/menu/savegame_react_util.tl:1646-1662`.

#### Moved to `[TO VERIFY]` / `[HYPOTHESIS]` (Not Confirmed by Static Docs Alone)

1. **`staging_area` overriding published mods (`[TO VERIFY]`, partially `[STAT]`):** Earlier external notes marked `<Userdata>\staging_area\` overriding `mod.io`/`UserMods` as confirmed. Neither `api/tealdef`, `base/tealdef`, nor `gui.zip` documents this priority rule. Static analysis (`UserProfile::RefreshMods` `0x140d2a310` in `ghidra_modset.c`) shows that the engine iterates backends in `GetBackendIDs()` order and keeps the *first* encountered `modId` while skipping duplicates; however, dynamic backend registration order (`StagingArea` vs `UserMods` vs `mod.io`) and runtime shadowing need an in-game check (`docs/testing/mod_sync_probe.md`).
2. **`ModRep` refresh without process restart `[TO VERIFY]`:** Whether a newly subscribed/extracted `mod.io` mod appears in `ModRep:getInstalledMods()` and becomes passable to `app.loadGame` immediately, or requires `app.refreshMods()`, `api.modhub.restartModBackendAsync()`, or a full process restart.
3. **Privileged API access & `ModManagementMode` in-game `[TO VERIFY]`:** `[STAT]` proves `CGameUI` (`ModEntryPointExtension`) runs unprivileged (`privileged = 0`) and `UserProfile::Step` asserts against `ModManagementMode::Full` while `isInGame`. How `--script` behaves with `api.modhub.*` and whether `subscribeModAsync` / downloads can operate under `ModManagementMode::Restricted` or must exclusively run in Main Menu / native C++ requires probing.
4. **CPU/UI query cost for missing mods `[TO VERIFY]`:** `MPFever` Issue #92 stalled UI when polling missing mods. Timing of `ModRep:exists` / `getModDesc` vs `api.modhub.getModInstallState` / `getModInstallInfo` (notably `ModioModHubBackend::GetModInstallInfo` asserts if missing!) when queried for unknown/missing mods must be measured in-game.
5. **Non-logged-in / offline `mod.io` errors `[TO VERIFY]`:** Exact `ModHubErrorCode` and `InstallState` returned when `subscribeModAsync` is invoked without a logged-in `mod.io` user (`api.modhub.getUserInfo(backendId) == nil`) or offline on GOG.
6. **`_content.json` / `texture_metadata_cache.lua` volatility `[TO VERIFY]`:** Whether `mod.io` downloads trigger engine updates to `texture_metadata_cache.lua` or `_content.json` after install (impacting the §3 `contentHash` scope decision).

---

## 8. Comparison With Current `MultiFever3` Handshake (`D-83`, `N1`) and `net/` Impact

### Current MF3 Implementation (`main` + `PR 37` branch `D-83`)

- **Digest format (`docs/MOD_SET.md`, `core/include/mf3/core/modset/mod_manifest.hpp`):** `mod_set_sha256` (`kModSetFormat = 2`, `"MF3MSET\0"`) hashes ordered `mods` (`modId`, `revision`, `params_sha256`, sorted files `{path, size, sha256}`) + sorted `dlcs`.
- **Disk collection (`game_bridge/src/mod_collect.cpp`):**
  - Scans only `<game>/mods/release/*`, `<game>/dlcs/*`, and `<user>/mods/*`. **Missing:** `C:\Users\Public\mod.io\10640\mods\*` (`mod.io`) and `<user>/staging_area/*` (`StagingArea`).
  - Returns `Errc::Ambiguous` on any duplicate `modId` (`mod_collect.cpp:191-194`), rather than modeling engine shadowing.
  - Hashes only `mod.json` and `content/**` (excluding `_content.json` and `texture_metadata_cache.lua`), ignoring root files (`strings.json`, `readme.md`).
- **Active list (`N1` open, `D-83` workaround in `handshake_hashes.hpp`):** Because reading active mods from a running save is still open (`N1`), `ModSelection` on PR 37 defaults to hashing **all** installed mods sorted by ID (or an explicit `sync_mods=` list from `config.txt`), plus auto-activate DLCs. `save_sha256` relies on manual `sync_save=<path>`.
- **Network handshake (`docs/PROTOCOL.md`, `core/include/mf3/core/net/protocol.hpp`, `handshake.hpp`):**
  - Join sends a single `HELLO_REQ` (`0x0001`, 32-byte `mod_set_sha256`, 32-byte `save_sha256`) inside the **4 KiB pre-handshake payload limit** (`FrameLimits::pre_handshake_max_payload = 4096`).
  - Mismatch closes TCP immediately with `HELLO_REJECT(ModMismatch = 4)` + a `<= 512` B string; clients receive neither which mods are missing nor `modhubModId` values to fetch them.
  - Session lifecycle (`D-85` `WorldStartGate`) only activates lockstep *after* both peers already loaded into the save in-game.

### Required Changes and Layer Ownership

| Area | Required Change vs Current MF3 | Layer | Touches `net/`? |
| :--- | :--- | :--- | :--- |
| **1. Manifest & hash scope reconciliation** | Add `C:\Users\Public\mod.io\10640\mods\*` and `<user>/staging_area/*` discovery (plus `modSource`/`modhubModId` extraction); reconcile whether root files (`strings.json`, `readme.md`) and path lowercasing enter the digest (`kModSetFormat` bump if canonical bytes change); resolve duplicate-ID shadowing vs `Ambiguous`. | `core/modset/` + `game_bridge/` (`mod_collect.*`) | **No** (assuming `mod_set_sha256` stays 32 B for fast parity check) |
| **2. Reading host save active list & `modParams` (`N1`)** | Parse host save header (`GameModDesc[]`, `SaveGameDetails.mods`, `modParams` including `""`) directly from `.sav` prior to launch (or read via `SaveGameDetails` / `App` menu hook) instead of `sync_mods=installed`. Reject `UserMods`/`StagingArea` host mods in v1. | `game_bridge/` + `mod/` | **No** |
| **3. Pre-load lobby & handshake extension** | Current `HELLO_REQ` cannot fit `ModSyncManifest` under 4 KiB (`FrameLimits::pre_handshake_max_payload`) and closes TCP on `ModMismatch`. Two-stage flow needed: either extend `HELLO_REQ`/`HELLO_ACCEPT` capability negotiation so mismatch or lobby enters a **1 MiB post-`HELLO_ACCEPT` mod-sync state** (sending `MOD_MANIFEST`, `MOD_SYNC_STATUS`, and gating `JOIN_READY` / `SESSION_START` until all peers are `READY`), keeping `HEARTBEAT_PING`/`PONG` alive during multi-minute downloads. Fixed-width binary codecs (no floats; `modParams` integer indices). | `core/net/` (`protocol.*`, `handshake.*`) + **`net/`** (session host/client state machine, timeout budget) | **YES (`net/` agent prompt required)** |
| **4. Mod Hub download & `app.loadGame` orchestration** | Cannot live inside `ModEntryPointExtension` alone (`D-64` is in-game only, `UserProfile::Step` forbids `Full` mod management in-game, and `api.modhub.*` is privileged). Needs Main Menu pre-load orchestration (via privileged menu hook, C++ `mod.io` integration, or native resolver into `UserProfile` / `CMenuUI`) + restart-resume persistence (`pending_join` if `ModRep` requires restart). | `game_bridge/` + `mod/` (+ `UI`) | **No** (triggers join state transitions via existing UI/net bridge APIs) |
| **5. Resync (`RESYNC_*`) compatibility** | Keep `mod_set_sha256` parity active before accepting `RESYNC_START` or reloading saves so mid-session resyncs cannot introduce unsynced local changes. | `net/` + `sync/` | **Minimal / verify in `net/` prompt** |

> **Summary of `net/` agent scope:** When moving from research to implementation, prepare a focused prompt (following `AGENTS.md` §5 item 10 and `docs/reviews/pr16_fix_prompt.md`) covering ONLY item #3 (new binary `MsgType` entries for `MOD_MANIFEST` and `MOD_SYNC_STATUS`, lobby state before `SESSION_START`, frame-limit routing post-`HELLO_ACCEPT`, and heartbeat/idle-timeout tolerance during Mod Hub downloads).

---

## 9. v2+ Extension Plan (Preserving v1 Foundation)

1. **P2P transfer of local mods (`local_p2p`):**
   - Add `"local_p2p"` to `capabilities` and allow `source: "local"` in `activeMods`.
   - Mutual opt-in consent: host enables sharing; join explicitly accepts total transfer size and arbitrary Lua code warning.
   - Streamed chunk transfer (256 KiB–1 MiB chunks; compatible with MF3's existing `ZstdStreamDecompressor` / chunked `RESYNC_*` pattern) with resume, per-chunk `SHA-256`, and final unpacked `contentHash` verification.
   - Strict archive path and content sanitization: reject `..`, absolute paths, symlinks, NTFS ADS streams, enforce streaming decompressed byte caps (Zip-bomb guard, cf. `core/sync/resync_codec.hpp`), and hard-block executables/scripts (`.dll`, `.exe`, `.bat`, `.ps1`, `.cmd`, `.so`).
   - Isolated cache/backup directory for conflicting versions so a player's singleplayer mod folders are never overwritten.
2. **File-level delta sync:** When a local mod has a differing `contentHash`, transfer only files whose `SHA-256` differs.
3. **Personal mods (`personal_ui`):** Add `"personal_ui"` to `capabilities` and append allowlisted UI-only mods at the tail of the join client's local activation list.
