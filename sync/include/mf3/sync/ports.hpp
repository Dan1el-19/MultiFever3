#pragma once

// Interfaces between the portable sync code and the game side. Implementations
// that touch the game (Lua codec, stepping, state sums) live in game_bridge/ and
// mod/; tests use fakes. None of these is verified against the game yet (docs/SYNC_DESIGN.md §8).

#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include "mf3/bridge/command_capture.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::sync {

// Where a command entered the game.
enum class EntryPoint : std::uint8_t {
  CommandListAdd = 0,  // native hook on CommandList::Add (player tools, GUI sendCommand)
  ScriptEvent = 1,  // GUI -> simulation script event (second entry point, docs/SYNC_DESIGN.md §4)
};

// Player input must be synchronised; commands produced by the simulation itself
// (engine scripts, update/handleEvent) run identically on every peer and must not
// travel over the network.
enum class Origin : std::uint8_t { Player = 0, Simulation = 1 };

// Decides the origin of an Add call (by thread, by caller, ...). Called on the game
// thread inside the hook.
class IOriginClassifier {
 public:
  virtual ~IOriginClassifier() = default;
  [[nodiscard]] virtual Origin classify(EntryPoint entry,
                                        const mf3::bridge::AddCall& call) noexcept = 0;
};

// A command ready for CMD_SUBMIT.
struct EncodedCommand {
  mf3::core::CmdKind kind = mf3::core::CmdKind::ApiCmd;
  mf3::core::Bytes data;
  std::optional<mf3::core::BBoxQ8> bbox;
  // Opaque to mf3: handed back to the executor when the command runs on the peer
  // that originated it (completion callbacks, UI progress).
  std::uint64_t local_token = 0;
};

// GameSetSpeed: goes over SIM_CONTROL_REQ, not CMD_SUBMIT.
struct EncodedSpeed {
  std::int64_t speedup = 0;
  std::uint64_t local_token = 0;
};

// The game's own autosave (GameSave, isAutosave=1), deferred in the store under `local_token`.
// Goes to the autosave controller, not to CMD_SUBMIT (docs/AUTOSAVE_DESIGN.md P1).
struct EncodedSave {
  std::uint64_t local_token = 0;
};

using Encoded = std::variant<EncodedCommand, EncodedSpeed, EncodedSave>;

// Serialises a captured command. Runs on the game thread inside the hook, because
// the `Command&` is valid only for the duration of the call. Lua codec
// (mod/mf3_codec) for simple types; WorldBuildProposal goes through its own path
// behind the same interface (docs/CMD_CODEC.md §1).
class ICommandEncoder {
 public:
  virtual ~ICommandEncoder() = default;
  // May throw (allocation, Lua): the gate catches, suppresses the command and reports it.
  [[nodiscard]] virtual mf3::core::Result<Encoded> encode(const mf3::bridge::AddCall& call,
                                                          std::uint8_t type) = 0;
};

struct ExecContext {
  mf3::core::Tick tick = 0;
  bool local = false;  // originated by this peer
  std::uint64_t local_token = 0;
};

// Executes a command from a TICK_BUNDLE on the game side (decode + api.cmd replay).
class ICommandExecutor {
 public:
  virtual ~ICommandExecutor() = default;
  [[nodiscard]] virtual mf3::core::Result<void> execute(const mf3::core::BundleCmd& cmd,
                                                        const ExecContext& ctx) = 0;
};

// The game clock under mf3's control.
class IGameControl {
 public:
  virtual ~IGameControl() = default;
  // The game must not simulate on its own from now on.
  virtual void freeze() = 0;
  // Lets the game run exactly `steps` updates, then freezes it again. steps > 0.
  [[nodiscard]] virtual mf3::core::Result<void> begin_steps(std::uint64_t steps) = 0;
  // Same, for the lockstep tick `tick` (the driver calls this one). A game that steps per tick
  // (D-161) needs the tick to keep the replays of later ticks out of its updates.
  [[nodiscard]] virtual mf3::core::Result<void> begin_steps_at(mf3::core::Tick /*tick*/,
                                                               std::uint64_t steps) {
    return begin_steps(steps);
  }
  [[nodiscard]] virtual bool steps_finished() const = 0;
  // True when a tick without steps (a paused session) must still be handed to the game with
  // begin_steps_at(tick, 0) and waited for: a game stepped per tick runs one pause step per such
  // tick (D-161). False (default): a tick without steps finishes at once.
  [[nodiscard]] virtual bool steps_idle_ticks() const { return false; }
  // Shows the session's pause and speed in the game UI.
  virtual void show_sim_state(bool paused, std::uint8_t speed) = 0;
  // Same, tagged with the bundle's lockstep tick so a bridge can schedule replay on that tick.
  virtual void show_sim_state_at(mf3::core::Tick /*tick*/, bool paused, std::uint8_t speed) {
    show_sim_state(paused, speed);
  }
};

// Sum lanes (sum_id in STATE_SUM). Ids below 0x100 are for the sampler;
// kLaneExecDigest belongs to the driver. 1..3 keep the meaning from docs/PROTOCOL.md §3.3.
inline constexpr std::uint16_t kLaneFinance = 1;
inline constexpr std::uint16_t kLaneEntities = 2;
inline constexpr std::uint16_t kLaneSimTick = 3;
inline constexpr std::uint16_t kLaneVehicles = 4;
inline constexpr std::uint16_t kLaneLines = 5;
inline constexpr std::uint16_t kLaneConstruction = 6;
inline constexpr std::uint16_t kLaneLua = 7;
// World lanes read by the Lua side while the game is paused and settled (world_sums.hpp, D-112).
// kLaneFinance carries the balances of all accounts when world sums are on. A lane the peer could
// not sample carries mf3::core::kSumUnsampled and is skipped by the desync detector.
inline constexpr std::uint16_t kLaneRoadEdges = 8;
inline constexpr std::uint16_t kLaneRoadNodes = 9;
inline constexpr std::uint16_t kLaneExecDigest = 0x100;

[[nodiscard]] constexpr const char* lane_name(std::uint16_t id) noexcept {
  switch (id) {
    case kLaneFinance:
      return "finance";
    case kLaneEntities:
      return "entities";
    case kLaneSimTick:
      return "sim_tick";
    case kLaneVehicles:
      return "vehicles";
    case kLaneLines:
      return "lines";
    case kLaneConstruction:
      return "construction";
    case kLaneLua:
      return "lua";
    case kLaneRoadEdges:
      return "road_edges";
    case kLaneRoadNodes:
      return "road_nodes";
    case kLaneExecDigest:
      return "exec_digest";
    default:
      return "unknown";
  }
}

// Cheap per-subsystem sums of the game state after a tick.
class IStateSampler {
 public:
  virtual ~IStateSampler() = default;
  [[nodiscard]] virtual std::vector<mf3::core::SumEntry> sample(mf3::core::Tick tick) = 0;
};

}  // namespace mf3::sync
