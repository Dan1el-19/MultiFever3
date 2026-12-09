#pragma once

// Windows only: SafetyHook InlineHook on Lua 5.2 `lua_load` for main-menu prefix injection
// behind `menu_tile=1` (and read-only / M4 probes behind `probe_menu=1`). Default off.

#include <cstddef>
#include <cstdint>
#include <span>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/symbol_resolver.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

enum class MenuTileHookMode : std::uint8_t {
  // Production Task A (`menu_tile=1`, `probe_menu=0`): zero-alloc, zero-lock fast path for
  // non-matching chunks; prefixes `gui/menu/main_menu.tl` when not bytecode (`0x1B`).
  Inject = 0,
  // Probe M3 (`menu_tile=0`, `probe_menu=1`): read-only observation of `lua_load` chunk names,
  // Lua states, thread IDs and timings for the first 60 s; modifies no chunks.
  ProbeM3 = 1,
  // Probe M4 (`menu_tile=1`, `probe_menu=1`): M3 logging plus the log-only one-line M4 probe
  // prefix on `gui/menu/main_menu.tl`; does not call `mf3_menu.install()`.
  ProbeM4 = 2,
};

struct MenuTileStats {
  std::uint64_t main_menu_hits = 0;
  std::uint64_t injected = 0;
  std::uint64_t skipped_bytecode = 0;
  std::uint64_t skipped_stub = 0;
  std::uint64_t skipped_mode = 0;
  std::uint64_t probe_chunks = 0;
  std::uint64_t probe_states = 0;
};

// Resolves `lua_load` (exact-count chain, four-callers check) and installs the SafetyHook
// InlineHook atomically (fail-closed on any resolution, conflict, or enable failure).
[[nodiscard]] core::Result<LuaLoadTargets> activate_menu_tile_hook(
    std::span<std::byte> image, LogFn log, MenuTileHookMode mode = MenuTileHookMode::Inject,
    const char** failed_step_out = nullptr) noexcept;

void deactivate_menu_tile_hook() noexcept;
[[nodiscard]] bool menu_tile_hook_active() noexcept;
[[nodiscard]] MenuTileStats menu_tile_stats() noexcept;

}  // namespace mf3::bridge
