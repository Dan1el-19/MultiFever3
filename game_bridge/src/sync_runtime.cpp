#include "mf3/bridge/sync_runtime.hpp"

#include <algorithm>
#include <chrono>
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

std::string hex64(std::uint64_t value) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out(16, '0');
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[out.size() - 1 - i] = kDigits[(value >> (4U * i)) & 0xFU];
  }
  return out;
}

// Name of a DisconnectReason for logs ("ResyncFailed"); unknown values give "Unknown".
const char* disconnect_reason_name(mf3::core::DisconnectReason reason) noexcept {
  using R = mf3::core::DisconnectReason;
  switch (reason) {
    case R::Normal:
      return "Normal";
    case R::ProtoError:
      return "ProtoError";
    case R::Timeout:
      return "Timeout";
    case R::ResyncFailed:
      return "ResyncFailed";
    case R::HostShutdown:
      return "HostShutdown";
    case R::Kicked:
      return "Kicked";
    case R::FailClosedLocal:
      return "FailClosedLocal";
    case R::ResyncTimeout:
      return "ResyncTimeout";
    case R::ResyncHashMismatch:
      return "ResyncHashMismatch";
    case R::ResyncTooLarge:
      return "ResyncTooLarge";
  }
  return "Unknown";
}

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

const char* reject_name(mf3::core::RejectReason reason) noexcept {
  using mf3::core::RejectReason;
  switch (reason) {
    case RejectReason::ProtoMismatch:
      return "protocol version";
    case RejectReason::BuildMismatch:
      return "game build";
    case RejectReason::HookHashMismatch:
      return "hook set differs";
    case RejectReason::ModMismatch:
      return "mod set differs";
    case RejectReason::ServerFull:
      return "server full";
    case RejectReason::FailClosed:
      return "host fail-closed";
    case RejectReason::BadHandshake:
      return "bad handshake";
    case RejectReason::SaveMismatch:
      return "save differs";
    case RejectReason::SessionInProgress:
      return "session in progress";
  }
  return "?";
}

std::string rate_per_s(std::uint64_t bytes, std::uint64_t ms) {
  return number(ms == 0 ? 0 : bytes * 1000 / ms);
}

}  // namespace

std::string format_host_resync_summary(const mf3::net::HostResyncCompleted& done,
                                       std::uint64_t uncompressed_bytes) {
  const auto& t = done.timings;
  return "sync: host resync SUMMARY tid=" + number(done.transfer_id) +
         " total_ms=" + number(t.total_ms) + " capture_ms=" + number(t.capture_ms) +
         " transfer_ms=" + number(t.transfer_ms) + " await_ready_ms=" + number(t.await_ready_ms) +
         " host_load_ms=" + number(t.host_load_ms) + " read_ms=" + number(t.read_ms) +
         " sha_ms=" + number(t.sha_ms) + " compress_ms=" + number(t.compress_ms) +
         " polls=" + number(t.transfer_polls) + " chunks=" + number(t.chunks_sent) +
         " bytes=" + number(uncompressed_bytes) + " compressed=" + number(done.compressed_bytes) +
         " send_Bps=" + rate_per_s(done.compressed_bytes, t.transfer_ms) +
         " polls_per_s=" + rate_per_s(t.transfer_polls, t.transfer_ms) +
         " ready=" + number(done.ready_clients);
}

std::string format_client_resync_summary(const mf3::net::ClientResyncCompleted& done,
                                         std::uint64_t uncompressed_bytes) {
  const auto& t = done.timings;
  return "sync: client resync SUMMARY tid=" + number(done.transfer_id) +
         " total_ms=" + number(t.total_ms) + " receive_ms=" + number(t.receive_ms) +
         " load_ms=" + number(t.load_ms) + " wait_start_ms=" + number(t.wait_start_ms) +
         " decompress_ms=" + number(t.decompress_ms) + " sha_ms=" + number(t.sha_ms) +
         " write_ms=" + number(t.write_ms) + " chunks=" + number(t.chunks_received) +
         " bytes=" + number(uncompressed_bytes) + " compressed=" + number(done.compressed_bytes) +
         " recv_Bps=" + rate_per_s(done.compressed_bytes, t.receive_ms);
}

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
      sampler_(clock_,
               opt_.lua_bridge != nullptr ? opt_.lua_bridge->world_report_source() : nullptr,
               [this](std::string_view line) { env_.log(line); }),
      world_monitor_(WorldLifecycleConfig{.gone_timeout_ms = opt_.world_gone_timeout_ms,
                                          .max_silent_step_ms = 250,
                                          .save_grace_ms = 30'000}),
      gate_(encoder_, &classifier_),
      recorder_(1, 0) {
  mode_.store(opt_.mode, std::memory_order_release);
  if (opt_.lua_bridge != nullptr && opt_.lua_bridge->world_sums_guard_enabled()) {
    sampler_.set_world_clock([this]() { return env_.update_count(); });
  }
  if (opt_.lua_bridge != nullptr && opt_.lua_bridge->world_sums_enabled()) {
    LuaBridge* const bridge = opt_.lua_bridge;
    activity_executor_.emplace(hybrid_executor_, bridge->world_book(),
                               [bridge]() { return bridge->clock_ms(); });
  }
  install_control_handlers();
}

void SyncRuntime::install_control_handlers() noexcept {
  if (opt_.save_bridge_channel != nullptr) {
    opt_.save_bridge_channel->set_control_handlers(ResyncControlHandlers{
        .on_trigger = [this](std::string_view reason) { return request_manual_resync(reason); },
        .on_status = [this]() { return resync_status(); },
        .on_force_desync = [this]() { return request_force_desync(); },
    });
  }
}

SyncRuntime::~SyncRuntime() {
  if (opt_.save_bridge_channel != nullptr) {
    opt_.save_bridge_channel->clear_control_handlers();
  }
}

void SyncRuntime::set_state(RuntimeState next) noexcept {
  state_ = next;
  atomic_state_.store(next, std::memory_order_release);
}

mf3::sync::ICommandExecutor& SyncRuntime::active_executor() noexcept {
  if (activity_executor_) {
    return *activity_executor_;
  }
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

std::string SyncRuntime::request_manual_resync(std::string_view reason) noexcept {
  try {
    if (mode() != SyncMode::Host) return "ERR:not_host";
    if (opt_.save_provider == nullptr) return "ERR:no_save_provider";
    if (atomic_state_.load(std::memory_order_acquire) != RuntimeState::Running) {
      return "ERR:not_running";
    }
    if (in_resync_.load(std::memory_order_acquire)) return "ERR:resync_in_progress";
    const std::lock_guard lock(control_mutex_);
    if (opt_.manual_resync_cooldown_ms > 0 && last_resync_completed_ms_ && last_pump_ms_ &&
        *last_pump_ms_ >= *last_resync_completed_ms_ &&
        (*last_pump_ms_ - *last_resync_completed_ms_) < opt_.manual_resync_cooldown_ms) {
      return "ERR:cooldown";
    }
    if (pending_manual_resync_) return "ERR:already_queued";
    pending_manual_resync_ = true;
    pending_manual_resync_reason_ = reason.empty() ? std::string("manual") : std::string(reason);
    return "OK:queued";
  } catch (...) {
    return "ERR:exception";
  }
}

std::string SyncRuntime::request_force_desync() noexcept {
  try {
    if (!opt_.allow_force_desync) return "ERR:debug_disabled";
    if (atomic_state_.load(std::memory_order_acquire) != RuntimeState::Running) {
      return "ERR:not_running";
    }
    if (in_resync_.load(std::memory_order_acquire)) return "ERR:resync_in_progress";
    clock_.inject_one_shot_desync_offset(1);
    return "OK:armed";
  } catch (...) {
    return "ERR:exception";
  }
}

std::string SyncRuntime::resync_status() const noexcept {
  try {
    const RuntimeState st = atomic_state_.load(std::memory_order_acquire);
    const char* state_str = st == RuntimeState::WaitingForWorld ? "waiting"
                            : st == RuntimeState::Connecting    ? "connecting"
                            : st == RuntimeState::Running       ? "running"
                                                                : "stopped";
    const SyncMode role = mode();
    const char* role_str = role == SyncMode::Host       ? "host"
                           : role == SyncMode::Join     ? "join"
                           : role == SyncMode::Loopback ? "loopback"
                           : role == SyncMode::Menu     ? "menu"
                                                        : "off";
    const bool resyncing = in_resync_.load(std::memory_order_acquire);
    const std::lock_guard lock(control_mutex_);
    return std::string("state=") + state_str + " role=" + role_str +
           " provider=" + (opt_.save_provider != nullptr ? "1" : "0") +
           " resyncing=" + (resyncing ? "1" : "0") + " started=" + number(resync_started_count_) +
           " completed=" + number(resync_completed_count_) +
           " failed=" + number(resync_failed_count_);
  } catch (...) {
    return "state=error";
  }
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
  if (in_pump_) return;
  in_pump_ = true;
  try {
    if (state_ == RuntimeState::Stopped) watch_for_next_world(now);
    if (state_ == RuntimeState::WaitingForWorld) pump_world(now);
    if (state_ == RuntimeState::Connecting) pump_connecting(now);
    if (state_ == RuntimeState::Running) pump_running(now);
  } catch (...) {
    stop("exception in pump");
  }
  in_pump_ = false;
}

bool SyncRuntime::poll_handshake_hashes() {
  if (hashes_ready_) return true;
  if (opt_.hash_source == nullptr || mode() == SyncMode::Loopback) {
    hashes_ready_ = true;  // nothing to verify: zeros on both sides
    return true;
  }
  const HashPoll poll = opt_.hash_source->poll();
  switch (poll.state) {
    case HashPollState::Pending:
      if (!hashes_wait_logged_) {
        hashes_wait_logged_ = true;
        say("sync: waiting for the handshake digests (mods, save)");
      }
      return false;
    case HashPollState::Failed:
      stop("handshake digests: " + poll.error);  // fail-closed: no session without them
      return false;
    case HashPollState::Ready:
      break;
  }
  hashes_ = poll.hashes;
  hashes_ready_ = true;
  say("sync: handshake digests hook=" + short_hex(hashes_.hook_set) +
      " mods=" + short_hex(hashes_.mod_set) + " (" + number(hashes_.mod_count) + " mods, " +
      number(hashes_.dlc_count) + " dlc, " + number(hashes_.mod_file_count) + " files) save=" +
      (hashes_.save_verified ? short_hex(hashes_.save) : std::string("NOT VERIFIED (sync_save)")));
  return true;
}

// One line now and then while no session runs, with the inputs of the start gate (WorldWaitLog).
void SyncRuntime::report_wait(mf3::sync::TimeMs now, WorldWaitReason reason,
                              const WorldSnapshot& snap, std::optional<std::int64_t> counter) {
  WorldWaitInputs in;
  in.reason = reason;
  in.counter = counter;
  in.has_update_calls = snap.has_update_calls;
  in.update_calls = snap.update_calls;
  in.has_gui = opt_.lua_bridge != nullptr;
  in.gui_heartbeats = in.has_gui ? opt_.lua_bridge->gui_heartbeats() : 0U;
  if (auto line = wait_log_.observe(now, in)) say(*line);
}

// D-165: a world saved paused never opens the start gate by itself; ask for 1x once (and again
// a few times, with a pause between) while the GUI state is alive but the gate stays shut.
void SyncRuntime::assist_paused_start(mf3::sync::TimeMs now, bool waiting) {
  if (!opt_.unpause_to_start || opt_.lua_bridge == nullptr) return;
  if (!unpause_assist_.observe(now, waiting, opt_.lua_bridge->gui_heartbeats())) return;
  const bool queued = opt_.lua_bridge->enqueue_sim_control(0, false, 1);
  say("sync: unpause_to_start asks for 1x to start the session attempt=" +
      number(unpause_assist_.sends()) + (queued ? "" : " (queue full, not sent)"));
}

void SyncRuntime::pump_world(mf3::sync::TimeMs now) {
  // The world is there when its simulation counter can be read and, where the update
  // heartbeat is known (without Method A lifecycle), keeps being called: the counter
  // is readable during the load too.
  const WorldSnapshot snap = env_.world_snapshot();
  const auto counter = snap.update_count.has_value() ? snap.update_count : env_.update_count();
  if (!counter) {
    report_wait(now, WorldWaitReason::NoCounter, snap, counter);
    assist_paused_start(now, true);
    return;
  }
  if (snap.has_world_lifecycle && !snap.world_active) {
    report_wait(now, WorldWaitReason::LifecycleIdle, snap, counter);
    assist_paused_start(now, false);
    return;
  }
  if (snap.has_update_calls && !start_gate_.observe(now, snap.update_calls)) {
    report_wait(now, WorldWaitReason::NoUpdateStreak, snap, counter);
    assist_paused_start(now, true);
    return;
  }
  unpause_assist_.reset();
  if (mode() == SyncMode::Menu) {
    wait_log_.reset();
    static_cast<void>(adopt_menu_session());
    return;
  }
  if (!poll_handshake_hashes()) {
    report_wait(now, WorldWaitReason::HandshakeHashes, snap, counter);
    return;
  }
  wait_log_.reset();
  say("sync: world found, starting " +
      std::string(mode() == SyncMode::Loopback ? "loopback"
                  : mode() == SyncMode::Host   ? "host"
                                               : "join") +
      (snap.has_update_calls ? " update_calls=" + number(snap.update_calls) : std::string()));
  switch (mode()) {
    case SyncMode::Loopback:
      start_loopback();
      break;
    case SyncMode::Host:
      start_host();
      break;
    case SyncMode::Join:
      set_state(RuntimeState::Connecting);  // pump_connecting makes the (re)tries
      break;
    case SyncMode::Off:
    case SyncMode::Menu:
      stop("mode is off");
      break;
  }
}

mf3::net::HostConfig session_host_config(const SyncOptions& opt, const HandshakeHashes& hashes) {
  mf3::net::HostConfig c;
  if (opt.autosave && opt.autosave_idle_timeout_ms != 0) {
    c.idle_timeout_ms = std::max(c.idle_timeout_ms, opt.autosave_idle_timeout_ms);
  }
  c.game_build = opt.game_build;
  c.mf3_version = opt.mf3_version;
  // Without a hash source (tests) all three stay zero on both sides: nothing is verified.
  c.hook_set_sha256 = hashes.hook_set;
  c.mod_set_sha256 = hashes.mod_set;
  c.save_sha256 = hashes.save;
  c.world_session_nonce = 1;
  c.input_delay_ticks = opt.input_delay_ticks;
  c.max_lead_ticks = 8;
  c.state_sum_interval_ticks = opt.sum_interval_ticks;
  c.tick_rate_hz = opt.tick_rate_hz;
  c.max_clients = 1;
  c.sim_control_policy = opt.sim_control_policy;
  c.auto_resync_on_desync = (opt.save_provider != nullptr) && opt.auto_resync_on_desync;
  if (opt.max_cmd_data_bytes != 0) c.max_cmd_data_bytes = opt.max_cmd_data_bytes;
  return c;
}

mf3::net::ClientConfig session_client_config(const SyncOptions& opt,
                                             const HandshakeHashes& hashes) {
  mf3::net::ClientConfig cc;
  cc.game_build = opt.game_build;
  cc.mf3_version = opt.mf3_version;
  cc.player_name = "mf3";
  cc.hook_set_sha256 = hashes.hook_set;
  cc.mod_set_sha256 = hashes.mod_set;
  cc.save_sha256 = hashes.save;
  if (opt.autosave && opt.autosave_idle_timeout_ms != 0) {
    cc.idle_timeout_ms = std::max(cc.idle_timeout_ms, opt.autosave_idle_timeout_ms);
  }
  return cc;
}

namespace {

mf3::sync::SyncConfig make_sync_config(const SyncOptions& opt) noexcept {
  return mf3::sync::SyncConfig{.tick_map = {.steps_per_tick_1x = opt.steps_per_tick_1x},
                               .max_ticks_per_pump = 16,
                               .speed_dedupe_ms = opt.speed_dedupe_ms,
                               .report_executed = opt.cmd_timing};
}

}  // namespace

void SyncRuntime::start_loopback() {
  host_ = std::make_unique<mf3::net::LockstepHost>(session_host_config(opt_, hashes_));
  driver_ = std::make_unique<mf3::sync::SyncDriver>(
      std::make_unique<mf3::sync::HostPort>(*host_, 1, opt_.tick_rate_hz, opt_.sum_interval_ticks),
      gate_, active_executor(), clock_, sampler_, &recorder_, make_sync_config(opt_));
  begin_driver();
  set_state(RuntimeState::Running);
}

void SyncRuntime::start_host() {
  const bool resync_enabled = opt_.save_provider != nullptr;
  host_ = std::make_unique<mf3::net::LockstepHost>(session_host_config(opt_, hashes_),
                                                   opt_.save_provider, opt_.resync_sha256);
  driver_ = std::make_unique<mf3::sync::SyncDriver>(
      std::make_unique<mf3::sync::HostPort>(*host_, 1, opt_.tick_rate_hz, opt_.sum_interval_ticks,
                                            resync_enabled),
      gate_, active_executor(), clock_, sampler_, &recorder_, make_sync_config(opt_));
  attach_autosave();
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
  set_state(RuntimeState::Connecting);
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
  const mf3::net::ClientConfig cc = session_client_config(opt_, hashes_);
  const bool resync_enabled = opt_.save_provider != nullptr && opt_.resync_sha256 != nullptr;
  if (resync_enabled) {
    client_ = std::make_unique<mf3::net::LockstepClient>(std::move(stream), cc, opt_.save_provider,
                                                         opt_.resync_sha256);
  } else {
    client_ = std::make_unique<mf3::net::LockstepClient>(std::move(stream), cc);
  }
  if (!client_->start(now)) {
    stop("join: handshake could not start");
    return;
  }
  driver_ = std::make_unique<mf3::sync::SyncDriver>(
      std::make_unique<mf3::sync::ClientPort>(*client_, resync_enabled), gate_, active_executor(),
      clock_, sampler_, &recorder_, make_sync_config(opt_));
  attach_autosave();
  set_state(RuntimeState::Connecting);
}

bool SyncRuntime::adopt_menu_session() {
  if (opt_.menu_sessions == nullptr) {
    stop("sync=menu without a lobby");
    return false;
  }
  MenuSession session = opt_.menu_sessions->take_started_session();
  if (session.empty()) {
    if (opt_.menu_sessions->session_pending()) {
      if (!menu_wait_logged_) {
        menu_wait_logged_ = true;
        say("sync: world found, waiting for the lobby session to start");
      }
      return false;
    }
    // Single player: this world stays out of sync. The stop waits for the world to go, so a
    // lobby session started later is taken over by the next world only, never by this one.
    stop("world running without a started lobby session (single player)");
    return false;
  }
  const bool resync_enabled = opt_.save_provider != nullptr && opt_.resync_sha256 != nullptr;
  if (session.host) {
    host_ = std::move(session.host);
    mode_.store(SyncMode::Host, std::memory_order_release);
    driver_ = std::make_unique<mf3::sync::SyncDriver>(
        std::make_unique<mf3::sync::HostPort>(*host_, 1, opt_.tick_rate_hz, opt_.sum_interval_ticks,
                                              resync_enabled),
        gate_, active_executor(), clock_, sampler_, &recorder_, make_sync_config(opt_));
  } else {
    client_ = std::move(session.client);
    client_loaded_ = true;  // JOIN_READY went from the lobby
    mode_.store(SyncMode::Join, std::memory_order_release);
    if (client_->state() != mf3::net::ClientState::Running) {
      stop("lobby session is not running");
      return false;
    }
    driver_ = std::make_unique<mf3::sync::SyncDriver>(
        std::make_unique<mf3::sync::ClientPort>(*client_, resync_enabled), gate_, active_executor(),
        clock_, sampler_, &recorder_, make_sync_config(opt_));
  }
  say(std::string("sync: world found, lobby session taken over as ") + (host_ ? "host" : "join"));
  attach_autosave();
  begin_driver();
  set_state(RuntimeState::Running);
  return true;
}

bool SyncRuntime::autosave_possible() const noexcept {
  return opt_.autosave && opt_.intercept &&
         (mode() == SyncMode::Host || mode() == SyncMode::Join) &&
         opt_.save_bridge_channel != nullptr;
}

void SyncRuntime::attach_autosave() {
  if (!opt_.autosave) return;
  if (!autosave_possible()) {
    say("sync WARNING: autosave=1 needs sync=host|join, sync_intercept=1 and resync_provider=1; "
        "autosave stays local");
    return;
  }
  AutosaveWriterOptions writer_options;
  writer_options.tag = opt_.autosave_tag;
  writer_options.save_dir = opt_.autosave_save_dir;
  writer_options.verify_timeout = std::chrono::milliseconds(opt_.autosave_verify_timeout_ms);
  writer_options.log = [this](const std::string& line) { say(line); };
  autosave_writer_ = std::make_unique<SaveChannelAutosaveWriter>(
      *opt_.save_bridge_channel, store_,
      [this] {
        if (opt_.lua_bridge == nullptr) return true;
        const auto s = opt_.lua_bridge->stats();
        return s.pending == 0 && s.in_flight == 0;
      },
      std::move(writer_options));
  autosave_ =
      std::make_unique<mf3::sync::AutosaveController>(*autosave_writer_, opt_.autosave_config);
  driver_->set_autosave(autosave_.get());
  say("sync: synchronised autosave ON (the game's autosave is replaced by " +
      autosave_stem(1, opt_.autosave_tag) + "/" + autosave_stem(2, opt_.autosave_tag) +
      ", file check " + (opt_.autosave_save_dir.empty() ? "off" : "on") + ", min gap " +
      number(opt_.autosave_config.min_gap_ms / 1000) + " s, game " +
      (opt_.game_autosave_hooked ? std::string("autosave stopped before it starts (D-160)")
       : opt_.autosave_config.release_game_command ? std::string("command RELEASED (experimental)")
                                                   : std::string("command dropped")) +
      ", own timer " +
      (opt_.autosave_config.own_timer_ms != 0
           ? number(opt_.autosave_config.own_timer_ms / 1000) + " s"
           : std::string("off")) +
      ")");
}

void SyncRuntime::begin_driver() {
  driver_->begin();  // the gate intercepts from here
  begun_ = true;
  if (mode() != SyncMode::Loopback && !opt_.intercept) {
    // Shadow session: it ticks and compares sums, the player's commands run at once.
    gate_.set_mode(mf3::sync::GateMode::Passthrough);
  }
  clock_.set_apply_sim_state(mode() != SyncMode::Loopback && opt_.intercept);
  if (autosave_) gate_.set_save_handling(mf3::sync::SaveHandling::Synced);
  env_.world_nonce(1);
  say(std::string("sync: session running, gate=") +
      (gate_.mode() == mf3::sync::GateMode::Intercept ? "intercept" : "passthrough"));
}

void SyncRuntime::pump_connecting(mf3::sync::TimeMs now) {
  if (check_world_lifecycle(now)) return;
  if (mode() == SyncMode::Join && !client_) {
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
      if (const auto* rejected = std::get_if<mf3::net::HostClientRejected>(&ev)) {
        say("sync: client rejected, reason=" +
            number(static_cast<std::uint16_t>(rejected->reason)) + " (" +
            reject_name(rejected->reason) + ")");
      }
    }
    if (ready) {
      begin_driver();
      set_state(RuntimeState::Running);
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
    // The save is whatever the player loaded. The host accepted our digest, which equals its
    // own (all zero when the save is not verified), and JoinReady must repeat it.
    client_loaded_ = true;
    if (!client_->notify_save_loaded(hashes_.save, true)) stop("join: save notice failed");
  }
  if (client_->state() == mf3::net::ClientState::Running) {
    begin_driver();
    set_state(RuntimeState::Running);
  }
}

void SyncRuntime::publish_session_gate(bool resyncing) noexcept {
  if (opt_.lua_bridge == nullptr) return;
  opt_.lua_bridge->set_session_gate(resyncing ? SessionGate::Resync
                                    : gate_.mode() == mf3::sync::GateMode::Intercept
                                        ? SessionGate::Intercept
                                        : SessionGate::Inactive);
}

void SyncRuntime::pump_running(mf3::sync::TimeMs now) {
  if (check_world_lifecycle(now)) return;
  const bool resyncing = in_resync_.load(std::memory_order_acquire) ||
                         (host_ && host_->resync_in_progress()) ||
                         (client_ && (client_->state() == mf3::net::ClientState::Desynced ||
                                      client_->state() == mf3::net::ClientState::ResyncReceiving ||
                                      client_->state() == mf3::net::ClientState::ResyncLoading));
  publish_session_gate(resyncing);
  // The counter of a world that a resync has just loaded is unknown until its first script update;
  // a world loaded paused never has one, and then the session must keep pumping (a speed request is
  // the only way out of the pause). Only the pause that the session itself shows (clock_.paused())
  // is let through (D-136).
  if (!resyncing && !env_.update_count().has_value() && !clock_.paused()) {
    return;
  }
  if (host_) {
    bool trigger = false;
    std::string reason;
    bool in_cooldown = false;
    {
      const std::lock_guard lock(control_mutex_);
      last_pump_ms_ = now;
      if (pending_manual_resync_) {
        trigger = true;
        reason = std::move(pending_manual_resync_reason_);
        pending_manual_resync_ = false;
        pending_manual_resync_reason_.clear();
        if (opt_.manual_resync_cooldown_ms > 0 && last_resync_completed_ms_ &&
            now >= *last_resync_completed_ms_ &&
            now - *last_resync_completed_ms_ < opt_.manual_resync_cooldown_ms) {
          in_cooldown = true;
        }
      }
    }
    if (trigger) {
      if (in_cooldown) {
        say("sync: manual resync ignored (cooldown active) reason=" + reason);
      } else if (host_->resync_in_progress()) {
        say("sync: manual resync ignored (already in progress) reason=" + reason);
      } else if (const auto res = host_->start_resync(now); res.has_value()) {
        say("sync: manual resync triggered reason=" + reason + " tid=" + number(*res));
      } else {
        say("sync: manual resync failed to start reason=" + reason);
      }
    }
  } else {
    const std::lock_guard lock(control_mutex_);
    last_pump_ms_ = now;
  }

  driver_->pump(now);
  if (host_) {
    for (const auto& ev : host_->take_events()) {
      if (const auto* started = std::get_if<mf3::net::HostResyncStarted>(&ev)) {
        in_resync_.store(true, std::memory_order_release);
        {
          const std::lock_guard lock(control_mutex_);
          ++resync_started_count_;
        }
        resync_uncompressed_bytes_ = started->uncompressed_bytes;
        say("sync: host resync STARTED tid=" + number(started->transfer_id) + " start_tick=" +
            number(started->new_start_tick) + " bytes=" + number(started->uncompressed_bytes) +
            " peers=" + number(started->peer_count));
        driver_->observe(ev);
      } else if (const auto* done = std::get_if<mf3::net::HostResyncCompleted>(&ev)) {
        // docs/SAVE_PROVIDER.md §2 pkt 5: update world_nonce & clear baseline BEFORE observe/step.
        env_.world_nonce(done->new_world_session_nonce);
        clock_.clear_world_changed();
        driver_->observe(ev);
        if (opt_.lua_bridge != nullptr) {
          opt_.lua_bridge->clear_pending();
        }
        in_resync_.store(false, std::memory_order_release);
        {
          const std::lock_guard lock(control_mutex_);
          last_resync_completed_ms_ = now;
          ++resync_completed_count_;
        }
        say("sync: host resync COMPLETED tid=" + number(done->transfer_id) + " nonce=" +
            number(done->new_world_session_nonce) + " start_tick=" + number(done->new_start_tick) +
            " ready=" + number(done->ready_clients) +
            " dropped_cmds=" + number(done->dropped_commands));
        say(format_host_resync_summary(*done, resync_uncompressed_bytes_));
      } else if (const auto* aborted = std::get_if<mf3::net::HostResyncAborted>(&ev)) {
        driver_->observe(ev);
        if (!aborted->will_retry) {
          in_resync_.store(false, std::memory_order_release);
          const std::lock_guard lock(control_mutex_);
          ++resync_failed_count_;
        }
        say("sync: host resync ABORTED tid=" + number(aborted->transfer_id) +
            " attempt=" + number(aborted->attempt) + " retry=" + (aborted->will_retry ? "1" : "0") +
            " reason=" + disconnect_reason_name(aborted->reason) + "(" +
            number(static_cast<std::uint16_t>(aborted->reason)) + ")");
      } else {
        driver_->observe(ev);
        if (const auto* d = std::get_if<mf3::net::HostDesyncDetected>(&ev)) {
          say("sync: DESYNC tick=" + number(d->tick) + " lane=" + mf3::sync::lane_name(d->sum_id) +
              " auto_resync=" +
              ((opt_.save_provider != nullptr && opt_.auto_resync_on_desync) ? "1" : "0"));
        } else if (const auto* dc = std::get_if<mf3::net::HostClientDisconnected>(&ev)) {
          say("sync: client " + number(dc->client_id) +
              " disconnected reason=" + number(static_cast<std::uint16_t>(dc->reason)) +
              " name=" + disconnect_reason_name(dc->reason));
        } else if (const auto* cf = std::get_if<mf3::net::HostResyncClientFailed>(&ev)) {
          say("sync: host resync client failed tid=" + number(cf->transfer_id) +
              " client=" + number(cf->client_id) + " reason=" + disconnect_reason_name(cf->reason) +
              "(" + number(static_cast<std::uint16_t>(cf->reason)) + ")");
        }
      }
    }
  }
  if (client_) {
    for (const auto& ev : client_->take_events()) {
      if (const auto* started = std::get_if<mf3::net::ClientResyncStarted>(&ev)) {
        in_resync_.store(true, std::memory_order_release);
        {
          const std::lock_guard lock(control_mutex_);
          ++resync_started_count_;
        }
        resync_uncompressed_bytes_ = started->uncompressed_bytes;
        say("sync: client resync STARTED tid=" + number(started->transfer_id) +
            " start_tick=" + number(started->new_start_tick));
        driver_->observe(ev);
      } else if (const auto* done = std::get_if<mf3::net::ClientResyncCompleted>(&ev)) {
        // docs/SAVE_PROVIDER.md §2 pkt 5: update world_nonce & clear baseline BEFORE observe/step.
        env_.world_nonce(done->new_world_session_nonce);
        clock_.clear_world_changed();
        driver_->observe(ev);
        if (opt_.lua_bridge != nullptr) {
          opt_.lua_bridge->clear_pending();
        }
        in_resync_.store(false, std::memory_order_release);
        {
          const std::lock_guard lock(control_mutex_);
          last_resync_completed_ms_ = now;
          ++resync_completed_count_;
        }
        say("sync: client resync COMPLETED tid=" + number(done->transfer_id) + " nonce=" +
            number(done->new_world_session_nonce) + " start_tick=" + number(done->new_start_tick));
        say(format_client_resync_summary(*done, resync_uncompressed_bytes_));
      } else if (const auto* failed = std::get_if<mf3::net::ClientResyncFailed>(&ev)) {
        driver_->observe(ev);
        in_resync_.store(false, std::memory_order_release);
        {
          const std::lock_guard lock(control_mutex_);
          ++resync_failed_count_;
        }
        say("sync: client resync FAILED tid=" + number(failed->transfer_id) +
            " reason=" + disconnect_reason_name(failed->reason) + "(" +
            number(static_cast<std::uint16_t>(failed->reason)) + ")");
      } else {
        driver_->observe(ev);
        if (std::holds_alternative<mf3::net::ClientDisconnected>(ev)) {
          stop("host connection lost");
          return;
        }
      }
    }
  }
  for (const auto& ev : driver_->take_events()) handle(ev);
  if (state_ == RuntimeState::Stopped) return;
  in_resync_.store(driver_->state() == mf3::sync::SyncState::Resyncing, std::memory_order_release);
  if (opt_.lua_bridge != nullptr) {
    opt_.lua_bridge->set_paused(clock_.paused());
    static_cast<void>(opt_.lua_bridge->reap_timed_out_in_flight());
    for (const auto& outcome : opt_.lua_bridge->take_outcomes()) {
      if (!outcome.ok) {
        say("sync: lua replay FAILED job=" + number(outcome.job_id) +
            " tick=" + number(outcome.tick) + " type=" + number(outcome.cmd_type_id) +
            (outcome.detail.empty() ? std::string{} : " detail=" + outcome.detail));
      } else if (opt_.cmd_timing) {
        // tools/mf3_v1_report.py: the moment a remote command took effect in the game.
        say("sync: lua replay done job=" + number(outcome.job_id) +
            " tick=" + number(outcome.tick) + " client=" + number(outcome.client_id) +
            " seq=" + number(outcome.client_seq) + " type=" + number(outcome.cmd_type_id));
      }
    }
  }
  if (!in_resync_.load(std::memory_order_acquire) && clock_.world_changed()) {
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
  dumper_->submit(recorder_, "periodic", session_number_);
}

void SyncRuntime::dump_flight_now(std::string_view reason) noexcept {
  if (dumper_ == nullptr) return;
  dumper_->write_now(recorder_, reason, session_number_);
}

void SyncRuntime::handle(const mf3::sync::SyncEvent& event) {
  if (const auto* rejected = std::get_if<mf3::sync::CommandRejected>(&event)) {
    // It will not run anywhere. The callback of the tool that waits gets a failure
    // instead of hanging (DeferredStore::release_failed).
    const bool told = rejected->local_token != 0 && store_.release_failed(rejected->local_token);
    // tools/mf3_logdiff matches the prefix "command rejected".
    const std::string why =
        rejected->by_host
            ? " host_reason=" + std::string(mf3::core::to_string(rejected->host_reason))
            : " error=" + std::string(mf3::core::to_string(rejected->local_error));
    say(std::string("sync: command rejected token=") + number(rejected->local_token) +
        (rejected->by_host ? " by host" : " locally") + why + (told ? ", tool told" : ""));
  } else if (const auto* dropped = std::get_if<mf3::sync::CommandDropped>(&event)) {
    // The command runs nowhere (no peer gets it), so the worlds stay equal, but the action is
    // lost: every drop is logged. `cause=not_captured`: the Lua capture did not stage it (D-167).
    // tools/mf3_logdiff matches the prefix; a repeat summary (D-154) adds repeats= and in_ms=.
    const auto& drop = dropped->drop;
    std::string line = std::string("sync: command suppressed and not sent: ") +
                       drop_name(drop.reason) + " type=" + number(drop.type);
    if (drop.reason == mf3::sync::DropReason::EncodeFailed) {
      line += " error=" + std::string(mf3::core::to_string(drop.error));
      if (drop.error == mf3::core::Errc::NotFound) line += " cause=not_captured";
      if (auto note = encoder_.take_refusal_note(drop.type)) line += " " + *note;
    }
    if (drop.reason == mf3::sync::DropReason::UnsupportedSpeed) {
      line += " speedup=" + std::to_string(drop.speedup);
    }
    if (dropped->repeat_ms != 0) {
      line += " repeats=" + number(drop.repeats) + " in_ms=" + number(dropped->repeat_ms);
    }
    say(line);
  } else if (const auto* failed = std::get_if<mf3::sync::ExecFailed>(&event)) {
    say("sync: exec failed tick=" + number(failed->tick) + " client=" + number(failed->client_id) +
        " seq=" + number(failed->client_seq));
  } else if (const auto* done = std::get_if<mf3::sync::CommandExecuted>(&event)) {
    // tools/mf3_v1_report.py pairs these lines of two peers by (client, seq, tick).
    say("sync: cmd exec tick=" + number(done->tick) + " client=" + number(done->client_id) +
        " seq=" + number(done->client_seq) +
        " kind=" + number(static_cast<std::uint16_t>(done->kind)) +
        " local=" + (done->local ? "1" : "0") + " ok=" + (done->ok ? "1" : "0") +
        (done->wait_ms ? " wait_ms=" + number(*done->wait_ms) : std::string{}));
  } else if (const auto* save = std::get_if<mf3::sync::AutosaveEvent>(&event)) {
    const char* outcome = save->outcome == mf3::sync::AutosaveOutcome::Saved      ? "saved"
                          : save->outcome == mf3::sync::AutosaveOutcome::Failed   ? "FAILED"
                          : save->outcome == mf3::sync::AutosaveOutcome::TimedOut ? "TIMED OUT"
                                                                                  : "skipped";
    say(std::string("sync: autosave ") + outcome +
        " reason=" + mf3::sync::skip_reason_name(save->reason) + " slot=" + number(save->slot) +
        " seq=" + number(save->save_seq) + " tick=" + number(save->tick) +
        " took_ms=" + number(save->elapsed_ms));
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
      " passed_local_event=" + number(g.passed_local_event) +
      " game_autosaves_taken=" + number(g.game_autosaves_taken) + " other_thread=" +
      number(classifier_.other_thread_calls()) + " deferred taken=" + number(d.taken) +
      " released=" + number(d.released) + " pending=" + number(store_.pending()) +
      " drift=" + drift + " remote_refused=" + number(refused));
  if (opt_.lua_bridge != nullptr) {
    const auto ls = opt_.lua_bridge->stats();
    say("lua bridge status: staged=" + number(ls.staged) +
        " consumed=" + number(ls.stage_consumed) + " enqueued=" + number(ls.enqueued) +
        " ok=" + number(ls.replayed_ok) + " fail=" + number(ls.replayed_fail) +
        " timeout=" + number(ls.replayed_timeout) + " late_ack=" + number(ls.late_acks) +
        " pending=" + number(ls.pending) + " inflight=" + number(ls.in_flight) +
        " gui_hb=" + number(opt_.lua_bridge->gui_heartbeats()));
    // Only when something was staged or missed: shows whether the staging thread and the Add
    // thread agree (docs/SYNC_DESIGN.md §11, config stage_match).
    if (ls.staged != 0 || ls.stage_misses != 0) {
      say("lua bridge stage: mismatch=" + number(ls.stage_mismatches) +
          " miss=" + number(ls.stage_misses) + " cross_thread=" + number(ls.stage_cross_thread) +
          " expired=" + number(ls.stage_expired) + " last_staged tid=" +
          number(ls.last_staged_thread) + " fp=" + hex64(ls.last_staged_fingerprint) +
          " last_taken tid=" + number(ls.last_taken_thread) + " from_tid=" +
          number(ls.last_taken_from_thread) + " fp=" + hex64(ls.last_taken_fingerprint) +
          " last_miss tid=" + number(ls.last_miss_thread));
    }
  }
  if (autosave_) log_autosave_status(now);
  if (opt_.save_bridge_channel != nullptr) {
    const auto rs = opt_.save_bridge_channel->stats();
    say("resync lua status: hellos=" + number(rs.lua_hellos) + " polls=" + number(rs.lua_polls));
  }
}

void SyncRuntime::log_autosave_status(mf3::sync::TimeMs now) {
  const auto last = autosave_->last_request();
  const std::string age =
      last && now >= *last ? number((now - *last) / 1000) + " s" : std::string("-");
  say("autosave status: game_requests=" + number(autosave_->requests()) +
      " saves_started=" + number(autosave_->saves_started()) + " last_request_ago=" + age +
      " game_saves_released=" + number(autosave_->game_saves_released()) +
      " game_saves_dropped=" + number(autosave_->game_saves_dropped()) + " game_saves_held=" +
      number(autosave_->game_saves_held()) + " timer_orders=" + number(autosave_->timer_orders()) +
      " deferred_discarded=" + number(store_.stats().discarded));
  // By default the game's own command is dropped and the game stops ordering (D-104): silence is
  // expected and the host's timer orders the saves. With the AutoSave hook (D-160) and in the
  // experimental release mode (D-103) the game keeps asking, so a silent game is a finding: say
  // so once per silence.
  const mf3::sync::TimeMs interval = opt_.autosave_config.min_gap_ms * 2;
  const bool game_keeps_asking =
      opt_.game_autosave_hooked || opt_.autosave_config.release_game_command;
  const bool silent = game_keeps_asking && last && autosave_->saves_started() != 0 &&
                      now >= *last && now - *last > interval * 3 + kStatusEveryMs;
  if (silent && !autosave_silence_warned_) {
    autosave_silence_warned_ = true;
    say("autosave WARNING: the game has not requested an autosave for " + age + " (interval " +
        number(interval / 1000) +
        " s) although this peer saved: the game's own autosave "
        "may be stuck for another reason; the host's own timer orders the saves "
        "(docs/AUTOSAVE_DESIGN.md section 9)");
  } else if (!silent) {
    autosave_silence_warned_ = false;
  }
}

std::optional<WorldExitReason> SyncRuntime::observe_world(mf3::sync::TimeMs now,
                                                          const WorldSnapshot& snap,
                                                          bool resyncing) {
  const std::uint64_t gui_hb = opt_.lua_bridge != nullptr ? opt_.lua_bridge->gui_heartbeats() : 0U;
  const bool explicit_exit =
      opt_.lua_bridge != nullptr && opt_.lua_bridge->consume_world_exit_request();
  // A save blocks the UI thread: a local one and a synchronised one alike get the grace period.
  const std::uint64_t local_saves = local_saves_total() - local_saves_baseline_;
  return world_monitor_.observe(now, snap, gui_hb, local_saves, explicit_exit, resyncing);
}

std::uint64_t SyncRuntime::local_saves_total() {
  return gate_.stats().passed_local + (autosave_ ? autosave_->saves_started() : 0U);
}

bool SyncRuntime::check_world_lifecycle(mf3::sync::TimeMs now) {
  const bool resyncing = in_resync_.load(std::memory_order_acquire) ||
                         (host_ && host_->resync_in_progress()) ||
                         (client_ && (client_->state() == mf3::net::ClientState::Desynced ||
                                      client_->state() == mf3::net::ClientState::ResyncReceiving ||
                                      client_->state() == mf3::net::ClientState::ResyncLoading));
  const auto exit_reason = observe_world(now, env_.world_snapshot(), resyncing);
  if (!exit_reason) {
    return false;
  }
  stop(std::string("world changed or exited (") + world_exit_reason_name(*exit_reason) + ")",
       /*world_unloaded=*/true);
  return true;
}

void SyncRuntime::watch_for_next_world(mf3::sync::TimeMs now) {
  const WorldSnapshot snap = env_.world_snapshot();
  if (snap.has_world_lifecycle) {
    if (!world_gone_) {
      const auto reason = observe_world(now, snap, /*resyncing=*/false);
      if (!reason) return;
      world_gone_ = true;
      start_gate_.reset();
      say(std::string("sync: the world of the stopped session is gone (") +
          world_exit_reason_name(*reason) + ")");
    }
    const bool new_gen = !stopped_world_generation_.has_value() ||
                         snap.world_generation != *stopped_world_generation_;
    const auto counter = snap.update_count.has_value() ? snap.update_count : env_.update_count();
    if (snap.world_active && new_gen && counter &&
        (!snap.has_update_calls || start_gate_.observe(now, snap.update_calls))) {
      rearm();
      return;
    }
    assist_paused_start(now, snap.world_active && new_gen);  // D-165: a next world saved paused
    return;
  }
  if (!snap.has_update_calls) return;  // one world cannot be told from the next
  if (!world_gone_) {
    // Stopped for another reason: the world of that session is still loaded.
    const auto reason = observe_world(now, snap, /*resyncing=*/false);
    if (!reason) return;
    world_gone_ = true;
    start_gate_.reset();
    say(std::string("sync: the world of the stopped session is gone (") +
        world_exit_reason_name(*reason) + ")");
  }
  if (env_.update_count() && start_gate_.observe(now, snap.update_calls)) {
    rearm();
    return;
  }
  assist_paused_start(now, true);  // D-165: a next world saved paused
}

// Drops what the stopped session left (stop() has shut it down) and waits for a world again.
void SyncRuntime::rearm() {
  driver_.reset();  // before the session objects it refers to
  host_.reset();
  client_.reset();
  listener_.reset();
  client_loaded_ = false;
  begun_ = false;
  mode_.store(opt_.mode, std::memory_order_release);  // sync=menu: Menu again until a lobby session
  menu_wait_logged_ = false;
  connect_attempts_ = 0;
  next_attempt_.reset();
  last_status_.reset();
  next_flight_dump_.reset();
  ++session_number_;  // the next session writes its own flight files (flight_<pid>_s<N>)
  last_tick_.reset();
  recorder_ = mf3::sync::FlightRecorder(1, 0);
  clock_.reset();
  world_monitor_.reset();
  world_gone_ = false;
  stopped_world_generation_.reset();
  local_saves_baseline_ = local_saves_total();
  if (opt_.lua_bridge != nullptr) {
    opt_.lua_bridge->clear_pending();
    static_cast<void>(opt_.lua_bridge->consume_world_exit_request());
  }
  {
    const std::lock_guard lock(control_mutex_);
    pending_manual_resync_ = false;
    pending_manual_resync_reason_.clear();
    last_resync_completed_ms_.reset();
  }
  install_control_handlers();
  say("sync: a new world is running, starting a new session");
  set_state(RuntimeState::WaitingForWorld);
}

void SyncRuntime::stop(std::string_view reason, bool world_unloaded) noexcept {
  if (state_ == RuntimeState::Stopped) return;
  set_state(RuntimeState::Stopped);
  in_resync_.store(false, std::memory_order_release);
  world_gone_ = world_unloaded;
  const WorldSnapshot stop_snap = env_.world_snapshot();
  if (stop_snap.has_world_lifecycle) {
    stopped_world_generation_ = stop_snap.world_generation;
  } else {
    stopped_world_generation_.reset();
  }
  world_monitor_.reset();
  start_gate_.reset();
  wait_log_.reset();
  unpause_assist_.reset();
  try {
    local_saves_baseline_ = local_saves_total();
    if (driver_) last_tick_ = driver_->last_completed_tick();
    clock_.set_apply_sim_state(false);
    if (opt_.save_bridge_channel != nullptr) {
      opt_.save_bridge_channel->clear_control_handlers();
    }
    gate_.set_mode(mf3::sync::GateMode::Passthrough);
    gate_.set_save_handling(mf3::sync::SaveHandling::Local);
    publish_session_gate(false);  // the gate passes everything through now: Inactive
    if (autosave_) autosave_->cancel();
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
    if (dumper_ != nullptr) dumper_->submit(recorder_, reason, session_number_);
  } catch (...) {  // NOLINT(bugprone-empty-catch): shutting down anyway
  }
}

}  // namespace mf3::bridge
