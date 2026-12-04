#include "mf3/bridge/sync_runtime.hpp"

#include <string>
#include <utility>
#include <variant>

#include "mf3/net/memory_transport.hpp"
#include "mf3/sync/peer_ports.hpp"

namespace mf3::bridge {
namespace {

constexpr mf3::sync::TimeMs kRetryMs = 2000;
constexpr std::uint32_t kMaxConnectAttempts = 60;
constexpr mf3::sync::TimeMs kStatusEveryMs = 30'000;
constexpr std::uint32_t kConnectTimeoutMs = 500;

std::string number(std::uint64_t value) { return std::to_string(value); }

const char* drop_name(mf3::sync::DropReason reason) noexcept {
  switch (reason) {
    case mf3::sync::DropReason::EncodeFailed:
      return "encode_failed";
    case mf3::sync::DropReason::UnknownType:
      return "unknown_type";
    case mf3::sync::DropReason::UnsupportedSpeed:
      return "unsupported_speed";
    case mf3::sync::DropReason::QueueFull:
      return "queue_full";
    case mf3::sync::DropReason::Exception:
      return "exception";
  }
  return "?";
}

}  // namespace

SyncRuntime::SyncRuntime(SyncOptions options, ISyncEnv& env, IAddOriginal& original, ReadFn read,
                         WriteFn write, CurrentThreadFn current_thread)
    : opt_(std::move(options)),
      env_(env),
      read_(read),
      store_(original, read, write),
      classifier_(current_thread),
      encoder_(store_, read,
               opt_.mode == SyncMode::Loopback || opt_.opaque_commands ? EncoderMode::Opaque
                                                                       : EncoderMode::Strict,
               opt_.lua_bridge, current_thread),
      executor_(store_),
      hybrid_executor_(executor_, opt_.lua_bridge),
      clock_(env, opt_.lua_bridge),
      world_monitor_(WorldLifecycleConfig{.gone_timeout_ms = opt_.world_gone_timeout_ms,
                                          .max_silent_step_ms = 250,
                                          .save_grace_ms = 30'000}),
      gate_(encoder_, &classifier_),
      recorder_(1, 0) {}

SyncRuntime::~SyncRuntime() = default;

mf3::sync::ICommandExecutor& SyncRuntime::active_executor() noexcept {
  if (opt_.lua_bridge != nullptr) {
    return hybrid_executor_;
  }
  return executor_;
}

void SyncRuntime::say(const std::string& line) noexcept {
  try {
    env_.log(line);
  } catch (...) {  // NOLINT(bugprone-empty-catch): a log line is never worth a crash
  }
}

mf3::sync::Verdict SyncRuntime::on_add(const AddCall& call) noexcept {
  return gate_.on_add(call, read_);
}

RuntimeStatus SyncRuntime::status() const {
  RuntimeStatus out;
  out.state = state_;
  out.last_tick = driver_ ? driver_->last_completed_tick() : last_tick_;
  out.gate = const_cast<mf3::sync::CommandGate&>(gate_).stats();  // NOLINT: stats() locks only
  out.deferred = store_.stats();
  out.pending = store_.pending();
  return out;
}

void SyncRuntime::pump(mf3::sync::TimeMs now) noexcept {
  if (in_pump_ || state_ == RuntimeState::Stopped) return;
  in_pump_ = true;
  try {
    if (state_ == RuntimeState::WaitingForWorld) pump_world();
    if (state_ == RuntimeState::Connecting) pump_connecting(now);
    if (state_ == RuntimeState::Running) pump_running(now);
  } catch (...) {
    stop("exception in pump");
  }
  in_pump_ = false;
}

void SyncRuntime::pump_world() {
  // The world is there when its simulation counter can be read.
  if (!env_.update_count()) return;
  say("sync: world found, starting " + std::string(opt_.mode == SyncMode::Loopback ? "loopback"
                                                   : opt_.mode == SyncMode::Host   ? "host"
                                                                                   : "join"));
  switch (opt_.mode) {
    case SyncMode::Loopback:
      start_loopback();
      break;
    case SyncMode::Host:
      start_host();
      break;
    case SyncMode::Join:
      state_ = RuntimeState::Connecting;  // pump_connecting makes the (re)tries
      break;
    case SyncMode::Off:
      stop("mode is off");
      break;
  }
}

namespace {

mf3::net::HostConfig host_config(const SyncOptions& opt) {
  mf3::net::HostConfig c;
  c.game_build = opt.game_build;
  c.mf3_version = opt.mf3_version;
  // The hashes are not computed yet (no SHA-256 in the bridge): both sides use zeros, so
  // the handshake does not check the save, the hooks or the mods. Test sessions only.
  c.world_session_nonce = 1;
  c.input_delay_ticks = opt.input_delay_ticks;
  c.max_lead_ticks = 8;
  c.state_sum_interval_ticks = opt.sum_interval_ticks;
  c.tick_rate_hz = opt.tick_rate_hz;
  c.max_clients = 1;
  c.sim_control_policy = opt.sim_control_policy;
  if (opt.max_cmd_data_bytes != 0) c.max_cmd_data_bytes = opt.max_cmd_data_bytes;
  return c;
}

mf3::sync::SyncConfig make_sync_config(const SyncOptions& opt) noexcept {
  return mf3::sync::SyncConfig{.tick_map = {.steps_per_tick_1x = opt.steps_per_tick_1x},
                               .max_ticks_per_pump = 16,
                               .speed_dedupe_ms = opt.speed_dedupe_ms};
}

}  // namespace

void SyncRuntime::start_loopback() {
  host_ = std::make_unique<mf3::net::LockstepHost>(host_config(opt_));
  driver_ = std::make_unique<mf3::sync::SyncDriver>(
      std::make_unique<mf3::sync::HostPort>(*host_, 1, opt_.tick_rate_hz, opt_.sum_interval_ticks),
      gate_, active_executor(), clock_, clock_, &recorder_, make_sync_config(opt_));
  begin_driver();
  state_ = RuntimeState::Running;
}

void SyncRuntime::start_host() {
  host_ = std::make_unique<mf3::net::LockstepHost>(host_config(opt_));
  driver_ = std::make_unique<mf3::sync::SyncDriver>(
      std::make_unique<mf3::sync::HostPort>(*host_, 1, opt_.tick_rate_hz, opt_.sum_interval_ticks),
      gate_, active_executor(), clock_, clock_, &recorder_, make_sync_config(opt_));
  if (opt_.prepared_stream) {
    if (!host_->accept_connection(std::move(opt_.prepared_stream), 0)) {
      stop("host: could not take the connection");
      return;
    }
  } else {
    auto listener = mf3::net::TcpListener::bind("", opt_.port);
    if (!listener) {
      stop("host: could not listen on the port");
      return;
    }
    listener_ = std::move(*listener);
    say("sync: host listening on port " + number(listener_->local_port()));
  }
  state_ = RuntimeState::Connecting;
}

void SyncRuntime::start_join(mf3::sync::TimeMs now) {
  std::unique_ptr<mf3::core::ITransport> stream = std::move(opt_.prepared_stream);
  if (!stream) {
    if (next_attempt_ && now < *next_attempt_) return;
    auto connected = mf3::net::TcpStream::connect(opt_.address, opt_.port, kConnectTimeoutMs);
    if (!connected) {
      next_attempt_ = now + kRetryMs;
      if (++connect_attempts_ >= kMaxConnectAttempts) stop("join: no host after many attempts");
      return;
    }
    stream = std::move(*connected);
  }
  mf3::net::ClientConfig cc;
  cc.game_build = opt_.game_build;
  cc.mf3_version = opt_.mf3_version;
  cc.player_name = "mf3";
  client_ = std::make_unique<mf3::net::LockstepClient>(std::move(stream), cc);
  if (!client_->start(now)) {
    stop("join: handshake could not start");
    return;
  }
  driver_ = std::make_unique<mf3::sync::SyncDriver>(
      std::make_unique<mf3::sync::ClientPort>(*client_), gate_, active_executor(), clock_, clock_,
      &recorder_, make_sync_config(opt_));
  state_ = RuntimeState::Connecting;
}

void SyncRuntime::begin_driver() {
  driver_->begin();  // the gate intercepts from here
  begun_ = true;
  if (opt_.mode != SyncMode::Loopback && !opt_.intercept) {
    // Shadow session: it ticks and compares sums, the player's commands run at once.
    gate_.set_mode(mf3::sync::GateMode::Passthrough);
  }
  clock_.set_apply_sim_state(opt_.mode != SyncMode::Loopback && opt_.intercept);
  env_.world_nonce(1);
  say(std::string("sync: session running, gate=") +
      (gate_.mode() == mf3::sync::GateMode::Intercept ? "intercept" : "passthrough"));
}

void SyncRuntime::pump_connecting(mf3::sync::TimeMs now) {
  if (check_world_lifecycle(now)) return;
  if (opt_.mode == SyncMode::Join && !client_) {
    start_join(now);
    if (!client_) return;
  }
  if (host_) {
    if (listener_) {
      auto accepted = listener_->accept();
      if (accepted.has_value()) {
        auto& pending = *accepted;
        if (pending.has_value()) {
          std::unique_ptr<mf3::net::TcpStream> stream = std::move(*pending);
          if (!host_->accept_connection(std::move(stream), now)) say("sync: connection refused");
        }
      }
    }
    host_->poll(now);
    bool ready = false;
    for (const auto& ev : host_->take_events()) {
      if (std::holds_alternative<mf3::net::HostClientReady>(ev)) ready = true;
      if (std::holds_alternative<mf3::net::HostClientRejected>(ev)) say("sync: client rejected");
    }
    if (ready) {
      begin_driver();
      state_ = RuntimeState::Running;
    }
    return;
  }
  client_->poll(now);
  for (const auto& ev : client_->take_events()) {
    if (const auto* rejected = std::get_if<mf3::net::ClientHandshakeRejected>(&ev)) {
      stop("join: handshake rejected: " + rejected->message);
      return;
    }
    if (std::holds_alternative<mf3::net::ClientDisconnected>(ev)) {
      stop("join: disconnected");
      return;
    }
  }
  if (client_->state() == mf3::net::ClientState::LoadingSave && !client_loaded_) {
    client_loaded_ = true;  // the save is whatever is loaded; the hash is not checked yet
    if (!client_->notify_save_loaded(mf3::core::Hash256{}, true)) stop("join: save notice failed");
  }
  if (client_->state() == mf3::net::ClientState::Running) {
    begin_driver();
    state_ = RuntimeState::Running;
  }
}

void SyncRuntime::pump_running(mf3::sync::TimeMs now) {
  if (check_world_lifecycle(now)) return;
  const bool resyncing = (host_ && host_->resync_in_progress()) ||
                         (client_ && (client_->state() == mf3::net::ClientState::Desynced ||
                                      client_->state() == mf3::net::ClientState::ResyncReceiving ||
                                      client_->state() == mf3::net::ClientState::ResyncLoading));
  if (!resyncing && !env_.update_count().has_value()) {
    return;
  }
  driver_->pump(now);
  if (host_) {
    for (const auto& ev : host_->take_events()) {
      driver_->observe(ev);
      if (const auto* d = std::get_if<mf3::net::HostDesyncDetected>(&ev)) {
        say("sync: DESYNC tick=" + number(d->tick) + " lane=" + mf3::sync::lane_name(d->sum_id));
      } else if (const auto* dc = std::get_if<mf3::net::HostClientDisconnected>(&ev)) {
        say("sync: client " + number(dc->client_id) +
            " disconnected reason=" + number(static_cast<std::uint16_t>(dc->reason)));
      }
    }
  }
  if (client_) {
    for (const auto& ev : client_->take_events()) {
      driver_->observe(ev);
      if (std::holds_alternative<mf3::net::ClientDisconnected>(ev)) {
        stop("host connection lost");
        return;
      }
    }
  }
  for (const auto& ev : driver_->take_events()) handle(ev);
  if (state_ == RuntimeState::Stopped) return;
  if (opt_.lua_bridge != nullptr) {
    opt_.lua_bridge->set_paused(clock_.paused());
    static_cast<void>(opt_.lua_bridge->reap_timed_out_in_flight());
    for (const auto& outcome : opt_.lua_bridge->take_outcomes()) {
      if (!outcome.ok) {
        say("sync: lua replay FAILED job=" + number(outcome.job_id) +
            " tick=" + number(outcome.tick) + " type=" + number(outcome.cmd_type_id) +
            (outcome.detail.empty() ? std::string{} : " detail=" + outcome.detail));
      }
    }
  }
  if (clock_.world_changed()) {
    stop("world changed (the game counter went backwards)", /*world_unloaded=*/true);
    return;
  }
  log_status(now);
  dump_flight_periodically();
}

void SyncRuntime::dump_flight_periodically() {
  if (dumper_ == nullptr || opt_.flight_dump_every_ticks == 0) return;
  const auto tick = driver_->last_completed_tick();
  if (!tick) return;
  if (!next_flight_dump_) next_flight_dump_ = *tick + opt_.flight_dump_every_ticks;
  if (*tick < *next_flight_dump_) return;
  next_flight_dump_ = *tick + opt_.flight_dump_every_ticks;
  dumper_->submit(recorder_, "periodic");
}

void SyncRuntime::dump_flight_now(std::string_view reason) noexcept {
  if (dumper_ == nullptr) return;
  dumper_->write_now(recorder_, reason);
}

void SyncRuntime::handle(const mf3::sync::SyncEvent& event) {
  if (const auto* rejected = std::get_if<mf3::sync::CommandRejected>(&event)) {
    // It will not run anywhere. The callback of the tool that waits gets a failure
    // instead of hanging (DeferredStore::release_failed).
    const bool told = rejected->local_token != 0 && store_.release_failed(rejected->local_token);
    say(std::string("sync: command rejected token=") + number(rejected->local_token) +
        (rejected->by_host ? " by host" : " locally") + (told ? ", tool told" : ""));
  } else if (const auto* dropped = std::get_if<mf3::sync::CommandDropped>(&event)) {
    say(std::string("sync: command suppressed and not sent: ") + drop_name(dropped->drop.reason) +
        " type=" + number(dropped->drop.type));
  } else if (const auto* failed = std::get_if<mf3::sync::ExecFailed>(&event)) {
    say("sync: exec failed tick=" + number(failed->tick) + " client=" + number(failed->client_id) +
        " seq=" + number(failed->client_seq));
  } else if (const auto* halted = std::get_if<mf3::sync::Halted>(&event)) {
    stop("session halted at tick " + number(halted->tick) + " lane " +
         mf3::sync::lane_name(halted->lane));
  }
}

void SyncRuntime::log_status(mf3::sync::TimeMs now) {
  if (last_status_ && now - *last_status_ < kStatusEveryMs) return;
  last_status_ = now;
  const auto g = gate_.stats();
  const auto d = store_.stats();
  const auto tick = driver_->last_completed_tick();
  const auto last_drift = clock_.last_drift();
  const std::string drift = last_drift.has_value() ? std::to_string(*last_drift) : "-";
  const std::uint64_t refused =
      opt_.lua_bridge != nullptr ? hybrid_executor_.remote_refused() : executor_.remote_refused();
  say("sync status: tick=" + (tick ? number(*tick) : std::string("-")) +
      " gate intercepted=" + number(g.intercepted) + " dropped=" + number(g.dropped) +
      " passed_sim=" + number(g.passed_simulation) + " passed_local=" + number(g.passed_local) +
      " other_thread=" + number(classifier_.other_thread_calls()) + " deferred taken=" +
      number(d.taken) + " released=" + number(d.released) + " pending=" + number(store_.pending()) +
      " drift=" + drift + " remote_refused=" + number(refused));
  if (opt_.lua_bridge != nullptr) {
    const auto ls = opt_.lua_bridge->stats();
    say("lua bridge status: staged=" + number(ls.staged) +
        " consumed=" + number(ls.stage_consumed) + " enqueued=" + number(ls.enqueued) +
        " ok=" + number(ls.replayed_ok) + " fail=" + number(ls.replayed_fail) +
        " timeout=" + number(ls.replayed_timeout) + " late_ack=" + number(ls.late_acks) +
        " pending=" + number(ls.pending) + " inflight=" + number(ls.in_flight));
  }
}

bool SyncRuntime::check_world_lifecycle(mf3::sync::TimeMs now) {
  const WorldSnapshot snap = env_.world_snapshot();
  const std::uint64_t gui_hb = opt_.lua_bridge != nullptr ? opt_.lua_bridge->gui_heartbeats() : 0U;
  const bool explicit_exit =
      opt_.lua_bridge != nullptr && opt_.lua_bridge->consume_world_exit_request();
  const std::uint64_t local_saves = gate_.stats().passed_local;
  const bool resyncing = (host_ && host_->resync_in_progress()) ||
                         (client_ && (client_->state() == mf3::net::ClientState::Desynced ||
                                      client_->state() == mf3::net::ClientState::ResyncReceiving ||
                                      client_->state() == mf3::net::ClientState::ResyncLoading));
  const auto exit_reason =
      world_monitor_.observe(now, snap, gui_hb, local_saves, explicit_exit, resyncing);
  if (!exit_reason) {
    return false;
  }
  stop(std::string("world changed or exited (") + world_exit_reason_name(*exit_reason) + ")",
       /*world_unloaded=*/true);
  return true;
}

void SyncRuntime::stop(std::string_view reason, bool world_unloaded) noexcept {
  if (state_ == RuntimeState::Stopped) return;
  state_ = RuntimeState::Stopped;
  try {
    if (driver_) last_tick_ = driver_->last_completed_tick();
    clock_.set_apply_sim_state(false);
    gate_.set_mode(mf3::sync::GateMode::Passthrough);
    static_cast<void>(gate_.drain());
    static_cast<void>(gate_.take_drops());
    if (opt_.lua_bridge != nullptr) opt_.lua_bridge->clear_pending();
    if (world_unloaded) {
      const std::size_t discarded = store_.discard_all();
      say("sync: STOPPED: " + std::string(reason) +
          "; pending commands discarded (world unloaded): " + number(discarded));
    } else {
      const std::size_t released = store_.release_all();
      say("sync: STOPPED: " + std::string(reason) +
          "; pending commands released: " + number(released));
    }
    if (host_) host_->shutdown();
    if (client_) client_->disconnect();
    listener_.reset();
    driver_.reset();
    // After the shutdown, so the sums that arrived during it are in the record.
    if (dumper_ != nullptr) dumper_->submit(recorder_, reason);
  } catch (...) {  // NOLINT(bugprone-empty-catch): shutting down anyway
  }
}

}  // namespace mf3::bridge
