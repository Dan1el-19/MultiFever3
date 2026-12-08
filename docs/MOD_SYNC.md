# Mod synchronization: manifest, diff and wire format (core)

Status: implemented in `core/` and tested with mocks only. Nothing here has run in the game, and nothing is wired to the bridge, the menu or `net/` yet. Decision: `D-107` (`docs/DECISIONS.md`). Task: `PROGRESS.md` §4, task 9. Specification and build 40444 verification: `docs/research/mod_sync.md`. Menu side (Lua): `docs/research/menu_lobby_lua.md`.

Tags as elsewhere: **[STAT]** read in files or code, **[HYPOTHESIS]** inference, **[TO VERIFY]** needs the game.

## 1. What exists

| Piece | File | Role |
| :--- | :--- | :--- |
| Model, host build, join diff, status mapping | `core/include/mf3/core/modset/mod_sync.hpp`, `core/src/mod_sync.cpp` | pure logic; the disk and the game are reached through `IPackageIndex` (host) and `LocalInventory` (join) |
| Byte format of the two messages | `core/include/mf3/core/modset/mod_sync_codec.hpp`, `core/src/mod_sync_codec.cpp` | `encode_manifest`/`decode_manifest`, `encode_status`/`decode_status` |
| Tests | `tests/modset/test_mod_sync_build.cpp`, `test_mod_sync_diff.cpp`, `test_mod_sync_codec.cpp`, fixtures in `mod_sync_fixture.hpp` | target `mf3_modset_tests`; fake SHA-256 and a map-backed `IPackageIndex` |
| Prompt for the `net/` agent | `docs/testing/prompts/mod_sync_net.md` | message types, lobby phase, timeouts |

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

1. Built-in mods: the Lua diff checks existence only; this diff also compares the content hash (a different game build or a modified built-in mod is a real mismatch and is already inside `mod_set_sha256`).
2. DLC: the Lua manifest lists names; the manifest here also carries the revision (informational, not compared).
3. Hashes are 32 bytes here and lower-case hex strings in Lua (`lobby.hashes`); the bridge converts. `mp_self.content_hash` is `mp_digest`, `mp_self.version` is `mp_version`.
4. Lua `order` is the position in `mods`; Lua `modhub_mod_id` is the decimal string of the `u64`.
5. The Lua downloader (`Downloader`) is the only download logic: `api.modhub` is privileged and reachable only from the menu state (`mod_sync.md` §7.1). This module has no downloader; its `DownloadRequest` list and `status_for` are the contract with it.

## 5. Wire format

Little-endian, fixed width, no floats; strings are `u16` length plus UTF-8. Layouts are in `mod_sync_codec.hpp` and frozen by a byte-exact test.

- **MOD_MANIFEST** (host to join): protocol, capabilities, MF3 version, `mp_digest`, DLCs, mods in load order (`id`, kind, Mod Hub id, revision, total size, file count, content hash), `modParams`. About 15 KB for 70 mods; it does not fit the 4 KiB pre-handshake frame limit, so it is sent after `HELLO_ACCEPT` (1 MiB limit), `kMaxManifestBytes` is 1 MiB.
- **MOD_SYNC_STATUS** (join to host): state (`Checking`, `Downloading`, `Verifying`, `Ready`, `Failed`), completed/total, active mod id, issues `{code, mod_id, count}`.

Decoders bound every count by the remaining bytes before allocating, reject trailing bytes, reject non-canonical order and apply `validate_manifest`; a test truncates at every length and flips bytes. Message type numbers, framing and the lobby state machine are `net/` work (`docs/testing/prompts/mod_sync_net.md`); `0x03xx` stays reserved for v2.

## 6. Not done

- `net/`: the two message types, a lobby phase before the world, heartbeat tolerance during downloads, gating `SESSION_START` on every client's `Ready` (prompt for the external agent).
- Bridge: the `IPackageIndex` implementation (hashing worker, Mod Hub directory scan, reading the active list and `modParams` of the host's save, which is N1 of `docs/MOD_SET.md`), the `lobby.*` routes that carry the manifest and `lobby.hashes` (prompt `menu_tile_bridge.md`, task B), conversion between this model and the menu's text channel.
- Lua: aligning `mf3_menu_modcheck.lua` with §4.1 (hash comparison of built-in mods).
- Game: every `[TO VERIFY]` item of `mod_sync.md` §7.3 (probe plan `docs/testing/mod_sync_probe.md`), in particular whether a downloaded mod appears in `ModRep` without a restart, and the volatility of the two excluded cache files.

## 7. Tests

`mf3_modset_tests` (`build/tests/mf3_modset_tests "[modsync]"`, also part of `ctest`): content hash invariants (file order, content, size, rename, id and revision excluded, invalid and duplicate paths), Mod Hub id parsing, host build (load order, canonical order, local mod blocks, all blockers reported, invalid input, pending, zero hash, `validate_manifest` rules), MF3 digest, the diff table row by row, the status mapping, a host to bytes to join path, codec round trip, frozen layout, truncation at every length, byte mutation, hostile counts, structural rules enforced by the decoder, size of a 70-mod manifest.
