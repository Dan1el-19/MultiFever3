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

}  // namespace mf3::bridge
