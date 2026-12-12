#pragma once

// Windows only. PROBE, observes only (config.txt `probe_alloc=1`, docs/testing/
// probes_alloc_gametime.md): finds out whether the `std::string` that the game's `getenv`
// wrapper returns lives on the process heap, which is what os_hooks.cpp assumes when it
// answers an IPC request with more than 15 characters (`HeapAlloc`; [GRA] confirmed by this probe:
// process_heap, docs/re_notes/session_lifecycle_40444.md section 7).
//
// Two parts, both reached from the game's own scripts through the shared os.getenv IPC hook
// (no new hook):
//   - a route "probe." that answers `probe.long` (40 characters), `probe.mid` (200) and
//     `probe.huge` (5000, the over-aligned layout) through the same path as every other IPC
//     reply. A Lua loop that asks for them many times and checks them (the test mod
//     docs/testing/mods/mf3_allocprobe) shows whether the game's destructor survives them;
//   - `probe.direct`: once, it sets long environment variables in the game's CRT, calls the
//     game's getenv wrapper itself on them and checks the returned strings against the
//     process heap (HeapSize). The verdict goes to bridge.log (`alloc probe RESULT ...`).
// The probe writes nothing to the game except those environment variables, which it removes
// again, and it leaks the two strings it makes (about 5 KiB, once).

#include <cstddef>
#include <span>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/build_gate.hpp"
#include "mf3/bridge/symbol_resolver.hpp"

namespace mf3::bridge {

// Hooks os.getenv (shared with the IPC users) and registers the route. Fail-closed like the
// other activations: wrong build, an unresolved site or an unexpected instruction = nothing.
[[nodiscard]] core::Result<void> activate_alloc_probe(
    std::span<std::byte> image, LogFn log,
    const BuildFingerprint& expected_build = kBuild40444) noexcept;

}  // namespace mf3::bridge
