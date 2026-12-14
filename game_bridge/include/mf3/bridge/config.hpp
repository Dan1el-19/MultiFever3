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
  // The session comes from the main-menu lobby (D-127): the lobby (NetMenuLobby, `lobby.*` routes)
  // runs the handshake, the mod check and the start barrier in the menu, and the runtime takes the
  // started session over once the world runs (as host or join). A world loaded without a started
  // lobby session stays single player.
  Menu = 4,
};

// How an outbound staged ApiCmd (mod/mf3_bridge, `cmd.stage`) is matched with the
// CommandList::Add call that consumes it (docs/SYNC_DESIGN.md §11).
enum class StageMatch : std::uint8_t {
  // The stage and the Add call must come from the same thread (the default, the behaviour
  // of PR 24..33). A stage made on another thread is never found.
  Thread = 0,
  // Thread first; when the calling thread has no stage of the expected type, the newest
  // stage of that type from ANY thread that is younger than `stage_ttl_ms` is used (the
  // payload is single-use either way). For the case that the GUI event that stages
  // WorldBuildProposal (type 52) and the Add call are on different threads [HIPOTEZA].
  Latest = 1,
};

struct BridgeConfig {
  bool log_commands = false;  // log_commands=1: hook CommandList::Add, write commands.log
  bool log_scripts = false;   // log_scripts=1: hook the script update, log threads and scripts
  bool reseed = false;        // reseed=1: EXPERIMENTAL, writes the Lua random generators

  // sync=loopback|host|join|menu: EXPERIMENTAL. Replaces the Add logger (log_commands is not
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
  // Handshake digests (host and join; docs/MOD_SET.md, docs/PROTOCOL.md section 6).
  // sync_verify=0 switches the check off (all three digests zero on both sides; for tests
  // only). Anything else, the key missing included, keeps it ON: a session starts only when
  // hooks, mods and save agree.
  bool sync_verify = true;
  // sync_save=<full path of the .sav both players loaded>: hashed (SHA-256, streamed) for
  // save_sha256. The running game does not tell which file it loaded (not established), so
  // without it the save is NOT verified (digest zero on both sides).
  std::string sync_save;
  // sync_mods=installed|none|<id>,<id>,...: what the mod set covers. The ACTIVE list of the
  // loaded save cannot be read from the running game yet (N1). Default (installed): every
  // installed mod sorted by id; a list: exactly those ids, in this load order. Auto-activate
  // DLC always count.
  std::string sync_mods;
  // lua_bridge=1: EXPERIMENTAL. Enables the C++ <-> Lua command bridge over os.getenv IPC
  // (staging outbound ApiCmd from mod/mf3_bridge and replaying remote ApiCmd via mod/mf3_codec).
  bool lua_bridge = false;
  // stage_match=thread|latest (anything else: thread). See StageMatch. Only matters with
  // lua_bridge=1. stage_ttl_ms=<1..600000>: age limit of a stage that is taken from another
  // thread in `latest` mode (default 30000; a stage made on the calling thread never expires,
  // because a preview can be held under the cursor for a long time).
  StageMatch stage_match = StageMatch::Thread;
  std::uint32_t stage_ttl_ms = 30'000;
  // build_preview_refuse=1: EXPERIMENTAL (docs/DECISIONS.md D-94). The Lua side (mf3_build_capture)
  // answers the game's `builder.proposalCreate` event with { errorMessages = ... } while a session
  // intercepts commands and the build shape cannot be encoded (or a resync is running), so the
  // tool shows the reason before the click. Needs lua_bridge=1; it switches nothing on by itself.
  // Whether the game heeds that answer is a [HIPOTEZA] (MPFever does the same).
  bool build_preview_refuse = false;
  // build_wire=1: EXPERIMENTAL (docs/DECISIONS.md D-113). Type 52 is captured by a complete
  // reflective dump (cached member lists) and sent as a binary value tree with a session string
  // dictionary instead of the hand-written schema. The Lua side asks for it through
  // `cmd.build_wire`; the receiving side decodes both formats without the switch. Needs
  // lua_bridge=1; it switches nothing on by itself.
  bool build_wire = false;
  // build_costs=1: EXPERIMENTAL (docs/DECISIONS.md D-123). In tree mode the builder's cost travels
  // with type 52; a replaying game that charged a different amount books the difference on the
  // local player's account (journal command inside the replay scope), so that demolition refunds
  // and town-building costs do not make the balances of the peers drift apart. Off: the costs are
  // only compared and logged. Needs lua_bridge=1 and build_wire=1 on the builder's side; switch it
  // on for BOTH peers. The booking command is unverified on build 40444.
  bool build_costs = false;
  // build_native_forms=1: EXPERIMENTAL (docs/DECISIONS.md D-166, default off). Switches demolition
  // replay to the engine's exact removal forms (`createProposalRemove` /
  // `makeSegmentsRemoveProposal`), builds `removedNodes` directly in `native_from_simple`, and
  // enables `errorState.infos` checking in `mf3_auto_agent` dry runs and `codec.describe_result`.
  // Does not affect `config.any()`.
  bool build_native_forms = false;
  // world_sums=1: EXPERIMENTAL (D-112). The Lua side reads the balances of the accounts and the
  // edges and nodes of the road and rail network while the game is paused and settled, and the
  // session compares them as STATE_SUM lanes finance, road_edges and road_nodes (the host finds a
  // build or a balance that differs between the peers). Needs lua_bridge=1 and a session
  // (sync=host|join). Switch it on for BOTH peers: a lane present on one peer only is a desync.
  // At every sum tick at which the game is not paused and settled the lanes are skipped, so the
  // check is blind while the game runs (the game is not stepped per tick yet).
  bool world_sums = false;
  // world_sums_guard=1: EXPERIMENTAL (D-157), meaningful only with world_sums=1. Each peer also
  // reports its simulation update count at the sampled state (STATE_SUM lane world_clock, 10);
  // when the two counts differ the host skips the finance, road_edges and road_nodes lanes for
  // that tick, because the game is not stepped per tick and two paused peers then show different
  // moments of the simulation (a running town or economy changes these values every update).
  // Off: every sampled world lane is compared. Switch it on for BOTH peers: lane 10 present on
  // one peer only is a desync. With the guard on, a real difference is found only at a pause
  // that both peers reach at the same update count.
  bool world_sums_guard = false;
  // cmd_timing=1: measurement only (D-159). The session logs every executed command of a bundle
  // and every successful Lua replay with its (client, seq, tick), and the sender's wait from the
  // submission to the execution, for the v1 acceptance report (tools/mf3_v1_report.py). Set by
  // tools/mf3_auto.ps1 for the measurement scenarios. Changes no behaviour. Default off.
  bool cmd_timing = false;
  // auto_jobs=1: test automation only (docs/testing/BUILD_SUITE.md, D-122). Opens the mailbox
  // between the `--script` state (test driver) and the GUI state (build agent of mf3_bridge):
  // the agent executes the builds that the driver asks for. Needs lua_bridge=1; it is set by
  // tools/mf3_auto.ps1 for the scenarios that build, never by a player.
  bool auto_jobs = false;
  // unpause_to_start=1: EXPERIMENTAL (D-165). A world saved paused never opens the start gate
  // (the game's counter is learned while the game runs), so a lobby or `sync=host|join` start
  // waited until the player set 1x. With this switch the runtime asks the game for one
  // GameSetSpeed(1) after the world has waited for several seconds with a live GUI state; the
  // session start then sets the speed for all peers as before. Needs lua_bridge=1; default off.
  bool unpause_to_start = false;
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
  // autosave_tag=NAME (D-93): files mf3_autosave_NAME_1/2 instead of mf3_autosave_1/2. Needed
  // only when two instances share one save folder (two games on one PC): without it they write
  // the same files and the game fails the save. ASCII letters, digits, '_' or '-', at most 16;
  // anything else is ignored (no tag). tools/mf3_dev.ps1 and mf3_auto set it per instance.
  std::string autosave_tag;
  // autosave_release_game_save=1 (D-104): after a synchronised save, let the game's own held
  // GameSave command run instead of dropping it. EXPERIMENTAL and known to crash the host: the
  // game asserts `IsCurrentlySaving()` in its autosave completion ([GRA] 2026-12-07). Default off:
  // the command is dropped and the host's own timer orders the saves.
  bool autosave_release_game_save = false;
  // game_autosave_hook=1 (D-160): with autosave=1, an inline hook on the entry of the game's
  // UI::CGameUI::AutoSave stops the game's own autosave before it starts (no "Autosave..."
  // dialog, no saving flag, no GameSave command) while saves are synchronised, and hands the
  // request to the autosave controller. Resolved at run time, fail-closed: no session when it
  // cannot be resolved. Part of the handshake's hook set, so both peers need the same value.
  // Default off.
  bool game_autosave_hook = false;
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
  // Experimental determinism hooks (PROGRESS.md section 6, all off by default):
  // - det_script_pool=1: forces GameScriptSystem Pool to 1 worker so scripts run inline.
  // - det_sim_step=1: hooks GameSim::Step / GetSpeed + StartGameSim / StopGameSim for per-step
  //   CGameTime counter reads and deterministic world lifecycle boundaries.
  // - det_free_id_sort=1: sorts each batch range inserted into m_freeIds in EndModification.
  // - det_getlocaltime=1: redirects api.util.getLocalTime (plus _localtime64 -> _gmtime64) on the
  //   simulation thread to deterministic game time.
  bool det_script_pool = false;
  bool det_sim_step = false;
  bool det_free_id_sort = false;
  bool det_getlocaltime = false;
  // menu_tile=1: EXPERIMENTAL (D-102, docs/research/menu_tile.md). Hooks Lua 5.2 `lua_load`
  // and prefixes `gui/menu/main_menu.tl` with a one-line loader for `mf3_menu_1::/mf3_menu.lua`.
  // Default off.
  bool menu_tile = false;
  // probe_menu=1: PROBE, observes only (probes M3/M4 of docs/research/menu_tile.md §7).
  // Standalone (menu_tile=0): logs lua_load chunk names, states, thread ids and timings without
  // modifying any chunk (probe M3). Combined with menu_tile=1: injects a log-only one-line M4
  // probe prefix that reports menu globals/IPC/require visibility without installing the tile.
  bool probe_menu = false;

  [[nodiscard]] bool any() const noexcept {
    return log_commands || log_scripts || reseed || sync != SyncMode::Off || lua_bridge ||
           resync_provider || autosave || world_sums || auto_jobs || unpause_to_start ||
           probe_alloc || probe_gametime || det_script_pool || det_sim_step || det_free_id_sort ||
           det_getlocaltime || menu_tile || probe_menu;
  }
};

// True for an `autosave_tag` value: ASCII letters, digits, '_' or '-', 1 to 16 characters (it
// becomes a part of a save file name).
[[nodiscard]] bool is_valid_autosave_tag(std::string_view tag) noexcept;

// All switches off for a text longer than kMaxConfigBytes.
[[nodiscard]] BridgeConfig parse_config(std::string_view text) noexcept;

}  // namespace mf3::bridge
