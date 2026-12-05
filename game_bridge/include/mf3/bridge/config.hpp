#pragma once

// mf3\config.txt: the switches of the diagnostics and of the experiments of the
// bridge. Everything is off unless it is switched on explicitly; a missing,
// unreadable, oversized or malformed file therefore means "off".
//
// Format: one `key=value` per line, `#` or `;` at the start of a line begins a
// comment. A switch is on only when its value is exactly `1`. Unknown keys are
// ignored; for a repeated key the last line counts.
//
// The lockstep stitch (docs/SYNC_DESIGN.md) has one mode key, `sync`, whose value is
// `loopback`, `host` or `join` (anything else, a missing key included, means off) and a
// few numeric / text keys that only matter when a mode is set. A number that is not a
// plain decimal in its range is ignored (the default stays).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace mf3::bridge {

// A longer file is not read at all.
constexpr std::size_t kMaxConfigBytes = 4096;

enum class SyncMode : std::uint8_t {
  Off = 0,
  // One instance, no network: the session has only the local player. Player commands go
  // through the whole path (suppress, sequence, bundle, deferred execution), so it tests the
  // detour and the deferral of CommandList::Add without a second game.
  Loopback = 1,
  // A session over TCP. The game is NOT stepped by the session yet; see SyncOptions.
  Host = 2,
  Join = 3,
};

struct BridgeConfig {
  bool log_commands = false;  // log_commands=1: hook CommandList::Add, write commands.log
  bool log_scripts = false;   // log_scripts=1: hook the script update, log threads and scripts
  bool reseed = false;        // reseed=1: EXPERIMENTAL, writes the Lua random generators

  // sync=loopback|host|join: EXPERIMENTAL. Replaces the Add logger (log_commands is not
  // installed then) with the sync detour, and needs the GameTime counter (so it also
  // switches the reseeding hooks on, which find the counter).
  SyncMode sync = SyncMode::Off;
  std::string sync_address = "127.0.0.1";  // join: host to connect to
  std::uint16_t sync_port = 27150;         // host: listen port, join: remote port
  // sync_intercept=1 (host and join): intercept the player's commands, as loopback always
  // does. Only the speed command can be sent yet (no codec in the bridge), anything else the
  // player does is suppressed and reported. Off: commands run at once, the session only ticks.
  bool sync_intercept = false;
  std::uint32_t sync_steps_per_tick = 1;  // game updates per tick at 1x (to calibrate)
  std::uint32_t sync_input_delay = 2;     // ticks between a command and its execution
  // lua_bridge=1: EXPERIMENTAL. Enables the C++ <-> Lua command bridge over os.getenv IPC
  // (staging outbound ApiCmd from mod/mf3_bridge and replaying remote ApiCmd via mod/mf3_codec).
  bool lua_bridge = false;
  // resync_provider=1: EXPERIMENTAL. Enables ISaveProvider + B1 host reload over shared
  // os.getenv IPC ("resync." route).
  bool resync_provider = false;
  // autosave=1: EXPERIMENTAL (docs/AUTOSAVE_DESIGN.md P1). With sync=host|join, sync_intercept=1
  // and resync_provider=1 (it saves through the same GUI driver): the game's autosave is held back
  // and replaced by a save that every peer writes at the same tick (files mf3_autosave_1/2).
  // Switch it on for BOTH peers. Off: autosave (and every other save) runs locally, as before.
  bool autosave = false;
  // autosave_interval_min=N (1..240): the interval of the game's autosave timer as the player
  // set it (the setting is not read); orders closer than half of it to the previous one are
  // skipped.
  std::uint32_t autosave_interval_min = 10;
  // resync_debug=1: DEBUG. Lets the IPC command `resync.force_desync` (and the Lua helper
  // `force_desync`) arm a one-shot wrong sum to provoke a desync. Without it the command is
  // refused (`ERR:debug_disabled`), so a script of any mod cannot break a session. Needs
  // resync_provider=1 to be of any use; it switches nothing on by itself.
  bool resync_debug = false;
  // probe_alloc=1: PROBE, observes only (docs/testing/probes_alloc_gametime.md). Registers an
  // IPC route "probe." on os.getenv that answers with long strings, and runs the game's own
  // getenv wrapper on long variables, to find out whether the game's std::string blocks are
  // blocks of the process heap (what the HeapAlloc replies of os_hooks.cpp assume).
  bool probe_alloc = false;
  // probe_gametime=1: PROBE, observes only. Logs how often CGameTime::GameTimeChanged runs, on
  // which threads, and the counter read inside it against the one read in the script update.
  bool probe_gametime = false;

  [[nodiscard]] bool any() const noexcept {
    return log_commands || log_scripts || reseed || sync != SyncMode::Off || lua_bridge ||
           resync_provider || autosave || probe_alloc || probe_gametime;
  }
};

// All switches off for a text longer than kMaxConfigBytes.
[[nodiscard]] BridgeConfig parse_config(std::string_view text) noexcept;

}  // namespace mf3::bridge
