#pragma once

// Windows only: the diagnostics and the experiments of the bridge, all of them
// off unless mf3\config.txt switches them on (config.hpp). The hooks on the game's
// threads never write a file: they hand records to the writer thread
// (event_queue.hpp). The command log only reads. A part that cannot be installed
// is logged and the rest of the bridge keeps working.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/build_gate.hpp"
#include "mf3/bridge/config.hpp"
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
// Needs the shared state (made by activate_command_log or activate_extras). With
// `with_events` false only the hook that counts the script updates is installed
// (the reseeding needs the counter). All or nothing: on failure it is logged and
// nothing of it stays hooked.
[[nodiscard]] core::Result<ScriptTargets> activate_script_log(std::span<std::byte> image, LogFn log,
                                                              bool with_events = true) noexcept;

// EXPERIMENTAL. Makes the draws of math.random in a script callback depend only
// on the world, the script and the simulation counter: before a callback runs,
// the generator of the Lua state it runs in is reseeded with
// reseed_value(world nonce, script reference, counter), the first time the
// callback draws (unless it seeds the generator itself). This WRITES to the
// generator objects of the game. Needs the script update hook.
//
// The counter is GameTime.updateCount, read natively (it is part of the game's
// state, so it is the same on every instance that runs the same world). It is read
// at the entry of every script update, with the engine of that very call: the engine
// of a world that is gone is freed memory and nothing signals that it went, so no
// other code calls the getter with a remembered engine. A script callback uses the
// number of the last update. The entity of the world's GameTime component comes
// from CGameTime::GameTimeChanged. [UNVERIFIED IN GAME]
// After a world is left, its last number stays until the first update of the next
// one or set_reseed_world_nonce: a callback in between is seeded with it, and no
// memory of the old world is read for that.
// `world_nonce` is the starting value of the nonce, see set_reseed_world_nonce.
//
// Fail-closed: nothing is hooked unless the game build is `expected_build`, all
// targets resolve (exactly ReseedTargets::kExpectedCallbacks callbacks, and the
// GameTime targets) and all hooks can be enabled (otherwise those already enabled
// are removed again). At run time a generator that does not look as expected is
// left alone and counted; what was written is read back and checked. A callback
// whose counter cannot be read (entity not learned yet, values implausible) is not
// reseeded and counted (`nocounter`): there is no substitute counter. A callback
// before the first update that has read the counter is counted the same way.
[[nodiscard]] core::Result<ReseedTargets> activate_reseed(
    std::span<std::byte> image, LogFn log, const ScriptTargets& scripts, std::uint64_t world_nonce,
    const BuildFingerprint& expected_build = kBuild40444) noexcept;

// Reads the GameTime counter for the sync runtime without reseeding: the same targets as
// the reseeding (GameTimeChanged, the component getter), nothing is written to the game.
// Needs the script update hook (activate_script_log), once, and is refused when the
// reseeding already installed them (then call publish_update_count). Fail-closed like
// activate_reseed, including the build check.
[[nodiscard]] core::Result<GameTimeTargets> activate_game_time_counter(
    std::span<std::byte> image, LogFn log,
    const BuildFingerprint& expected_build = kBuild40444) noexcept;

// PROBE (config.txt `probe_gametime=1`, docs/testing/probes_alloc_gametime.md): the hooks on
// GameTimeChanged and on the script update also report what they read, and the writer thread
// logs the first calls one by one and a summary every 10 s (call rates, threads, counter
// steps, the value in the hook against the Update's). Observes only. Needs the script update
// hook and the GameTime hooks (reseed, sync or activate_game_time_counter): false and logged
// when they are not there.
bool activate_gametime_probe(LogFn log) noexcept;

// Makes the simulation thread publish GameTime.updateCount at every update, for
// published_update_count. Needs the counter machinery (reseed or activate_game_time_counter).
void publish_update_count() noexcept;

// True when published_update_count can ever return a value (the counter is being published).
[[nodiscard]] bool published_update_count_available() noexcept;

// The last published GameTime.updateCount; nothing when it is not published or cannot be
// read (no world, entity not learned yet). Safe to call from any thread. It stands while
// the game is paused.
[[nodiscard]] std::optional<std::int64_t> published_update_count() noexcept;

struct PublishedWorldState {
  std::optional<std::int64_t> update_count;
  std::optional<std::int64_t> tick_count;
  std::optional<std::int64_t> world_entity;
  std::uint64_t update_calls = 0;
  bool available = false;
  // Populated when Hook 2 (`det_sim_step=1`) is active (Method A lifecycle).
  bool has_world_lifecycle = false;
  bool world_active = false;
  std::uint64_t world_generation = 0;
  std::uint64_t world_stop_count = 0;
};

// Snapshot of the simulation's last published counters and update call count. Safe to call
// from any thread.
[[nodiscard]] PublishedWorldState published_world_state() noexcept;

// Sets the world nonce of the reseeding: pass the session's `world_session_nonce`
// (HELLO_ACCEPT / SESSION_START / RESYNC_START), which is the same on every peer
// and changes whenever the world is loaded again, so that equal worlds draw equal
// numbers. Call it before the simulation runs after each load; it also makes the
// bridge learn the world's GameTime entity again. Thread safe. False (and nothing
// done) when the reseeding is not active.
bool set_reseed_world_nonce(std::uint64_t nonce) noexcept;

// Installs what `config` asks for and nothing else: with every switch off it does
// nothing at all. Each part that fails is logged and stays out; the others are
// not affected. The writer thread (`sink`) exists when any part is on.
void activate_extras(std::span<std::byte> image, LogFn log, SinkFn sink,
                     const BridgeConfig& config) noexcept;

// Writes the queued samples and the call counts now.
void flush_command_log() noexcept;

// For DLL_PROCESS_DETACH at process exit: writes the call counts only, without
// allocating and without waiting for a lock that a terminated thread may hold.
void dump_command_counts_at_exit() noexcept;

}  // namespace mf3::bridge
