#pragma once

// The part of a lockstep peer that SyncDriver needs, so that one driver serves the
// host, a client and a replay of a recorded log. HostPort and ClientPort wrap the
// session classes of mf3_net without changing them.

#include <cstdint>
#include <optional>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"
#include "mf3/net/session.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/tick_pacing.hpp"

namespace mf3::sync {

enum class HaltReason : std::uint8_t {
  Desync,        // STATE_SUM mismatch (the session stops; resync is not implemented yet)
  Disconnected,  // lost connection to the host / handshake rejected
  StepFailure,   // the game could not be stepped or a tick could not be obtained
};

class IPeerPort {
 public:
  virtual ~IPeerPort() = default;

  virtual void begin() {}
  virtual void poll(TimeMs now) = 0;
  [[nodiscard]] virtual bool ready() const = 0;
  [[nodiscard]] virtual std::optional<HaltReason> halted() const = 0;
  // True while a resync is pending, transferring, loading, or waiting for the caller to
  // apply the new world_session_nonce via observe(*ResyncCompleted).
  [[nodiscard]] virtual bool resyncing() const { return false; }
  // Called by SyncDriver after observe(HostResyncCompleted / ClientResyncCompleted) so the
  // port clears its nonce-change barrier and resets pacing timers.
  virtual void on_resync_completed() {}
  // First diverging lane, when known (set by the replay port; otherwise the owner
  // feeds the net event to SyncDriver::observe).
  [[nodiscard]] virtual std::optional<DesyncNote> desync_info() const { return std::nullopt; }

  [[nodiscard]] virtual mf3::core::ClientId self_id() const = 0;
  [[nodiscard]] virtual mf3::core::CompanyId company() const = 0;

  // Return the client_seq of the request, or 0 when the port does not know it (host).
  [[nodiscard]] virtual mf3::core::Result<std::uint64_t> submit_command(
      mf3::core::CompanyId company, mf3::net::OpaqueCommand command) = 0;
  [[nodiscard]] virtual mf3::core::Result<std::uint64_t> submit_pause(bool paused) = 0;
  [[nodiscard]] virtual mf3::core::Result<std::uint64_t> submit_speed(std::uint8_t speed) = 0;

  [[nodiscard]] virtual bool can_step(TimeMs now) = 0;
  [[nodiscard]] virtual mf3::core::Result<mf3::core::TickBundle> begin_step(TimeMs now) = 0;

  [[nodiscard]] virtual bool sums_due(mf3::core::Tick tick) const = 0;
  [[nodiscard]] virtual mf3::core::Result<void> report_sums(
      mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums) = 0;
};

class HostPort final : public IPeerPort {
 public:
  HostPort(mf3::net::LockstepHost& host, mf3::core::CompanyId company, std::uint32_t tick_rate_hz,
           std::uint32_t sum_interval_ticks, bool resync_enabled = false);

  void begin() override {
    begun_ = true;
    observed_nonce_ = host_.nonce();
  }  // ticks start; hot-join is not supported in v1
  void poll(TimeMs now) override { host_.poll(now); }
  [[nodiscard]] bool ready() const override { return begun_; }
  [[nodiscard]] std::optional<HaltReason> halted() const override;
  [[nodiscard]] bool resyncing() const override;
  void on_resync_completed() override;
  [[nodiscard]] mf3::core::ClientId self_id() const override {
    return mf3::net::LockstepHost::kHostClientId;
  }
  [[nodiscard]] mf3::core::CompanyId company() const override { return company_; }
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_command(
      mf3::core::CompanyId company, mf3::net::OpaqueCommand command) override;
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_pause(bool paused) override;
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_speed(std::uint8_t speed) override;
  [[nodiscard]] bool can_step(TimeMs now) override;
  [[nodiscard]] mf3::core::Result<mf3::core::TickBundle> begin_step(TimeMs now) override;
  [[nodiscard]] bool sums_due(mf3::core::Tick tick) const override;
  [[nodiscard]] mf3::core::Result<void> report_sums(mf3::core::Tick tick,
                                                    std::vector<mf3::core::SumEntry> sums) override;

 private:
  mf3::net::LockstepHost& host_;
  mf3::core::CompanyId company_;
  std::uint32_t tick_rate_hz_;
  std::uint32_t sum_interval_;
  TickTimer timer_;
  bool resync_enabled_ = false;
  mf3::core::WorldNonce observed_nonce_ = 0;
  bool begun_ = false;
};

class ClientPort final : public IPeerPort {
 public:
  explicit ClientPort(mf3::net::LockstepClient& client, bool resync_enabled = false)
      : client_(client), resync_enabled_(resync_enabled), observed_nonce_(client.nonce()) {}

  void begin() override { observed_nonce_ = client_.nonce(); }
  void poll(TimeMs now) override { client_.poll(now); }
  [[nodiscard]] bool ready() const override {
    return client_.state() == mf3::net::ClientState::Running;
  }
  [[nodiscard]] std::optional<HaltReason> halted() const override;
  [[nodiscard]] bool resyncing() const override;
  void on_resync_completed() override { observed_nonce_ = client_.nonce(); }
  [[nodiscard]] mf3::core::ClientId self_id() const override { return client_.client_id(); }
  [[nodiscard]] mf3::core::CompanyId company() const override {
    return client_.assigned_company_id();
  }
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_command(
      mf3::core::CompanyId company, mf3::net::OpaqueCommand command) override;
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_pause(bool paused) override;
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_speed(std::uint8_t speed) override;
  [[nodiscard]] bool can_step(TimeMs now) override;
  [[nodiscard]] mf3::core::Result<mf3::core::TickBundle> begin_step(TimeMs now) override;
  [[nodiscard]] bool sums_due(mf3::core::Tick tick) const override;
  [[nodiscard]] mf3::core::Result<void> report_sums(mf3::core::Tick tick,
                                                    std::vector<mf3::core::SumEntry> sums) override;

 private:
  mf3::net::LockstepClient& client_;
  bool resync_enabled_ = false;
  mf3::core::WorldNonce observed_nonce_ = 0;
};

// Plays back a recorded log on the same save: the ticks come from the log, the
// sums computed by the replaying game are compared with the recorded ones. A
// mismatch halts with Desync and names the first diverging lane. Player input is
// refused (the gate stays in Intercept mode).
class ReplayPort final : public IPeerPort {
 public:
  explicit ReplayPort(FlightRecorder log) : log_(std::move(log)) {}

  void begin() override { begun_ = true; }
  void poll(TimeMs) override {}
  [[nodiscard]] bool ready() const override { return begun_; }
  [[nodiscard]] std::optional<HaltReason> halted() const override {
    return mismatch_ ? std::optional(HaltReason::Desync) : std::nullopt;
  }
  [[nodiscard]] std::optional<DesyncNote> desync_info() const override { return mismatch_; }
  [[nodiscard]] mf3::core::ClientId self_id() const override { return 0; }
  [[nodiscard]] mf3::core::CompanyId company() const override { return 0; }
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_command(mf3::core::CompanyId,
                                                                mf3::net::OpaqueCommand) override {
    return mf3::core::fail(mf3::core::Errc::OutOfOrder);
  }
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_pause(bool) override {
    return mf3::core::fail(mf3::core::Errc::OutOfOrder);
  }
  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_speed(std::uint8_t) override {
    return mf3::core::fail(mf3::core::Errc::OutOfOrder);
  }
  [[nodiscard]] bool can_step(TimeMs) override {
    return !mismatch_ && next_ < log_.records().size();
  }
  [[nodiscard]] mf3::core::Result<mf3::core::TickBundle> begin_step(TimeMs) override;
  [[nodiscard]] bool sums_due(mf3::core::Tick tick) const override;
  [[nodiscard]] mf3::core::Result<void> report_sums(mf3::core::Tick tick,
                                                    std::vector<mf3::core::SumEntry> sums) override;

  [[nodiscard]] bool finished() const noexcept { return next_ >= log_.records().size(); }
  [[nodiscard]] std::size_t ticks_replayed() const noexcept { return next_; }
  [[nodiscard]] std::size_t sums_checked() const noexcept { return sums_checked_; }

 private:
  [[nodiscard]] const TickRecord* record_of(mf3::core::Tick tick) const;

  FlightRecorder log_;
  std::size_t next_ = 0;
  std::size_t sums_checked_ = 0;
  bool begun_ = false;
  std::optional<DesyncNote> mismatch_;
};

}  // namespace mf3::sync
