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
    return intercept(EntryPoint::CommandListAdd, call, mf3::bridge::kUnknownType);
  }
  return intercept(EntryPoint::CommandListAdd, call,
                   mf3::bridge::read_command_type(call.command, read));
}

Verdict CommandGate::intercept(EntryPoint entry, const mf3::bridge::AddCall& call,
                               std::uint8_t type) noexcept {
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
      const std::lock_guard lock(mutex_);
      ++stats_.passed_local;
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
