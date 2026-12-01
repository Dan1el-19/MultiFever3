#pragma once

// Windows only: diagnostic hook on `CommandList::Add` that logs the player's
// commands. It only reads. It is not a critical target: when it cannot be
// installed the failure is logged and the rest of the bridge keeps working.

#include <cstddef>
#include <span>
#include <string_view>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/symbol_resolver.hpp"

namespace mf3::bridge {

// Receives a block of '\n' terminated lines. Called from the writer thread (and
// from flush_command_log), never from the hooked game thread.
using SinkFn = void (*)(std::string_view block) noexcept;

// Resolves `CommandList::Add` in `image` (a module mapped in this process) and
// installs the hook. Succeeds at most once per process.
[[nodiscard]] core::Result<CommandAddTargets> activate_command_log(std::span<std::byte> image,
                                                                   LogFn log, SinkFn sink) noexcept;

// Diagnostics for the scripts: which thread runs which script, which thread runs
// the script update, and when a thread gets its Lua state and random generator.
// Needs the command log to be active (it shares its writer). On failure it is
// logged, nothing is hooked and the command log keeps working.
[[nodiscard]] core::Result<ScriptTargets> activate_script_log(std::span<std::byte> image,
                                                              LogFn log) noexcept;

// EXPERIMENTAL. Makes the draws of math.random in a script callback depend only
// on the world, the script and the simulation counter: before a callback runs,
// the generator of the Lua state it runs in is reseeded with
// reseed_value(world nonce, script reference, counter), the first time the
// callback draws (unless it seeds the generator itself). This WRITES to the
// generator objects of the game. Needs the script log. Fail-closed: when a
// target does not resolve nothing is hooked; a generator that does not look as
// expected is left alone and counted.
[[nodiscard]] core::Result<ReseedTargets> activate_reseed(std::span<std::byte> image, LogFn log,
                                                          std::uint64_t world_nonce) noexcept;

// Writes the queued samples and the call counts now.
void flush_command_log() noexcept;

// For DLL_PROCESS_DETACH at process exit: writes the call counts only, without
// allocating and without waiting for a lock that a terminated thread may hold.
void dump_command_counts_at_exit() noexcept;

}  // namespace mf3::bridge
