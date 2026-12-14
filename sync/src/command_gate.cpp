#include "mf3/sync/command_gate.hpp"

#include <new>
#include <utility>

namespace mf3::sync {

namespace {
thread_local unsigned g_replay_depth = 0;
}  // namespace

ReplayScope::ReplayScope() noexcept { ++g_replay_depth; }
ReplayScope::~ReplayScope() { --g_replay_depth; }
bool ReplayScope::active() noexcept { return g_replay_depth != 0; }

CommandGate::CommandGate(ICommandEncoder& encoder, IOriginClassifier* classifier,
                         std::size_t queue_capacity)
    : encoder_(encoder), classifier_(classifier), capacity_(queue_capacity) {}

Verdict CommandGate::on_add(const mf3::bridge::AddCall& call, mf3::bridge::ReadFn read) noexcept {
  if (mode() == GateMode::Passthrough || ReplayScope::active()) {
    return decide(EntryPoint::CommandListAdd, call, mf3::bridge::kUnknownType, std::nullopt);
  }
  const std::uint8_t type = mf3::bridge::read_command_type(call.command, read);
  std::optional<mf3::bridge::GameSaveFlags> flags;
  if (type == mf3::bridge::kGameSaveType && save_handling() == SaveHandling::Synced) {
    flags = mf3::bridge::read_game_save_flags(call.command, read);
  }
  bool local_event = false;
  if (type == mf3::bridge::kScriptingSendEventType) {
    try {
      const auto names = mf3::bridge::read_script_event_names(call.command, read);
      local_event = names && mf3::bridge::is_local_script_event(names->id);
    } catch (...) {
      local_event = false;  // unreadable: treated as player input (fail closed)
    }
  }
  return decide(EntryPoint::CommandListAdd, call, type, flags, local_event);
}

Verdict CommandGate::intercept(EntryPoint entry, const mf3::bridge::AddCall& call,
                               std::uint8_t type) noexcept {
  return decide(entry, call, type, std::nullopt);
}

bool CommandGate::take_game_autosave() noexcept {
  if (mode() != GateMode::Intercept || save_handling() != SaveHandling::Synced ||
      ReplayScope::active()) {
    return false;
  }
  // Taken even when the queue is full: the game's own autosave would be a local, unsynchronised
  // save whose completion shares the saving flag with app.saveGame (D-104, D-160).
  if (push(OutboundSave{.is_auto = true, .local_token = 0})) {
    const std::lock_guard lock(mutex_);
    ++stats_.game_autosaves_taken;
  } else {
    record_drop(GateDrop{.reason = DropReason::QueueFull,
                         .type = mf3::bridge::kGameSaveType,
                         .entry = EntryPoint::CommandListAdd});
  }
  return true;
}

Verdict CommandGate::decide_save(const mf3::bridge::AddCall& call,
                                 std::optional<mf3::bridge::GameSaveFlags> flags) {
  // Held back only the game's own timer autosave. Anything else (manual save, map save, flags
  // we cannot read, a full queue, an encoder that cannot defer) runs locally: a save does not
  // change the simulation, so failing open is the safe side here, unlike for other commands.
  const bool synced =
      save_handling() == SaveHandling::Synced && flags && flags->autosave && !flags->mapsave;
  if (synced) {
    {
      const std::lock_guard lock(mutex_);
      if (queue_.size() >= capacity_) {
        ++stats_.passed_local;
        return Verdict::PassToGame;
      }
    }
    auto encoded = encoder_.encode(call, mf3::bridge::kGameSaveType);
    if (encoded) {
      if (const auto* save = std::get_if<EncodedSave>(&*encoded)) {
        if (push(OutboundSave{.is_auto = true, .local_token = save->local_token})) {
          const std::lock_guard lock(mutex_);
          ++stats_.intercepted_saves;
          return Verdict::Suppress;
        }
        // The encoder already took the command: it cannot run locally any more.
        record_drop(GateDrop{.reason = DropReason::QueueFull,
                             .type = mf3::bridge::kGameSaveType,
                             .entry = EntryPoint::CommandListAdd});
        return Verdict::Suppress;
      }
    }
  }
  const std::lock_guard lock(mutex_);
  ++stats_.passed_local;
  return Verdict::PassToGame;
}

Verdict CommandGate::decide(EntryPoint entry, const mf3::bridge::AddCall& call, std::uint8_t type,
                            std::optional<mf3::bridge::GameSaveFlags> save_flags,
                            bool local_event) noexcept {
  try {
    if (mode() == GateMode::Passthrough) {
      const std::lock_guard lock(mutex_);
      ++stats_.passed_passthrough;
      return Verdict::PassToGame;
    }
    if (ReplayScope::active()) {
      const std::lock_guard lock(mutex_);
      ++stats_.passed_replay;
      return Verdict::PassToGame;
    }
    if (classifier_ != nullptr && classifier_->classify(entry, call) == Origin::Simulation) {
      const std::lock_guard lock(mutex_);
      ++stats_.passed_simulation;
      return Verdict::PassToGame;
    }

    if (type == mf3::bridge::kGameSaveType) {
      return decide_save(call, save_flags);
    }
    if (local_event) {
      // A script event that each game raises and consumes in its own interface (D-167): it
      // runs on this instance only, as it does in a single-player game, and is not sent.
      const std::lock_guard lock(mutex_);
      ++stats_.passed_local_event;
      return Verdict::PassToGame;
    }

    GateDrop drop{.type = type, .entry = entry};
    if (type == mf3::bridge::kUnknownType) {
      drop.reason = DropReason::UnknownType;
      record_drop(drop);
      return Verdict::Suppress;
    }
    auto encoded = encoder_.encode(call, type);
    if (!encoded) {
      drop.reason = DropReason::EncodeFailed;
      drop.error = encoded.error();
      record_drop(drop);
      return Verdict::Suppress;
    }
    Outbound item;
    if (auto* cmd = std::get_if<EncodedCommand>(&*encoded)) {
      item = OutboundCommand{.command = std::move(*cmd)};
    } else {
      const auto& speed = std::get<EncodedSpeed>(*encoded);
      const auto target = sim_target_from_speedup(speed.speedup);
      if (!target) {
        drop.reason = DropReason::UnsupportedSpeed;
        drop.speedup = speed.speedup;
        record_drop(drop);
        return Verdict::Suppress;
      }
      item = OutboundSpeed{.target = *target, .local_token = speed.local_token};
    }
    if (!push(std::move(item))) {
      drop.reason = DropReason::QueueFull;
      record_drop(drop);
    }
    return Verdict::Suppress;
  } catch (...) {
    // Cannot be sure the command was handled: suppress, never execute locally.
    record_drop(GateDrop{.reason = DropReason::Exception, .type = type, .entry = entry});
    return Verdict::Suppress;
  }
}

bool CommandGate::push(Outbound&& item) noexcept {
  const std::lock_guard lock(mutex_);
  if (queue_.size() >= capacity_) {
    return false;
  }
  queue_.push_back(std::move(item));
  ++stats_.intercepted;
  return true;
}

void CommandGate::record_drop(const GateDrop& drop) noexcept {
  try {
    const std::lock_guard lock(mutex_);
    ++stats_.dropped;
    for (GateDrop& pending : drops_) {
      if (pending.same_kind(drop)) {
        pending.repeats += drop.repeats;
        return;
      }
    }
    if (drops_.size() < kMaxEvents) {
      drops_.push_back(drop);
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch): out of memory, the counter is enough
  }
}

std::vector<Outbound> CommandGate::drain() {
  const std::lock_guard lock(mutex_);
  return std::exchange(queue_, {});
}

std::vector<GateDrop> CommandGate::take_drops() {
  const std::lock_guard lock(mutex_);
  return std::exchange(drops_, {});
}

GateStats CommandGate::stats() const {
  const std::lock_guard lock(mutex_);
  return stats_;
}

}  // namespace mf3::sync
