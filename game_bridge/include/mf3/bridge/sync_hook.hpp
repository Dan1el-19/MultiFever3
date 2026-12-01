#pragma once

// Windows only: installs the sync detour on CommandList::Add and the pump on the UI thread
// of the game (docs/SYNC_DESIGN.md §12). Switched on by `sync=loopback|host|join` in
// mf3\config.txt, off otherwise.

#include <cstddef>
#include <span>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/config.hpp"

namespace mf3::bridge {

// Needs the GameTime counter to be published (command_log.hpp) and the game build the
// layouts were checked on. Fail-closed: on any error nothing is hooked, the reason is in
// the log, the game stays untouched. Succeeds at most once per process.
[[nodiscard]] core::Result<void> activate_sync(std::span<std::byte> image, LogFn log,
                                               const BridgeConfig& config) noexcept;

// Called when the process exits (DllMain, process detach): writes the black box of a
// session that is still running, on the calling thread (flight_dump.hpp). Does nothing when
// sync is off, the recorder is empty or the same content is already on disk.
void dump_flight_at_exit() noexcept;

}  // namespace mf3::bridge
