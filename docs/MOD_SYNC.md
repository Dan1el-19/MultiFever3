# Mod synchronization: manifest, diff and wire format (core)

Status: implemented in `core/`, in `net/` (§9: messages and the lobby phase) and, for the bridge side, in `game_bridge/` (§8), tested with mocks, temporary directories and the in-memory transport only. Nothing here has run in the game, and nothing is wired to the IPC channel or the game yet. Decisions: `D-107`, `D-111`, `D-114`, `D-115`, `D-124` and `D-128` (`docs/DECISIONS.md`). Task: `PROGRESS.md` §4, task 9. Specification and build 40444 verification: `docs/research/mod_sync.md`. Menu side (Lua): `docs/research/menu_lobby_lua.md`.

Tags as elsewhere: **[STAT]** read in files or code, **[HYPOTHESIS]** inference, **[TO VERIFY]** needs the game.

## 1. What exists

| Piece | File | Role |
| :--- | :--- | :--- |
| Model, host build, join diff, status mapping | `core/include/mf3/core/modset/mod_sync.hpp`, `core/src/mod_sync.cpp` | pure logic; the disk and the game are reached through `IPackageIndex` (host) and `LocalInventory` (join) |
| Byte format of the two messages | `core/include/mf3/core/modset/mod_sync_codec.hpp`, `core/src/mod_sync_codec.cpp` | `encode_manifest`/`decode_manifest`, `encode_status`/`decode_status` |
| Tests | `tests/modset/test_mod_sync_build.cpp`, `test_mod_sync_diff.cpp`, `test_mod_sync_codec.cpp`, fixtures in `mod_sync_fixture.hpp` | target `mf3_modset_tests`; fake SHA-256 and a map-backed `IPackageIndex` |
| Messages and lobby phase | `core/include/mf3/core/net/protocol.hpp`, `net/include/mf3/net/session.hpp`, `net/src/session.cpp` | `MOD_MANIFEST`, `MOD_SYNC_STATUS`, `LOBBY_START`, the lobby phase of `LockstepHost`/`LockstepClient` (§9) |
| Save transfer in the lobby | `core/include/mf3/core/sync/lobby_save.hpp`, `net/src/lobby_save_transfer.*`, `net/src/session.cpp` | `LOBBY_SAVE_*`, `ILobbySaveSource` / `ILobbySaveSink`, sender and receiver of the stream (§9, D-128) |
| Lobby tests | `tests/net/test_mod_sync_lobby.cpp`, `tests/core/test_mod_sync_messages.cpp` | in-memory transport, no game |
| Prompt for the `net/` agent | `docs/testing/prompts/mod_sync_net.md` | the original specification of §9 (the cloud implementation followed it) |

`mod_set_sha256` of the handshake (`docs/MOD_SET.md`) is unchanged. It stays the cheap equality check; this module answers the question it cannot answer, which is what differs and what can be fetched.

## 2. Manifest

`ModSyncManifest` follows `mod_sync.md` §2 with these deliberate differences:

| Spec | Here | Why |
| :--- | :--- | :--- |
| one `mpMod` object | `mp_version` + `mp_digest`, and the MF3 mods are entries of kind `MpSelf` inside `mods` | the MF3 install is several mods (`mf3_bridge_1`, `mf3_ui_1`, `mf3_menu_1`, ...), and their load-order position must survive; this is also the shape of the Lua side (`mp_self` kind plus an aggregate) |
| `requiredDlcs` with `revision` | `dlcs` `{id, revision}`, sorted by id | same; a DLC is never hashed or transferred (`mod_sync.md` §1) |
| `source` string | `ModKind`: `MpSelf`, `BuiltIn`, `ModHub`, `Local`, (`Dlc` only in the diff) | `Local` exists so that a join can name a local mod instead of failing to decode; a correct host never sends it |
| `modhubModId` integer or null | `u64`, `0` = none, non-zero exactly for `ModHub` | `Modhub.ModId.value` is a decimal string, `parse_modhub_id` accepts only canonical digits |
| `cosmetic` | not carried | v1 requires an identical mod list; the cosmetic allowlist is v2 |
| `modParams` | `{mod_id, {key, i64}}`, sorted | passed through from the save unchanged (1-based indices, base game settings under the key `""`, `mod_sync.md` §7.2) |

`mods` keeps the load order of the host's save; position is the order. Everything else is sorted (`canonicalize`), so equal manifests give equal bytes. `validate_manifest` is the single set of structural rules, used by the host build, the encoder and the decoder: unique non-empty ids (at most 255 bytes), kind and Mod Hub id consistent, no `Dlc` in `mods`, a non-zero content hash for everything except `Local`, strictly ascending DLC and `modParams`.

`mp_digest` is `mp_self_digest`: SHA-256 over the `MpSelf` entries sorted by id (`id`, `revision`, `content_hash`). The join computes the same over its own MF3 mods and passes it in `LocalInventory::mp_digest`.

### 2.1. Content hash

`summarize_package` hashes `"MF3PKGH\0"`, format `1`, the file count and the files sorted bytewise by path (`path`, `size`, `sha256`). It does not include the mod id or the revision (the revision travels in its own field). The **file set is the one of `game_bridge/mod_collect`** (`is_hashed_package_file`): `mod.json` and `content/**` without `_content.json` and `texture_metadata_cache.lua`. That resolves divergences 1 and 4 of `mod_sync.md` §3 by reuse and not by a second rule: one definition of "what counts" for `mod_set_sha256` and for this hash. Open and unchanged from the research: whether Mod Hub installs ever regenerate the two excluded caches (**[TO VERIFY]**, `docs/testing/mod_sync_probe.md`), and the NTFS cache invalidation (divergence 3), which is a property of the bridge's hashing worker, not of this module. Path lower-casing (divergence 2) is **not** applied: paths are compared as they are on disk, and the same bytes on both machines are required.

## 3. Host side

`build_host_manifest(sha, index, request)`:

- Input: the menu's classification of the save (`HostManifestRequest`: mods in load order with their kind and the game's `modhubModId` string, DLC ids, `modParams`, MF3 version). The Lua `manifest.build` produces exactly that without hashes ("the bridge adds content hashes").
- Output: `BuildOutcome` with the manifest, the list of blockers and a `pending` flag.
- Blockers (all collected, not first-fail): `HostUnsupportedLocalMod` (kind `Local`), `HostModMissing` (not installed here), `ManifestInvalid` (empty or duplicate id, `Dlc` among the mods, a Mod Hub mod whose id does not parse, a hash that came back all zero).
- `pending` means a hash is still being computed on the worker thread; call again.
- Hashes come from `IPackageIndex::lookup`. Production implementation (bridge work): `discover_installed` + `hash_package_files` + `summarize_package` on a worker thread, plus the Mod Hub directory `C:\Users\Public\mod.io\10640\mods\*`, which `mod_collect` does not scan yet (`mod_sync.md` §8, row 1).

## 4. Join side

`diff_manifest(manifest, local, options)` returns one entry per MF3 aggregate, DLC and mod, the issues that block the start, and the downloads that would fix the missing mods.

| Manifest entry | Local state | Entry state | Issue (blocks the start) |
| :--- | :--- | :--- | :--- |
| any, `protocol_version` differs | n/a | none, diff stops | `ProtocolMismatch` |
| MF3 aggregate | digest or version differs | `MpModMismatch` | `MpModMismatch` |
| MF3 aggregate | digest not computed yet | `Pending` | none, repeat the diff |
| `MpSelf` entry | not installed | `MpModMismatch` | `MpModMismatch` (with the id) |
| DLC | not installed | `MissingDlc` | `MissingDlc` |
| `BuiltIn` | not installed | `MissingBuiltIn` | `MissingBuiltIn` |
| `ModHub` | not installed | `MissingModHub` | none; a `DownloadRequest` (Mod Hub id, size) in load order |
| `ModHub`, downloads exist, not logged in | n/a | n/a | `ModhubNotLoggedIn` with the number of mods |
| `ModHub` | installed, source is not `mod.io` | `StagingOverride` | `StagingOverride` |
| `BuiltIn`, `ModHub` | installed, hash not computed | `Pending` | none, repeat the diff |
| `BuiltIn`, `ModHub` | hash equal | `Match` | none |
| `BuiltIn`, `ModHub` | hash differs | `HashMismatch` | `HashMismatch` |
| same, id in `options.downloaded` | hash differs | `HostOutdatedMod` | `HostOutdatedMod` |
| `Local` | any | `LocalUnsupported` | `LocalUnsupported` |

`ready` is true when nothing is pending, there is no issue and nothing is left to download. Mods that are installed on the join but absent from the manifest are ignored: `app.loadGame` gets the host's explicit mod list, so they stay inactive in the session (local-only mods block a host, never a join). A mod with a different hash is a block in v1 (no automatic update); the player updates it in Mod Hub and the diff is repeated. After a download the caller repeats the diff with the downloaded ids, which turns a remaining difference into `HostOutdatedMod` (the host's copy is older than Mod Hub's).

`status_for(diff, progress)` maps the diff and the downloader's progress to the `MOD_SYNC_STATUS` payload: `Failed` with any issue or downloader failure (`ModhubUnavailable`, `InsufficientSpace`, `RestartRequired`), else `Downloading`, `Verifying`, `Ready`, or `Checking`.

### 4.1. Parity with the Lua diff (`mod/mf3_menu/content/mf3_menu_modcheck.lua`)

The state and issue names are the same strings (`to_string`). Known differences to close when the Lua side is wired to the bridge:

1. Built-in mods: closed (D-111). The Lua diff now compares the content hash of a built-in mod when the host sent one (`compare_hash`: `PENDING` while the bridge has not hashed it, `HASH_MISMATCH` on a difference, `MATCH` with detail `unverified` when the host sent none). A built-in mismatch is not downloadable; the message says to update the game.
2. DLC: the Lua manifest lists names; the manifest here also carries the revision (informational, not compared).
3. Hashes are 32 bytes here and lower-case hex strings in Lua (`lobby.hashes`); `to_hex`/`from_hex` and `to_menu_manifest` (§8) convert. `mp_self.content_hash` is `mp_digest`, `mp_self.version` is `mp_version`.
3a. The MF3 digest covers the host's `MpSelf` entries. The Lua diff therefore asks the bridge for the digest of exactly the ids of the manifest's `mp_self` entries (`lp.mp_hash(ids)`, request field `mp_mods`), not of every MF3 mod installed locally; a join with one MF3 mod more than the host's save lists would otherwise never match. A manifest that carries a digest but no `mp_self` entry is blocked (`MP_MOD_MISMATCH`, detail `no_mp_mods`), never left pending.
3b. `mp_version` is compared by this diff and not yet by the Lua diff (the revision of every MF3 package is inside the digest, so a different build still mismatches). Open.
4. Lua `order` is the position in `mods`; Lua `modhub_mod_id` is the decimal string of the `u64`.
5. The Lua downloader (`Downloader`) is the only download logic: `api.modhub` is privileged and reachable only from the menu state (`mod_sync.md` §7.1). This module has no downloader; its `DownloadRequest` list and `status_for` are the contract with it.

## 5. Wire format

Little-endian, fixed width, no floats; strings are `u16` length plus UTF-8. Layouts are in `mod_sync_codec.hpp` and frozen by a byte-exact test.

- **MOD_MANIFEST** (host to join): protocol, capabilities, MF3 version, `mp_digest`, DLCs, mods in load order (`id`, kind, Mod Hub id, revision, total size, file count, content hash), `modParams`. About 15 KB for 70 mods; it does not fit the 4 KiB pre-handshake frame limit, so it is sent after `HELLO_ACCEPT` (1 MiB limit), `kMaxManifestBytes` is 1 MiB.
- **MOD_SYNC_STATUS** (join to host): state (`Checking`, `Downloading`, `Verifying`, `Ready`, `Failed`), completed/total, active mod id, issues `{code, mod_id, count}`.

Decoders bound every count by the remaining bytes before allocating, reject trailing bytes, reject non-canonical order and apply `validate_manifest`; a test truncates at every length and flips bytes. Message type numbers, framing and the lobby state machine are in §9; `0x03xx` stays reserved for v2.

## 6. Not done

- `net/`, done in §9 and unit-tested on the in-memory transport: the message types, the lobby phase, heartbeat tolerance during downloads and gating the start on every client's `Ready`. Open: driving the host and the client without a running world (R4 of `menu_tile.md` §5: the bridge must call `poll()` from the menu), save selection (R3), the bridge side of the save transfer in the lobby (R6; the `net/` side is D-128, §9), real TCP runs.
- Bridge, done in §8: the `IPackageIndex` implementation (hashing worker, Mod Hub directory scan), the `lobby.hashes` handler and the conversions between this model and the menu's tables.
- Bridge, still open: wiring the router to the IPC channel (`lua_ipc` is on the PR 37 branch, not on `main`), the Windows glue (`BcryptSha256` as the `IFileHasher`, the public folder from the system, `IndexWorker` started with the bridge and stopped on unload, `refresh()` after a download), reading the active list and `modParams` of the host's save inside the running game (N1 of `docs/MOD_SET.md`; the menu's own read of `app.getSavegameInfo` is probe M7, and the router needs nothing else), an implementation of `IMenuLobbyNet` on top of `net/` and its events. Prompt: `docs/testing/prompts/mod_sync_bridge.md`.
- Lua: the MF3 version string is compared (D-115); the rest is closed except 3b above.
- Game: every `[TO VERIFY]` item of `mod_sync.md` §7.3 (probe plan `docs/testing/mod_sync_probe.md`), in particular whether a downloaded mod appears in `ModRep` without a restart, and the volatility of the two excluded cache files.

## 7. Tests

`mf3_modset_tests` (`build/tests/mf3_modset_tests "[modsync]"`, also part of `ctest`): content hash invariants (file order, content, size, rename, id and revision excluded, invalid and duplicate paths), Mod Hub id parsing, host build (load order, canonical order, local mod blocks, all blockers reported, invalid input, pending, zero hash, `validate_manifest` rules), MF3 digest, the diff table row by row, the status mapping, a host to bytes to join path, codec round trip, frozen layout, truncation at every length, byte mutation, hostile counts, structural rules enforced by the decoder, size of a 70-mod manifest.

## 8. Bridge side (`game_bridge/`, portable, D-111, D-115 and D-124)

| Piece | File | Role |
| :--- | :--- | :--- |
| `HashingPackageIndex` | `game_bridge/{include/mf3/bridge,src}/package_index.*` | the production `IPackageIndex`: scans `<game>/mods/release`, `<game>/dlcs`, `<user>/mods` and the Mod Hub directory (`discover_installed(roots, modhub_dir)`, source `ModHub`), then hashes one package per `pump()` with `hash_package_files` and `summarize_package`. `lookup(id, kind)` selects the root by kind (MpSelf and Local: user mods; BuiltIn; ModHub; Dlc) and never blocks: `Pending` until the scan and the hash are done, `Missing` when the id is absent, installed twice in that root or unreadable (reported in `problems()`). `lookup_any(id)` serves the route that has no kind and flags an id installed in several roots as `ambiguous` instead of guessing the game's precedence. `refresh()` drops the scan and every hash (call it after a download or `app.refreshMods`); a result computed before a refresh is discarded. `IndexWorker` runs `pump()` on a thread |
| `handle_lobby_hashes` | `menu_mod_sync.*` | answers the typed request `{mods, mp_mods}` with `{pending, hashes, mp_self, unavailable}`: ready hashes are returned even while others are pending; `mp_self` is the `mp_self_digest` of the `mp_mods` ids and stays empty until all are ready or when one is unavailable |
| `to_host_request`, `to_menu_manifest` | same | the menu's manifest table (`mf3_menu_manifest.lua`) to `HostManifestRequest` (unknown kind, empty id, `dlc` kind or a repeated parameter key is `BadValue`), and the built `ModSyncManifest` back to the table with hex hashes, decimal Mod Hub ids, `revision`, `size` and `file_count` |
| `to_sync_status` | same | the menu's `lobby.mod_status` payload to `ModSyncStatus`; error names map through `to_string(SyncError)`; menu-only codes such as `LOAD_FAILED` are returned in `unmapped` (state `FAILED` carries no issue then) |
| `ipc::Value`, `decode_request`, `encode_reply`, ... | `menu_ipc.*` | the text codec of `docs/research/menu_lobby_lua.md` §4, a mirror of `mf3_menu_ipc.lua`: the same limits (65536 bytes, 4096 lines, depth 8, integers within 2^53) and error codes, output byte-identical to the Lua encoder. A table is a `Value` whose entries are ordered like the wire form and shared between copies until one changes. Stricter than Lua on three inputs the Lua encoder never writes (empty path component, integer outside 2^53, more than eight components) |
| `MenuRoutes` | `menu_routes.*` | `handle(body) -> body`, thread safe, never blocking, never throwing. `lobby.hashes`; `lobby.host`: field validation, `to_host_request`, then `build_host_manifest` on every call until it is no longer pending (`snapshot.manifest_pending`), blockers answered as `err:<first code>` with `blockers` and `detail` (or `snapshot.error` when they appear on a later call), then `IMenuLobbyNet::host` once with the complete manifest; `lobby.mod_status`: `to_sync_status`, kept for the local player (echoed in `players[].mod_status`) and forwarded to the net layer; `lobby.snapshot`: the net state plus the manifest (the host's own, or the one a join received with the net layer's `manifest_rev`). `lobby.join`, `ready`, `start`, `loaded` and `leave` go to `IMenuLobbyNet`; without one the first four answer `err:NET_UNAVAILABLE`. `to_value` and `manifest_from_value` convert `MenuManifest` and the channel tables (`mp_self.{version, content_hash}`, `mods[i].*`, `dlcs`, `mod_params[id][key]`); a bad field is reported by its path |
| `IMenuLobbyNet` | `menu_routes.hpp` | the seam for `net/`: `host(params, manifest)`, `join`, `leave`, `set_ready`, `start`, `loaded`, `report_mod_status(ModSyncStatus)` (join to host), `state()` (phase, role, error, players with their last `ModSyncStatus`, save, the received manifest and its revision, `start_requested`, `session_start`). Calls return at once. Mapping onto the lobby API of the `net/` PR 85 (host: `set_mod_manifest`, `lobby_status`, `lobby_ready`, `lobby_start`, `HostClientSyncStatus`; client: `ClientModManifest`, `send_mod_status`, `ClientLobbyStarted`): `host` sets the manifest, `report_mod_status` is `send_mod_status`, `start` is `lobby_start` (`OutOfOrder` becomes `err:NOT_READY`), `players[].mod_status` comes from the last status events, the received manifest and `start_requested` from the client events; the menu's ready toggle is `LOBBY_READY` and the player list is `LOBBY_STATE` (D-124), `loaded` is the `JOIN_READY` answer after the world load. Implemented by `NetMenuLobby` (below) |
| `NetMenuLobby`, `ILobbyTransport` | `menu_lobby_net.*` (in `mf3_syncbridge`) | the `IMenuLobbyNet` over `LockstepHost` / `LockstepClient` (D-124). It owns one session that lives in the menu, before any world exists, and pumps it on its own thread every 20 ms (`pump_once(now)` in tests): this is the pump without a world (R4). Calls return at once; connecting and save hashing (`Options::save_sha256`, the hash of a local save by name) run on the pump thread without the lock. Host: `host` binds the listener at once (`port_in_use`), then hashes the save (`save_unreadable`) and opens the lobby with the manifest and `set_lobby_details` (name, save, own ready mark); `start` needs every client marked ready (`LOBBY_READY`) and `lobby_ready()` (`err:NOT_READY` with the player's name or `mods`); `session_start` once its own world and every client loaded (`HostClientReady`). Join: `join` connects with `kCapModhubSync` (`connect_failed`, `rejected`, `disconnected` with the reason name); manifest and revision from `ClientModManifest`, players, save name and save hash from `LOBBY_STATE`; `save.match` compares the host's save hash with the hash of the local save of that name; `report_mod_status` and the ready mark wait until the lobby is entered; `loaded` sends `JOIN_READY` with the local hash (`ok = false` when it differs, the host then drops the join); `session_start` on `SESSION_START`. Ping: the host shows each client's last heartbeat round trip, a join its own. `take_host()` / `take_client()` hand the started session over; nothing consumes them yet (the in-game runtime `SyncRuntime` still creates its own session). `make_tcp_lobby_transport()` is the TCP transport (wildcard dual-stack listener) |
| `IndexStats`, `modhub_mods_dir` | `package_index.*` | cumulative figures of the worker (scans, hashed packages, failed packages, bytes, microseconds) for the measurement of acceptance task 10, and `<public>/mod.io/10640/mods` from a public folder the caller got from the system (empty when none, never a guessed drive) |

Tests: `mf3_bridge_tests "[pkgindex]"` (pending, scan and hash, kind selection, equality with `summarize_package`, refresh, ambiguity, unreadable packages, worker thread, stats), `"[menuipc]"` (vector from the Lua encoder, byte-identical output, every Lua error code, limits, truncation and mutation), `"[menuroutes]"` (every route with a fake net layer: pending, blockers, refusals, snapshots) and `"[menumodsync]"` (hex, route answers, the MF3 digest equal to the host's manifest digest, conversions both ways, status mapping for every `SyncError`). Lua: `tests/lua/test_menu.lua` (built-in hash comparison, `mp_self` ids, ports and client for `lobby.hashes`, the MF3 version comparison). `mf3_syncbridge_tests "[menulobbynet]"`: `NetMenuLobby` host and joins on the in-memory transport (lobby entry, manifest, save match and mismatch, statuses and ready marks seen by the host and the other joins, the start gate, loading and session start on both sides, hand-over, a join with another save refused at `JOIN_READY`, leaving from either side, every error code) and one run of the pump threads over loopback TCP. `net/`: `mf3_net_tests "[lobby]"` covers `LOBBY_STATE` / `LOBBY_READY` (sent after the manifest, propagation, throttling, departures, protocol errors on both sides); `mf3_core_tests` their codecs.

Limits, all **[TO VERIFY]** in the game: the Mod Hub path on a real install, the volatility of the two excluded cache files (`mod_sync_probe.md`), how the game orders duplicate ids across roots (the reason for `ambiguous`), and the time to hash 40-70 packages on a real disk (the worker keeps the menu responsive; the figure belongs in acceptance task 10).

## 9. Transport in `net/` (lobby phase, D-114)

Specification: `docs/testing/prompts/mod_sync_net.md`. Message layouts and numbers: `docs/PROTOCOL.md` §3.1. This section records what the implementation does and where it departs from the prompt.

**Messages** (`core/include/mf3/core/net/protocol.hpp`): `MOD_MANIFEST` `0x000B` (host to client, payload exactly `encode_manifest`), `MOD_SYNC_STATUS` `0x000C` (client to host, payload exactly `encode_status`), `LOBBY_START` `0x000D` (host to client, empty payload). `LOBBY_START` is a message, unlike the prompt's "API call only": without it a client in the lobby cannot know when to load the save. All three are legal only after `HELLO_ACCEPT`. A payload that does not decode is `DISCONNECT(PROTO_ERROR)`.

**Entering the lobby.** `HELLO_REQ.client_caps` bit 0 is `kCapModhubSync` (`mod_sync.hpp`). With a manifest set on the host (`LockstepHost::set_mod_manifest`, which fails on a non-canonical or oversized manifest) a client that sets the bit is accepted after the checks up to the hook set (`PROTO`, name, session in progress, server full, game build, hook set); its `mod_set_sha256` and `save_sha256` are not compared. The host answers `HELLO_ACCEPT` followed by `MOD_MANIFEST` and the peer is in the **Lobby** phase. The decision does not depend on whether the mod hashes happen to be equal: a lobby client always gets the manifest, so the client never has to guess whether one is coming (the diff gives `Ready` at once when nothing differs). Rules around it:

- No bit: nothing changes (`MOD_MISMATCH`, `SAVE_MISMATCH`, no manifest).
- Bit set, host without a manifest: `HELLO_REJECT(FAIL_CLOSED)`. A lobby client is always a build with the same hook set, so it never meets a host that predates the lobby.
- Bit set after `lobby_start()`: `HELLO_REJECT(SESSION_IN_PROGRESS)`.
- `save_sha256` is not checked at `HELLO_REQ` because the join may not have the save yet. It is still verified by `JOIN_READY.loaded_save_sha256` against the host's hash (wrong hash: `ResyncFailed`, as for any client).
- `world_session_nonce` and `start_tick` are still assigned at `HELLO_ACCEPT` (R1 of `menu_tile.md` §5 wanted them at `SESSION_START`; the nonce is a per-process value that does not need a world, so this was left alone).

**Lobby.** The host keeps the last `ModSyncStatus` per lobby client (`Checking` until the first report) and emits `HostClientSyncStatus` for every message. `lobby_ready()` is true when every lobby client is `Ready` (vacuously without lobby clients). `lobby_start(now_ms)` fails with `OutOfOrder` unless `lobby_ready()`; on success it sends `LOBBY_START` to every lobby client and moves them to the loading phase (`loading_timeout_ms` applies), where the existing `JOIN_READY` and `SESSION_START` path runs. A `Failed` client stays in the lobby and may report again; only a disconnect or the idle timeout removes it. A lobby client that disconnects leaves no `PEER_LEFT` (it never was a session peer) but does raise `HostClientDisconnected`.

**Client.** `ClientState::Lobby` after `HELLO_ACCEPT` when the bit was set. Events `ClientModManifest` (once per connection, a second one is a protocol error) and `ClientLobbyStarted` (state becomes `LoadingSave`, so `notify_save_loaded` is allowed only after it). `send_mod_status` is legal only in the lobby and after the manifest. `JOIN_READY` from a lobby peer, `MOD_SYNC_STATUS` from any peer that is not in the lobby, and `MOD_MANIFEST` or `LOBBY_START` from a client are protocol errors.

**Timeouts and rate.** Lobby peers are pinged like running ones. The host drops a lobby client after `HostConfig::lobby_idle_timeout_ms` (default 60 s) without any frame: a pong and a `MOD_SYNC_STATUS` both count, so a download that lasts minutes survives on heartbeats alone, while a silent client does not. The client drops the host after `ClientConfig::lobby_idle_timeout_ms` (default 60 s). A client that sends more than `HostConfig::lobby_max_status_per_second` (default 100) statuses within one second is dropped with `PROTO_ERROR`; a bridge reporting at 20 Hz stays far below it. The 4 KiB pre-handshake limit is untouched; the manifest travels under the 1 MiB established limit.

**Resync and rejoin.** A resync takes in only running peers, so a peer in the lobby (any status) never receives `RESYNC_START`; a peer reaches the running phase only through `JOIN_READY`, which it can send only after `LOBBY_START`, i.e. after every lobby client reported `Ready`. This replaces the per-resync `mod_set_sha256` comparison for lobby clients: their hash in `HELLO_REQ` is the pre-download one and is meaningless after a sync. Clients without the bit are still compared at `HELLO_REQ`. A rejoin after a world change is a new connection and runs the lobby again; `RESTART_REQUIRED` (`pending_join`) is the bridge's business: it reconnects and reports `Checking`.

**Lobby state and ready marks (D-124).** `LOBBY_STATE` `0x000E` (host to client) carries the save name and hash and every player of the lobby: the host first (client id 0, status `Ready`), then the lobby clients by client id, each with the name, the ready mark, the full number of issues and the last status (at most 16 issues). The host sends it right after `MOD_MANIFEST` and then after every change (a client joins or leaves the lobby, a status or a ready mark changes, `set_lobby_details`), at most every 200 ms, and never after `LOBBY_START`. `LOBBY_READY` `0x000F` (client to host, one byte) is the player's ready mark; it counts against the same rate limit as `MOD_SYNC_STATUS` and is legal only in the lobby. Both use the existing `kCapModhubSync` bit: no build with the bit has been released, so no version negotiation is needed. Host API: `set_lobby_details`, `lobby_players`, `lobby_ready_mark`, `client_rtt_ms`; client API: `send_lobby_ready`, `lobby_state`, `lobby_state_revision`. A `LOBBY_STATE` from a client, a `LOBBY_READY` from the host, either outside the lobby or before the manifest is a protocol error. The ready mark does not gate `lobby_start()` in `net/`; `NetMenuLobby::start` checks it.

**Save transfer in the lobby (D-128).** A lobby client that lacks the host's save asks for it with `LOBBY_SAVE_REQ` `0x0010` (the save hash of `LOBBY_STATE`); the host streams it as one zstd frame (`LOBBY_SAVE_START` `0x0011`, `LOBBY_SAVE_CHUNK` `0x0012`, `LOBBY_SAVE_END` `0x0013`), and either side ends a transfer with `LOBBY_SAVE_ABORT` `0x0014` and a reason, without closing the connection. Host: `set_lobby_save_source(ILobbySaveSource*)` (`core/include/mf3/core/sync/lobby_save.hpp`) opens a reader for the lobby save (`HostConfig::save_sha256`, never all zeros); without a source, or for another hash, the request is refused with `UNAVAILABLE`. Chunks are sent from `poll()` with the resync chunk size, compression level, per-poll budget, send high-water mark and size limits, one transfer per client; with a SHA-256 set the bytes read are hashed and a file that changed after it was hashed ends as `HASH_MISMATCH` before `LOBBY_SAVE_END`. Events `HostLobbySaveSent` and `HostLobbySaveFailed` (with `by_client`). `lobby_start()` cancels every running transfer. Client: `set_lobby_save_sink(ILobbySaveSink*, const ISha256*)`, `request_lobby_save(now)`, `cancel_lobby_save(now)`, `lobby_save_progress()` (`Idle`, `Requested`, `Receiving`, `Done`, `Failed` with the error); the sink writes decompressed bytes in order and the file is committed only after the size, the end of the zstd frame and the SHA-256 match (otherwise it is aborted, as on a disconnect or `LOBBY_START`). Events `ClientLobbySaveReceived` and `ClientLobbySaveFailed` (with `by_host`). Both sides give up after `lobby_save_stall_timeout_ms` (default 30 s) without progress. A client never loads the received save here: it is an ordinary save file that the menu loads after `LOBBY_START`. Tests: `mf3_net_tests "[lobbysave]"`, `mf3_core_tests "[lobbysave]"`.

**Not done here.** A save selection message (R3: the save is the one of `HostConfig::save_sha256`); wiring the save transfer into `NetMenuLobby`, the menu routes and the Lua lobby, and the bridge's source and sink over the save folder (R6 in the game); a host-initiated removal of a lobby client (`kick` works on session peers only); handing the started session to the in-game runtime (`take_host` / `take_client` exist, `SyncRuntime` does not use them); runs in the game.
