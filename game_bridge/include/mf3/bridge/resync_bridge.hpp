#pragma once

// Windows-only activation of the game-side ISaveProvider for v1 resync (PR 16, B1 host load).
// Off by default: enabled only when mf3\config.txt contains `resync_provider=1`.
//
// Wires together:
//  - BcryptSha256 (mf3::bcrypt, streaming SHA-256 via Windows BCrypt, fail-closed if unavailable)
//  - GameSaveProvider rooted at %APPDATA%\Transport Fever 3\save (atomic .sav.tmp -> .sav)
//  - SaveBridgeChannel registered under prefix "resync." on os_hooks's single process-wide
//    LuaIpcDispatcher (zero double MidHooks with reseed=1 or lua_bridge=1)
//  - set_reseed_world_nonce callback invoked before host and client load the resync save
//
// Fail-closed: wrong game build, unavailable BCrypt, unresolved os.getenv call site,
// unexpected instruction byte, or any failed hook enable => nothing stays hooked and
// active_save_provider() stays null.

#include <cstddef>
#include <filesystem>
#include <span>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/build_gate.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/bridge/symbol_resolver.hpp"
#include "mf3/core/hash.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

// Activates (or reuses) the shared os.getenv IPC MidHook via os_hooks, registers the "resync."
// route, and constructs the production GameSaveProvider backed by BcryptSha256. If
// `save_dir_override` is empty, defaults to %APPDATA%\Transport Fever 3\save.
// `keep_snapshot_on_failure` (config `resync_debug=1`): a failed capture leaves its .sav on disk.
[[nodiscard]] core::Result<CallSites> activate_resync_bridge(
    std::span<std::byte> image, LogFn log, const BuildFingerprint& expected_build = kBuild40444,
    const std::filesystem::path& save_dir_override = {},
    bool keep_snapshot_on_failure = false) noexcept;

// Unregisters the "resync." route, releases the shared os.getenv IPC hook if no other routes
// remain, and resets active pointers (for tests; the game never calls it).
void deactivate_resync_bridge() noexcept;

// Live pointers for LockstepHost / LockstepClient once activate_resync_bridge succeeded
// (outlive any session object created afterwards, docs/SAVE_PROVIDER.md §2 pkt 7).
[[nodiscard]] core::ISaveProvider* active_save_provider() noexcept;
[[nodiscard]] const core::ISha256* active_resync_sha256() noexcept;
[[nodiscard]] SaveBridgeChannel* active_save_bridge_channel() noexcept;
// The folder the game's saves (and the resync snapshots) live in; empty while inactive.
[[nodiscard]] std::filesystem::path active_save_dir() noexcept;

}  // namespace mf3::bridge
