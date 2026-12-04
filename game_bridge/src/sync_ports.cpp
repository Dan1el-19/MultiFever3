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
      return mf3::core::fail(Errc::BadValue);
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

void GameClock::clear_world_changed() noexcept {
  world_changed_ = false;
  base_.reset();
  last_seen_.reset();
  last_drift_.reset();
}

void GameClock::inject_one_shot_desync_offset(std::uint64_t delta) noexcept {
  pending_desync_offset_.fetch_add(delta, std::memory_order_relaxed);
}

std::vector<mf3::core::SumEntry> GameClock::sample(mf3::core::Tick /*tick*/) {
  const std::uint64_t offset = pending_desync_offset_.exchange(0, std::memory_order_relaxed);
  return {{.sum_id = mf3::sync::kLaneSimTick, .value = expected_ + offset}};
}

}  // namespace mf3::bridge
