#pragma once

// Windows only: makes `os.clock`, `os.time`, `os.date` and `os.getenv` of the game's Lua
// scripts deterministic. EXPERIMENTAL, part of the reseeding (config.txt `reseed=1`).
//
// The game's own `os` functions are left in place. The calls of the CRT inside them
// (`clock`, `_time64`, `_mktime64`, `strftime`, `_localtime64` and the wrapper of
// `getenv`) are found by the resolver (symbol_resolver.hpp, resolve_os_time_targets)
// and hooked one by one at the call instruction (a SafetyHook mid hook). What a hook
// does depends on where the call comes from:
//   - inside a script callback (the callback of this thread is still running, see
//     os_time_enter_callback): the call is skipped and its result comes from the
//     simulation counter of the callback (os_time.hpp), in UTC;
//   - anywhere else (the GUI, the compiler of Teal, other threads): nothing is changed.
// Nothing outside the `os` functions is touched: the same CRT functions called by the
// engine are not hooked.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/build_gate.hpp"
#include "mf3/bridge/lua_ipc.hpp"
#include "mf3/bridge/symbol_resolver.hpp"

namespace mf3::bridge {

// A script callback begins on this thread. `counter` is GameTime.updateCount as the
// callback saw it, `frame` the stack pointer at its entry and `return_address` what is
// stored there (the same pair the reseeding uses to tell that the callback is still
// running). Cheap, and harmless while the hooks are not installed.
void os_time_enter_callback(std::uint64_t counter, std::uint64_t frame,
                            std::uint64_t return_address) noexcept;

// No callback of this thread is running (a new script starts, or the counter of a
// callback could not be read): the `os` functions are the game's own again.
void os_time_leave_callback() noexcept;

// How often the hooks changed something, and how often they met a call that is not
// from a callback.
struct OsTimeCounts {
  std::uint64_t clock = 0;    // os.clock
  std::uint64_t time = 0;     // os.time() and os.date() without a time
  std::uint64_t mktime = 0;   // os.time(table)
  std::uint64_t zone = 0;     // os.date formats whose %Z or %z was pinned
  std::uint64_t local = 0;    // os.date without "!": calendar forced to UTC
  std::uint64_t getenv = 0;   // os.getenv answered with nil
  std::uint64_t outside = 0;  // calls not from a callback, left alone
  std::uint64_t failed = 0;   // memory of the game could not be read or written
  std::uint64_t ipc = 0;      // framed __MF3_IPC_v1__ calls handled on os.getenv
};

[[nodiscard]] OsTimeCounts os_time_counts() noexcept;

// Registers or removes a prefix route (e.g. "cmd.", "resync.") on the single process-wide
// LuaIpcDispatcher attached to the hooked `os.getenv` call site. Multiple subsystems
// (lua_bridge, resync_bridge) share this dispatcher and the single `os.getenv` MidHook,
// with zero hook collision against PR 19's `reseed=1` hooks. Thread-safe.
void register_os_getenv_ipc_route(std::string prefix, LuaIpcDispatcher::Handler handler);
void unregister_os_getenv_ipc_route(std::string_view prefix) noexcept;
[[nodiscard]] std::size_t os_getenv_ipc_route_count() noexcept;

// Resolves the call sites in `image` (a module mapped in this process) and installs
// all the hooks, or none (fail-closed): the game build must be `expected_build`, every
// target must resolve, every site must hold the instruction expected there and every
// hook must be created and enabled. A failure is logged (`os time DISABLED: ...`) and
// nothing stays hooked. Refused while hooks of an earlier call are installed.
[[nodiscard]] core::Result<OsTimeTargets> activate_os_time(
    std::span<std::byte> image, LogFn log,
    const BuildFingerprint& expected_build = kBuild40444) noexcept;

// Installs ONLY the `os.getenv` call-site MidHook(s) so Lua IPC works even when `reseed=0`.
// If `activate_os_time` or another IPC subsystem already hooked `os.getenv`, reuses those
// sites without double-hooking. Fail-closed on wrong build, unresolved targets, unexpected
// opcode, or failed enable.
[[nodiscard]] core::Result<CallSites> activate_os_getenv_ipc(
    std::span<std::byte> image, LogFn log,
    const BuildFingerprint& expected_build = kBuild40444) noexcept;

// The address of the function that every os.getenv site calls (the game's getenv wrapper), as
// read before the sites were hooked, or 0 when the sites are not hooked or do not all call one
// function through `call rel32`. The bytes at a hooked site cannot be read for this any more.
[[nodiscard]] std::uint64_t os_getenv_wrapper_address() noexcept;

// Removes the hooks (a no-op when there are none). `deactivate_os_getenv_ipc` removes
// standalone getenv-only hooks only once no IPC routes remain registered.
void deactivate_os_time() noexcept;
void deactivate_os_getenv_ipc() noexcept;

// Thread predicate used by `activate_os_localtime_utc`: returns true on threads
// where `_localtime64` inside `os.date` should be redirected to `_gmtime64` (UTC).
using LocalTimeThreadPredicate = bool (*)() noexcept;

// Installs ONLY the `_localtime64 -> _gmtime64` UTC redirect for `os.date` when
// `predicate()` returns true (used by `det_getlocaltime=1` so `"Local"`
// time-of-day mode is timezone- and DST-independent even when `reseed=0`). Shares
// the `kLocal` MidHook(s) cleanly with `activate_os_time` without double-hooking.
// Fail-closed: unresolved targets, unbound `_gmtime64`, or failed enable leaves
// nothing hooked.
[[nodiscard]] core::Result<CallSites> activate_os_localtime_utc(
    std::span<std::byte> image, LogFn log, LocalTimeThreadPredicate predicate) noexcept;

void deactivate_os_localtime_utc() noexcept;

}  // namespace mf3::bridge
