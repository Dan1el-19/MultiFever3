#pragma once

// The gate between the game's command entry points and the network. A hook calls
// `on_add` (or `intercept` for another entry point) on the game thread and gets a
// verdict: let the game execute the command (not ours to sync), or suppress it
// because it is now on its way to the host and will execute from a TICK_BUNDLE on
// every peer, the originator included.
//
// Fail-closed: while the gate intercepts, a player command that cannot be encoded
// is suppressed and reported, never executed locally (that would desync).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>

#include "mf3/bridge/command_capture.hpp"
#include "mf3/sync/ports.hpp"
#include "mf3/sync/sim_control.hpp"

namespace mf3::sync {

enum class GateMode : std::uint8_t {
  Passthrough = 0,  // no session: every command executes as in single player
  Intercept = 1,    // session: player commands are suppressed and queued
};

enum class Verdict : std::uint8_t { PassToGame, Suppress };

// What the gate does with the game's own saves (type 13).
enum class SaveHandling : std::uint8_t {
  Local = 0,   // always executes locally, nothing is synchronised (P0)
  Synced = 1,  // the game's autosave (isAutosave=1) is held back and goes to the autosave
               // controller; manual saves, map saves and unreadable flags stay local (P1)
};

// What the session thread takes from the gate.
struct OutboundCommand {
  EncodedCommand command;
};
struct OutboundSpeed {
  SimTarget target;
  std::uint64_t local_token = 0;
};
struct OutboundSave {
  bool is_auto = true;
  std::uint64_t local_token = 0;
};
using Outbound = std::variant<OutboundCommand, OutboundSpeed, OutboundSave>;

enum class DropReason : std::uint8_t {
  EncodeFailed,      // encoder returned an error (unsupported type, codec limit, ...)
  UnknownType,       // the command type could not be read
  UnsupportedSpeed,  // GameSetSpeed value without a protocol mapping
  QueueFull,         // the session thread does not keep up
  Blocked,           // a type the session must not let through (D-162)
  Exception,         // exception in the encoder (suppressed, fail-closed)
};

struct GateDrop {
  DropReason reason = DropReason::EncodeFailed;
  std::uint8_t type = mf3::bridge::kUnknownType;
  EntryPoint entry = EntryPoint::CommandListAdd;
  mf3::core::Errc error = mf3::core::Errc::BadValue;  // for EncodeFailed
};

struct GateStats {
  std::uint64_t passed_passthrough = 0;
  std::uint64_t passed_simulation = 0;  // engine / script commands, not synchronised
  std::uint64_t passed_replay = 0;      // our own replay going through the hook again
  std::uint64_t passed_local = 0;       // saving the game: local, not synchronised
  std::uint64_t intercepted_saves = 0;  // autosaves handed to the autosave controller
  std::uint64_t intercepted = 0;
  std::uint64_t dropped = 0;
};

// Marks the current thread as replaying a command from a bundle: the gate lets
// anything the replay sends through the hook pass (nesting allowed). Needed when
// the replay reaches CommandList::Add synchronously (sendCommand in the GUI state).
class ReplayScope {
 public:
  ReplayScope() noexcept;
  ~ReplayScope();
  ReplayScope(const ReplayScope&) = delete;
  ReplayScope& operator=(const ReplayScope&) = delete;
  ReplayScope(ReplayScope&&) = delete;
  ReplayScope& operator=(ReplayScope&&) = delete;
  [[nodiscard]] static bool active() noexcept;
};

class CommandGate {
 public:
  static constexpr std::size_t kMaxEvents = 64;

  // `classifier` may be null: then every command counts as player input.
  CommandGate(ICommandEncoder& encoder, IOriginClassifier* classifier,
              std::size_t queue_capacity = 256);

  void set_mode(GateMode mode) noexcept { mode_.store(mode, std::memory_order_release); }
  [[nodiscard]] GateMode mode() const noexcept { return mode_.load(std::memory_order_acquire); }
  void set_save_handling(SaveHandling handling) noexcept {
    save_handling_.store(handling, std::memory_order_release);
  }
  [[nodiscard]] SaveHandling save_handling() const noexcept {
    return save_handling_.load(std::memory_order_acquire);
  }

  // While set, GamePerformSimulationSteps (type 57) is suppressed in every mode, replays
  // included: it adds updates to the game's pending debug steps outside the per-tick budget
  // (D-162, docs/re_notes/tick_step_40444.md §4.1). Default off.
  void set_block_simulation_steps(bool block) noexcept {
    block_simulation_steps_.store(block, std::memory_order_release);
  }
  [[nodiscard]] bool blocks_simulation_steps() const noexcept {
    return block_simulation_steps_.load(std::memory_order_acquire);
  }

  // Hook on CommandList::Add. Never throws.
  [[nodiscard]] Verdict on_add(const mf3::bridge::AddCall& call, mf3::bridge::ReadFn read) noexcept;

  // Same decision for another entry point, with the command type already known.
  [[nodiscard]] Verdict intercept(EntryPoint entry, const mf3::bridge::AddCall& call,
                                  std::uint8_t type) noexcept;

  // Session thread: everything queued so far, oldest first.
  [[nodiscard]] std::vector<Outbound> drain();
  [[nodiscard]] std::vector<GateDrop> take_drops();
  [[nodiscard]] GateStats stats() const;

 private:
  [[nodiscard]] Verdict decide(EntryPoint entry, const mf3::bridge::AddCall& call,
                               std::uint8_t type,
                               std::optional<mf3::bridge::GameSaveFlags> save_flags) noexcept;
  [[nodiscard]] Verdict decide_save(const mf3::bridge::AddCall& call,
                                    std::optional<mf3::bridge::GameSaveFlags> flags);
  void record_drop(const GateDrop& drop) noexcept;
  [[nodiscard]] bool push(Outbound&& item) noexcept;

  ICommandEncoder& encoder_;
  IOriginClassifier* classifier_;
  std::size_t capacity_;
  std::atomic<GateMode> mode_{GateMode::Passthrough};
  std::atomic<SaveHandling> save_handling_{SaveHandling::Local};
  std::atomic<bool> block_simulation_steps_{false};

  mutable std::mutex mutex_;
  std::vector<Outbound> queue_;
  std::vector<GateDrop> drops_;
  GateStats stats_;
};

}  // namespace mf3::sync
