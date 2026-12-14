#include "mf3/bridge/sync_ports.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <utility>

#include "mf3/bridge/lua_bridge.hpp"

namespace mf3::bridge {
namespace {

void put_u64(mf3::core::Bytes& out, std::uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8U * i)));
}

}  // namespace

mf3::sync::Origin UiThreadClassifier::classify(mf3::sync::EntryPoint /*entry*/,
                                               const AddCall& /*call*/) noexcept {
  const std::uint32_t ui = ui_.load(std::memory_order_acquire);
  if (ui == 0 || current_() == ui) return mf3::sync::Origin::Player;
  other_.fetch_add(1, std::memory_order_relaxed);
  return mf3::sync::Origin::Simulation;
}

mf3::core::Result<mf3::sync::Encoded> NativeCommandEncoder::encode(const AddCall& call,
                                                                   std::uint8_t type) {
  using mf3::core::Errc;
  if (type == kGameSaveType) {
    // Only reached for the game's timer autosave in SaveHandling::Synced: defer the command
    // (the autosave controller decides what becomes of it, docs/AUTOSAVE_DESIGN.md P1).
    const auto token = store_.take(call);
    if (!token) return mf3::core::fail(token.error());
    return mf3::sync::Encoded{mf3::sync::EncodedSave{.local_token = *token}};
  }
  if (mode_ == EncoderMode::Strict) {
    if (type == kGameSetSpeedType) {
      // The command data is behind the first pointer of the Command; speedup is its first int.
      std::uint64_t data = 0;
      std::int32_t speedup = 0;
      if (!read_(call.command, &data, sizeof data) || data == 0 ||
          !read_(data, &speedup, sizeof speedup)) {
        return mf3::core::fail(Errc::BadValue);
      }
      // The original command is dropped with its arguments (a few hundred bytes); the speed
      // goes over SIM_CONTROL_REQ and every peer shows it from the bundle.
      return mf3::sync::Encoded{mf3::sync::EncodedSpeed{.speedup = speedup, .local_token = 0}};
    }
    if (bridge_ == nullptr) {
      return mf3::core::fail(Errc::BadValue);
    }
    const std::uint32_t tid = current_thread_ != nullptr ? current_thread_() : 0U;
    auto staged = bridge_->take_staged_cmd(tid, type);
    if (!staged) {
      // Nothing staged: the Lua side did not see this command (made by a factory or sent
      // through a sendCommand that mf3_ui_wrap does not wrap) or could not encode it, which it
      // logs itself (D-167).
      note_refusal(call, type);
      return mf3::core::fail(Errc::NotFound);
    }
    const auto token = store_.take(call);
    if (!token) return mf3::core::fail(token.error());
    mf3::sync::EncodedCommand command;
    command.kind = mf3::core::CmdKind::ApiCmd;
    command.data = std::move(*staged);
    command.local_token = *token;
    return mf3::sync::Encoded{std::move(command)};
  }
  if (bridge_ != nullptr) {
    const std::uint32_t tid = current_thread_ != nullptr ? current_thread_() : 0U;
    if (auto staged = bridge_->take_staged_cmd(tid, type)) {
      const auto token = store_.take(call);
      if (!token) return mf3::core::fail(token.error());
      mf3::sync::EncodedCommand command;
      command.kind = mf3::core::CmdKind::ApiCmd;
      command.data = std::move(*staged);
      command.local_token = *token;
      return mf3::sync::Encoded{std::move(command)};
    }
  }
  const auto token = store_.take(call);
  if (!token) return mf3::core::fail(token.error());
  mf3::sync::EncodedCommand command;
  command.kind = mf3::core::CmdKind::NativeCmd;
  command.data.push_back(type);
  put_u64(command.data, *token);
  command.local_token = *token;
  return mf3::sync::Encoded{std::move(command)};
}

namespace {

// Printable ASCII only, quotes escaped: the names come from game memory and go into one log line.
std::string quoted(std::string_view text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c >= 0x20 && c < 0x7F) {
      out += c;
    } else {
      out += '?';
    }
  }
  out += '"';
  return out;
}

}  // namespace

void NativeCommandEncoder::note_refusal(const AddCall& call, std::uint8_t type) {
  if (type != kScriptingSendEventType) return;
  std::string note = "event";
  if (const auto names = read_script_event_names(call.command, read_)) {
    note += " file=" + quoted(names->file) + " id=" + quoted(names->id) +
            " name=" + quoted(names->name);
  } else {
    note += " unreadable";
  }
  const std::lock_guard lock(notes_mutex_);
  if (notes_.size() == kMaxRefusalNotes) notes_.pop_front();
  notes_.emplace_back(type, std::move(note));
}

std::optional<std::string> NativeCommandEncoder::take_refusal_note(std::uint8_t type) {
  const std::lock_guard lock(notes_mutex_);
  for (auto it = notes_.begin(); it != notes_.end(); ++it) {
    if (it->first == type) {
      std::string note = std::move(it->second);
      notes_.erase(it);
      return note;
    }
  }
  return std::nullopt;
}

mf3::core::Result<void> DeferredExecutor::execute(const mf3::core::BundleCmd& /*cmd*/,
                                                  const mf3::sync::ExecContext& ctx) {
  using mf3::core::Errc;
  if (!ctx.local) {
    ++remote_refused_;
    return mf3::core::fail(Errc::BadValue);
  }
  if (ctx.local_token == 0 || !store_.release(ctx.local_token)) {
    return mf3::core::fail(Errc::NotFound);
  }
  return {};
}

void GameClock::freeze() {
  base_ = env_.update_count();
  last_seen_ = base_;
  if (stepper_ != nullptr) {
    // From here no update runs without a tick's budget (D-161); a resync drops what was queued
    // for the world it replaces.
    stepper_->engage();
    stepper_->reset();
  }
}

mf3::core::Result<void> GameClock::begin_steps_at(mf3::core::Tick tick, std::uint64_t steps) {
  // A tick without steps (paused) is measured by nobody: it only queues its pause step.
  if (steps > 0) {
    if (auto measured = begin_steps(steps); !measured) return measured;
  }
  if (stepper_ == nullptr || !stepper_->engaged()) return {};
  stepper_->note_alive();
  if (auto queued = stepper_->enqueue(tick, steps); !queued) {
    env_.log("sync: tick stepper refused tick " + std::to_string(tick) + " steps=" +
             std::to_string(steps) + " error=" + std::string(mf3::core::to_string(queued.error())));
    return queued;
  }
  static_cast<void>(stepper_->release(settled_fn()));
  return {};
}

bool GameClock::steps_idle_ticks() const { return stepper_ != nullptr && stepper_->engaged(); }

bool GameClock::steps_finished() const {
  if (stepper_ == nullptr || !stepper_->engaged()) return true;
  stepper_->note_alive();
  static_cast<void>(stepper_->release(settled_fn()));
  return stepper_->all_granted();
}

std::function<bool(mf3::core::Tick)> GameClock::settled_fn() const {
  if (bridge_ == nullptr) return {};
  LuaBridge* bridge = bridge_;
  return [bridge](mf3::core::Tick tick) { return bridge->replays_settled(tick); };
}

mf3::core::Result<void> GameClock::begin_steps(std::uint64_t steps) {
  ++stepped_ticks_;
  if (const auto now = env_.update_count()) {
    if (!base_) {
      base_ = now;
    } else if (last_seen_ && *now < *last_seen_) {
      world_changed_ = true;
    }
    last_seen_ = now;
    last_drift_ = (*now - *base_) - static_cast<std::int64_t>(expected_);
    max_abs_drift_ = std::max(max_abs_drift_, *last_drift_ < 0 ? -*last_drift_ : *last_drift_);
    if (stepped_ticks_ % kLogEverySteppedTicks == 1) {
      std::array<char, 160> line{};
      const int size = std::snprintf(
          line.data(), line.size(),
          "tickmap stepped_ticks=%llu expected_updates=%llu observed_updates=%lld drift=%lld",
          static_cast<unsigned long long>(stepped_ticks_),
          static_cast<unsigned long long>(expected_), static_cast<long long>(*now - *base_),
          static_cast<long long>(*last_drift_));
      if (size > 0) env_.log(std::string_view(line.data(), static_cast<std::size_t>(size)));
    }
  }
  expected_ += steps;
  return {};
}

void GameClock::show_sim_state(bool paused, std::uint8_t speed) {
  paused_ = paused;
  speed_ = speed;
  std::array<char, 96> line{};
  const int size = std::snprintf(line.data(), line.size(), "session sim state: paused=%d speed=%u",
                                 paused ? 1 : 0, static_cast<unsigned>(speed));
  if (size > 0) env_.log(std::string_view(line.data(), static_cast<std::size_t>(size)));
}

void GameClock::show_sim_state_at(mf3::core::Tick tick, bool paused, std::uint8_t speed) {
  show_sim_state(paused, speed);
  if (bridge_ == nullptr) {
    return;
  }
  if (apply_sim_state_) {
    if (!sim_state_started_) {
      // The session's first state is a convention (running, 1x), not a reading of the game: it
      // overwrites whatever pause/speed each game had when the session began, so both peers
      // start identically. Said once so the B1 test (docs/testing/README.md) can read it.
      sim_state_started_ = true;
      std::array<char, 144> line{};
      const int size = std::snprintf(
          line.data(), line.size(),
          "sync: session start overwrites the game's pause/speed with paused=%d speed=%u",
          paused ? 1 : 0, static_cast<unsigned>(speed));
      if (size > 0) env_.log(std::string_view(line.data(), static_cast<std::size_t>(size)));
    }
    if (!bridge_->enqueue_sim_control(tick, paused, speed)) {
      env_.log("sync WARNING: could not enqueue lockstep pause/speed to Lua replay queue");
    }
  }
  bridge_->set_paused(paused);
}

void GameClock::clear_world_changed() noexcept {
  world_changed_ = false;
  base_.reset();
  last_seen_.reset();
  last_drift_.reset();
}

void GameClock::reset() noexcept {
  stop_stepping();
  clear_world_changed();
  apply_sim_state_ = false;
  expected_ = 0;
  stepped_ticks_ = 0;
  max_abs_drift_ = 0;
  paused_ = false;
  speed_ = 1;
  pending_desync_offset_.store(0, std::memory_order_relaxed);
}

void GameClock::inject_one_shot_desync_offset(std::uint64_t delta) noexcept {
  pending_desync_offset_.fetch_add(delta, std::memory_order_relaxed);
}

std::vector<mf3::core::SumEntry> GameClock::sample(mf3::core::Tick /*tick*/) {
  const std::uint64_t offset = pending_desync_offset_.exchange(0, std::memory_order_relaxed);
  return {{.sum_id = mf3::sync::kLaneSimTick, .value = expected_ + offset}};
}

void WorldStartGate::reset() noexcept {
  last_calls_.reset();
  streak_start_.reset();
  last_advance_ = 0;
}

bool WorldStartGate::observe(mf3::sync::TimeMs now, std::uint64_t update_calls) noexcept {
  if (!last_calls_) {
    last_calls_ = update_calls;
    return false;
  }
  if (update_calls != *last_calls_) {
    last_calls_ = update_calls;
    if (!streak_start_ || now - last_advance_ > max_gap_ms_) streak_start_ = now;
    last_advance_ = now;
  }
  return streak_start_ && now - last_advance_ <= max_gap_ms_ &&
         last_advance_ - *streak_start_ >= min_span_ms_;
}

void PausedStartAssist::reset() noexcept {
  last_hb_.reset();
  last_hb_change_ = 0;
  alive_since_.reset();
  last_send_.reset();
  sends_ = 0;
}

bool PausedStartAssist::observe(mf3::sync::TimeMs now, bool waiting,
                                std::uint64_t gui_heartbeats) noexcept {
  if (!last_hb_ || gui_heartbeats != *last_hb_) {
    last_hb_ = gui_heartbeats;
    last_hb_change_ = now;
  }
  const bool gui_alive = gui_heartbeats != 0 && now - last_hb_change_ <= kGuiGapMs;
  if (!waiting || !gui_alive) {
    alive_since_.reset();  // the world runs, is gone or still loading: start counting again
    return false;
  }
  if (!alive_since_) alive_since_ = now;
  if (now - *alive_since_ < after_ms_ || sends_ >= max_sends_) return false;
  if (last_send_ && now - *last_send_ < retry_ms_) return false;
  last_send_ = now;
  ++sends_;
  return true;
}

const char* world_wait_reason_name(WorldWaitReason reason) noexcept {
  switch (reason) {
    case WorldWaitReason::NoCounter:
      return "no_counter";
    case WorldWaitReason::LifecycleIdle:
      return "lifecycle_idle";
    case WorldWaitReason::NoUpdateStreak:
      return "no_update_streak";
    case WorldWaitReason::HandshakeHashes:
      return "handshake_hashes";
  }
  return "?";
}

void WorldWaitLog::reset() noexcept {
  last_ms_.reset();
  last_.reset();
}

std::optional<std::string> WorldWaitLog::observe(mf3::sync::TimeMs now, const WorldWaitInputs& in) {
  if (last_ms_ && now - *last_ms_ < every_ms_) return std::nullopt;
  const bool same = last_ && last_->reason == in.reason && last_->counter == in.counter &&
                    last_->has_update_calls == in.has_update_calls &&
                    last_->update_calls == in.update_calls && last_->has_gui == in.has_gui &&
                    last_->gui_heartbeats == in.gui_heartbeats;
  if (same) return std::nullopt;
  std::string line = "sync: waiting for the world reason=";
  line += world_wait_reason_name(in.reason);
  line += " counter=";
  line += in.counter ? std::to_string(*in.counter) : std::string("-");
  line += " update_calls=";
  if (in.has_update_calls) {
    line += std::to_string(in.update_calls);
    if (last_ && last_->has_update_calls) {
      if (in.update_calls >= last_->update_calls) {
        line += " (+" + std::to_string(in.update_calls - last_->update_calls) + ")";
      }
    }
  } else {
    line += "-";
  }
  line += " gui_hb=";
  if (in.has_gui) {
    line += std::to_string(in.gui_heartbeats);
    if (last_ && last_->has_gui) {
      if (in.gui_heartbeats >= last_->gui_heartbeats) {
        line += " (+" + std::to_string(in.gui_heartbeats - last_->gui_heartbeats) + ")";
      }
    }
  } else {
    line += "-";
  }
  if (last_ms_) line += " since_ms=" + std::to_string(now - *last_ms_);
  last_ms_ = now;
  last_ = in;
  return line;
}

const char* world_exit_reason_name(WorldExitReason reason) noexcept {
  switch (reason) {
    case WorldExitReason::ExplicitExit:
      return "explicit_exit";
    case WorldExitReason::UpdateCountRewound:
      return "update_count_rewound";
    case WorldExitReason::TickCountRewound:
      return "tick_count_rewound";
    case WorldExitReason::WorldEntityChanged:
      return "world_entity_changed";
    case WorldExitReason::CounterUnreadableTimeout:
      return "counter_unreadable_timeout";
    case WorldExitReason::HeartbeatTimeout:
      return "heartbeat_timeout";
    case WorldExitReason::WorldStopped:
      return "world_stopped";
    case WorldExitReason::WorldGenerationChanged:
      return "world_generation_changed";
  }
  return "unknown";
}

WorldLifecycleMonitor::WorldLifecycleMonitor(WorldLifecycleConfig cfg) noexcept : cfg_(cfg) {}

void WorldLifecycleMonitor::reset() noexcept {
  last_update_count_.reset();
  last_tick_count_.reset();
  last_world_entity_.reset();
  last_update_calls_.reset();
  last_world_generation_.reset();
  last_world_stop_count_.reset();
  last_gui_heartbeats_ = 0;
  seen_gui_heartbeat_ = false;
  last_local_saves_ = 0;
  save_grace_until_.reset();
  last_now_.reset();
  silent_ms_ = 0;
  unreadable_ms_ = 0;
}

std::optional<WorldExitReason> WorldLifecycleMonitor::observe(
    mf3::sync::TimeMs now, const WorldSnapshot& snap, std::uint64_t gui_heartbeats,
    std::uint64_t local_saves, bool explicit_exit, bool resyncing) noexcept {
  if (explicit_exit) {
    return WorldExitReason::ExplicitExit;
  }
  if (gui_heartbeats > 0) {
    seen_gui_heartbeat_ = true;
  }
  if (resyncing) {
    silent_ms_ = 0;
    unreadable_ms_ = 0;
    save_grace_until_.reset();
    last_now_ = now;
    if (snap.has_update_calls) {
      last_update_calls_ = snap.update_calls;
    }
    if (snap.has_world_lifecycle) {
      last_world_generation_ = snap.world_generation;
      last_world_stop_count_ = snap.world_stop_count;
    }
    last_gui_heartbeats_ = gui_heartbeats;
    last_local_saves_ = local_saves;
    last_update_count_.reset();
    last_tick_count_.reset();
    last_world_entity_.reset();
    return std::nullopt;
  }

  if (snap.has_world_lifecycle) {
    // Method A (loop_state_ptr_40444.md): StartGameSim / StopGameSim lifecycle
    // signals replace Method B silence timeouts (which falsely trigger on 12-16 s
    // manual GameSave stalls and world-load gaps).
    if (!snap.world_active) {
      return WorldExitReason::WorldStopped;
    }
    if (last_world_stop_count_.has_value() && snap.world_stop_count > *last_world_stop_count_) {
      return WorldExitReason::WorldStopped;
    }
    if (last_world_generation_.has_value() && snap.world_generation != *last_world_generation_) {
      return WorldExitReason::WorldGenerationChanged;
    }
    last_world_generation_ = snap.world_generation;
    last_world_stop_count_ = snap.world_stop_count;
    if (snap.update_count.has_value() && last_update_count_.has_value() &&
        *snap.update_count < *last_update_count_) {
      return WorldExitReason::UpdateCountRewound;
    }
    if (snap.update_count.has_value()) {
      last_update_count_ = snap.update_count;
    }
    last_now_ = now;
    last_local_saves_ = local_saves;
    last_gui_heartbeats_ = gui_heartbeats;
    if (snap.has_update_calls) {
      last_update_calls_ = snap.update_calls;
    }
    return std::nullopt;
  }

  if (local_saves > last_local_saves_) {
    last_local_saves_ = local_saves;
    save_grace_until_ = now + cfg_.save_grace_ms;
    silent_ms_ = 0;
    unreadable_ms_ = 0;
  }

  if (snap.update_count.has_value() && last_update_count_.has_value() &&
      *snap.update_count < *last_update_count_) {
    return WorldExitReason::UpdateCountRewound;
  }
  if (snap.tick_count.has_value() && last_tick_count_.has_value() &&
      *snap.tick_count < *last_tick_count_) {
    return WorldExitReason::TickCountRewound;
  }
  if (snap.world_entity.has_value() && *snap.world_entity >= 0) {
    if (last_world_entity_.has_value() && *snap.world_entity != *last_world_entity_) {
      return WorldExitReason::WorldEntityChanged;
    }
    last_world_entity_ = snap.world_entity;
  }

  if (snap.update_count.has_value()) {
    last_update_count_ = snap.update_count;
  }
  if (snap.tick_count.has_value()) {
    last_tick_count_ = snap.tick_count;
  }

  const mf3::sync::TimeMs dt = (last_now_.has_value() && now > *last_now_)
                                   ? std::min(now - *last_now_, cfg_.max_silent_step_ms)
                                   : 0;
  last_now_ = now;

  if (save_grace_until_.has_value() && now < *save_grace_until_) {
    silent_ms_ = 0;
    unreadable_ms_ = 0;
    if (snap.has_update_calls) {
      last_update_calls_ = snap.update_calls;
    }
    last_gui_heartbeats_ = gui_heartbeats;
    return std::nullopt;
  }

  if (cfg_.gone_timeout_ms > 0) {
    if (last_update_count_.has_value() && !snap.update_count.has_value()) {
      unreadable_ms_ += dt;
      if (unreadable_ms_ >= cfg_.gone_timeout_ms) {
        return WorldExitReason::CounterUnreadableTimeout;
      }
    } else {
      unreadable_ms_ = 0;
    }

    const bool has_heartbeat = snap.has_update_calls || seen_gui_heartbeat_;
    if (has_heartbeat) {
      const bool update_active =
          snap.has_update_calls &&
          (!last_update_calls_.has_value() || snap.update_calls != *last_update_calls_);
      const bool gui_active = seen_gui_heartbeat_ && gui_heartbeats != last_gui_heartbeats_;
      if (snap.has_update_calls) {
        last_update_calls_ = snap.update_calls;
      }
      last_gui_heartbeats_ = gui_heartbeats;
      if (update_active || gui_active) {
        silent_ms_ = 0;
      } else {
        silent_ms_ += dt;
        if (silent_ms_ >= cfg_.gone_timeout_ms) {
          return WorldExitReason::HeartbeatTimeout;
        }
      }
    }
  }

  return std::nullopt;
}

}  // namespace mf3::bridge
