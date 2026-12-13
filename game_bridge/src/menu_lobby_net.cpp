#include "mf3/bridge/menu_lobby_net.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/net/session.hpp"
#include "mf3/net/tcp_transport.hpp"

namespace mf3::bridge {

namespace {

using mf3::core::ClientId;
using mf3::core::DisconnectReason;
using mf3::core::Hash256;
using mf3::core::ITransport;
using mf3::core::RejectReason;
using mf3::core::Result;
using mf3::net::TimeMs;

// At most this many connections are taken from the listener in one pump step.
constexpr int kMaxAcceptsPerPump = 8;

std::string_view reason_name(DisconnectReason r) noexcept {
  switch (r) {
    case DisconnectReason::Normal:
      return "NORMAL";
    case DisconnectReason::ProtoError:
      return "PROTO_ERROR";
    case DisconnectReason::Timeout:
      return "TIMEOUT";
    case DisconnectReason::ResyncFailed:
      return "RESYNC_FAILED";
    case DisconnectReason::HostShutdown:
      return "HOST_SHUTDOWN";
    case DisconnectReason::Kicked:
      return "KICKED";
    case DisconnectReason::FailClosedLocal:
      return "FAIL_CLOSED_LOCAL";
    case DisconnectReason::ResyncTimeout:
      return "RESYNC_TIMEOUT";
    case DisconnectReason::ResyncHashMismatch:
      return "RESYNC_HASH_MISMATCH";
    case DisconnectReason::ResyncTooLarge:
      return "RESYNC_TOO_LARGE";
  }
  return "UNKNOWN";
}

std::string_view reason_name(RejectReason r) noexcept {
  switch (r) {
    case RejectReason::ProtoMismatch:
      return "PROTO_MISMATCH";
    case RejectReason::BuildMismatch:
      return "BUILD_MISMATCH";
    case RejectReason::HookHashMismatch:
      return "HOOK_HASH_MISMATCH";
    case RejectReason::ModMismatch:
      return "MOD_MISMATCH";
    case RejectReason::ServerFull:
      return "SERVER_FULL";
    case RejectReason::FailClosed:
      return "FAIL_CLOSED";
    case RejectReason::BadHandshake:
      return "BAD_HANDSHAKE";
    case RejectReason::SaveMismatch:
      return "SAVE_MISMATCH";
    case RejectReason::SessionInProgress:
      return "SESSION_IN_PROGRESS";
  }
  return "UNKNOWN";
}

std::string with_message(std::string_view code, std::string_view message) {
  std::string out(code);
  if (!message.empty()) {
    out += ": ";
    out += message;
  }
  return out;
}

class TcpLobbyTransport final : public ILobbyTransport {
 public:
  explicit TcpLobbyTransport(std::uint32_t connect_timeout_ms)
      : connect_timeout_ms_(connect_timeout_ms) {}

  Result<void> listen(std::uint16_t port) override {
    close_listener();
    auto bound = mf3::net::TcpListener::bind("", port);
    if (!bound) {
      return mf3::core::fail(bound.error());
    }
    listener_ = std::move(*bound);
    return {};
  }

  std::optional<std::unique_ptr<ITransport>> accept() override {
    if (!listener_) {
      return std::nullopt;
    }
    auto accepted = listener_->accept();
    if (!accepted) {
      return std::nullopt;
    }
    std::optional<std::unique_ptr<mf3::net::TcpStream>>& maybe = *accepted;
    if (!maybe.has_value()) {
      return std::nullopt;
    }
    return std::unique_ptr<ITransport>(std::move(*maybe));
  }

  [[nodiscard]] std::uint16_t local_port() const override {
    return listener_ ? listener_->local_port() : std::uint16_t{0};
  }

  void close_listener() override { listener_.reset(); }

  Result<std::unique_ptr<ITransport>> connect(std::string_view address,
                                              std::uint16_t port) override {
    auto stream = mf3::net::TcpStream::connect(address, port, connect_timeout_ms_);
    if (!stream) {
      return mf3::core::fail(stream.error());
    }
    return std::unique_ptr<ITransport>(std::move(*stream));
  }

 private:
  std::uint32_t connect_timeout_ms_;
  std::unique_ptr<mf3::net::TcpListener> listener_;
};

}  // namespace

std::unique_ptr<ILobbyTransport> make_tcp_lobby_transport(std::uint32_t connect_timeout_ms) {
  return std::make_unique<TcpLobbyTransport>(connect_timeout_ms);
}

NetMenuLobby::NetMenuLobby(std::unique_ptr<ILobbyTransport> transport, Options options)
    : transport_(std::move(transport)), opts_(std::move(options)) {
  if (opts_.run_thread) {
    thread_ = std::thread([this] { thread_main(); });
  }
}

NetMenuLobby::~NetMenuLobby() {
  stop_.store(true);
  if (thread_.joinable()) {
    thread_.join();
  }
  leave();
}

TimeMs NetMenuLobby::now() const {
  if (opts_.clock) {
    return opts_.clock();
  }
  const auto t = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<TimeMs>(std::chrono::duration_cast<std::chrono::milliseconds>(t).count());
}

void NetMenuLobby::thread_main() {
  while (!stop_.load()) {
    pump_once(now());
    std::this_thread::sleep_for(std::chrono::milliseconds(opts_.pump_interval_ms));
  }
}

bool NetMenuLobby::busy() const { return phase_ != Phase::Idle && phase_ != Phase::Closed; }

void NetMenuLobby::reset_locked() {
  ++generation_;
  if (transport_) {
    transport_->close_listener();
  }
  host_.reset();
  host_save_source_.reset();
  client_.reset();
  roster_.clear();
  phase_ = Phase::Idle;
  role_ = Role::None;
  error_.reset();
  pending_job_ = Job{};
  self_name_.clear();
  params_ = HostParams{};
  manifest_.reset();
  self_ready_ = false;
  self_loaded_ = false;
  start_requested_ = false;
  session_start_ = false;
  handed_off_ = false;
  save_hash_ = Hash256{};
  pending_status_.reset();
  ready_sent_ = false;
  seen_lobby_rev_ = 0;
  save_name_.clear();
  host_save_hash_ = Hash256{};
  local_save_hash_.reset();
  local_hash_done_ = false;
  save_stored_name_.clear();
  save_auto_requested_ = false;
  change_save_name_.reset();
  change_manifest_.reset();
  change_error_.reset();
}

void NetMenuLobby::close_locked(std::string code, std::string detail) {
  ++generation_;
  if (transport_) {
    transport_->close_listener();
  }
  if (host_ && !handed_off_) {
    host_->shutdown("lobby closed");
  }
  host_.reset();
  if (client_ && !handed_off_) {
    client_->disconnect();
  }
  client_.reset();
  pending_job_ = Job{};
  phase_ = Phase::Closed;
  error_ = LobbyError{std::move(code), std::move(detail)};
}

std::optional<LobbyError> NetMenuLobby::host(const HostParams& params,
                                             const mf3::core::ModSyncManifest& manifest) {
  const std::lock_guard lock(mutex_);
  if (busy()) {
    return LobbyError{"busy", "a session is already open"};
  }
  if (params.save_name.empty()) {
    return LobbyError{"bad_request", "save_name"};
  }
  if (!transport_) {
    return LobbyError{"NET_UNAVAILABLE", ""};
  }
  reset_locked();
  if (auto bound = transport_->listen(params.port); !bound) {
    return LobbyError{"port_in_use", std::to_string(params.port)};
  }
  role_ = Role::Host;
  phase_ = Phase::Hosting;
  params_ = params;
  self_name_ = params.name;
  manifest_ = manifest;
  manifest_rev_ += 1;
  pending_job_ = Job{.kind = Job::Kind::HostHash,
                     .generation = generation_,
                     .save_name = params.save_name,
                     .address = {},
                     .port = 0,
                     .expected = {}};
  return std::nullopt;
}

std::optional<LobbyError> NetMenuLobby::join(const std::string& name, const std::string& address,
                                             std::uint16_t port) {
  const std::lock_guard lock(mutex_);
  if (busy()) {
    return LobbyError{"busy", "a session is already open"};
  }
  if (name.empty() || name.size() > mf3::core::kMaxPlayerName) {
    return LobbyError{"bad_request", "name"};
  }
  if (address.empty() || port == 0) {
    return LobbyError{"bad_request", address.empty() ? "address" : "port"};
  }
  if (!transport_) {
    return LobbyError{"NET_UNAVAILABLE", ""};
  }
  reset_locked();
  role_ = Role::Join;
  phase_ = Phase::Connecting;
  self_name_ = name;
  pending_job_ = Job{.kind = Job::Kind::Connect,
                     .generation = generation_,
                     .save_name = {},
                     .address = address,
                     .port = port,
                     .expected = {}};
  return std::nullopt;
}

void NetMenuLobby::leave() {
  const std::lock_guard lock(mutex_);
  if (host_ && !handed_off_) {
    host_->shutdown("host left the lobby", now());
  }
  if (client_ && !handed_off_) {
    client_->disconnect();
  }
  reset_locked();
}

void NetMenuLobby::push_lobby_details_locked() {
  if (host_) {
    host_->set_lobby_details(
        {.host_name = params_.name, .save_name = params_.save_name, .host_ready = self_ready_});
  }
}

void NetMenuLobby::set_ready(bool ready) {
  const std::lock_guard lock(mutex_);
  if (role_ == Role::None || start_requested_) {
    return;
  }
  if (self_ready_ != ready) {
    self_ready_ = ready;
    ready_sent_ = false;
  }
  if (role_ == Role::Host) {
    push_lobby_details_locked();
  } else {
    flush_join_marks_locked();
  }
}

void NetMenuLobby::report_mod_status(const mf3::core::ModSyncStatus& status) {
  const std::lock_guard lock(mutex_);
  if (role_ != Role::Join || start_requested_) {
    return;
  }
  pending_status_ = status;
  flush_join_marks_locked();
}

// Sends the join's latest status and ready mark once the client is in the lobby; until then they
// wait in pending_status_ / ready_sent_.
void NetMenuLobby::flush_join_marks_locked() {
  if (!client_ || handed_off_ || client_->state() != mf3::net::ClientState::Lobby ||
      client_->mod_manifest() == nullptr) {
    return;
  }
  if (pending_status_) {
    if (client_->send_mod_status(*pending_status_)) {
      pending_status_.reset();
    }
  }
  if (!ready_sent_) {
    if (client_->send_lobby_ready(self_ready_)) {
      ready_sent_ = true;
    }
  }
}

std::optional<LobbyError> NetMenuLobby::start() {
  const std::lock_guard lock(mutex_);
  if (role_ != Role::Host || phase_ != Phase::Lobby || !host_) {
    return LobbyError{"NOT_READY", "not hosting a lobby"};
  }
  if (change_save_name_) {
    return LobbyError{"NOT_READY", "save change"};
  }
  if (roster_.empty()) {
    return LobbyError{"NOT_READY", "no players"};
  }
  for (const auto& [id, peer] : roster_) {
    if (host_->lobby_ready_mark(id) != std::optional<bool>{true}) {
      return LobbyError{"NOT_READY", peer.name};
    }
  }
  if (!host_->lobby_ready()) {
    return LobbyError{"NOT_READY", "mods"};
  }
  if (auto started = host_->lobby_start(now()); !started) {
    return LobbyError{"NOT_READY", "mods"};
  }
  start_requested_ = true;
  phase_ = Phase::Loading;
  return std::nullopt;
}

void NetMenuLobby::loaded() {
  const std::lock_guard lock(mutex_);
  if (!start_requested_ || self_loaded_) {
    return;
  }
  if (role_ == Role::Host) {
    self_loaded_ = true;
    update_host_session_start_locked();
    return;
  }
  if (role_ == Role::Join && client_ && !handed_off_) {
    self_loaded_ = true;
    const bool ok = local_save_hash_.has_value() && *local_save_hash_ == host_save_hash_;
    const Hash256 hash = local_save_hash_.value_or(Hash256{});
    (void)client_->notify_save_loaded(hash, ok);
  }
}

std::optional<LobbyError> NetMenuLobby::kick(std::uint32_t id) {
  const std::lock_guard lock(mutex_);
  if (role_ != Role::Host || phase_ != Phase::Lobby || start_requested_ || !host_ || handed_off_) {
    return LobbyError{"bad_request", "not in a lobby"};
  }
  if (!roster_.contains(id) ||
      !host_->kick(id, DisconnectReason::Kicked, "kicked by the host", now())) {
    return LobbyError{"bad_request", "player"};
  }
  roster_.erase(id);
  return std::nullopt;
}

std::optional<LobbyError> NetMenuLobby::change_save(const std::string& save_name,
                                                    const mf3::core::ModSyncManifest& manifest) {
  const std::lock_guard lock(mutex_);
  if (role_ != Role::Host || phase_ != Phase::Lobby || start_requested_ || !host_ || handed_off_) {
    return LobbyError{"bad_request", "not in a lobby"};
  }
  if (save_name.empty()) {
    return LobbyError{"bad_request", "save_name"};
  }
  change_save_name_ = save_name;
  change_manifest_ = manifest;
  change_error_.reset();
  self_ready_ = false;  // the host marks itself ready again for the new save
  push_lobby_details_locked();
  pending_job_ = Job{.kind = Job::Kind::HostChangeHash,
                     .generation = generation_,
                     .save_name = save_name,
                     .address = {},
                     .port = 0,
                     .expected = {}};
  return std::nullopt;
}

void NetMenuLobby::apply_save_change_locked(const std::string& save_name,
                                            std::optional<Hash256> hash, TimeMs now_ms) {
  if (!change_save_name_ || *change_save_name_ != save_name || !change_manifest_) {
    return;  // a newer change replaced this one; its own job follows
  }
  const std::string name = *change_save_name_;
  const mf3::core::ModSyncManifest manifest = *change_manifest_;
  change_save_name_.reset();
  change_manifest_.reset();
  if (role_ != Role::Host || phase_ != Phase::Lobby || start_requested_ || !host_ || handed_off_) {
    return;
  }
  if (!hash) {
    change_error_ = LobbyError{"save_unreadable", name};
    return;
  }
  // The new source is attached before the old one goes: set_lobby_save() cancels the transfers
  // that read the old save.
  std::unique_ptr<mf3::core::ILobbySaveSource> source =
      opts_.lobby_save_source ? opts_.lobby_save_source(name, *hash) : nullptr;
  // The details first: the LOBBY_STATE that set_lobby_save() sends names the new save.
  host_->set_lobby_details({.host_name = params_.name, .save_name = name, .host_ready = false});
  if (auto changed = host_->set_lobby_save(*hash, manifest, now_ms); !changed) {
    change_error_ = changed.error() == mf3::core::Errc::OutOfOrder
                        ? LobbyError{"NOT_READY", "players outside the lobby"}
                        : LobbyError{"MANIFEST_TOO_LARGE", ""};
    push_lobby_details_locked();  // the old save stays selected
    return;
  }
  host_->set_lobby_save_source(source.get());
  host_save_source_ = std::move(source);
  save_hash_ = *hash;
  params_.save_name = name;
  manifest_ = manifest;
  manifest_rev_ += 1;
  for (auto& entry : roster_) {
    entry.second.status.reset();  // the joins check their mods and save again
  }
  push_lobby_details_locked();
}

std::optional<LobbyError> NetMenuLobby::fetch_save() {
  const std::lock_guard lock(mutex_);
  return request_save_locked(true, now());
}

std::optional<LobbyError> NetMenuLobby::request_save_locked(bool manual, TimeMs now_ms) {
  if (role_ != Role::Join || phase_ != Phase::Lobby || start_requested_ || !client_ ||
      handed_off_) {
    return LobbyError{"bad_request", "not in a lobby"};
  }
  if (opts_.lobby_save_sink == nullptr || opts_.lobby_save_sha256 == nullptr) {
    return LobbyError{"bad_request", "save transfer"};
  }
  if (!local_hash_done_) {
    return LobbyError{"busy", "save check"};
  }
  if (local_save_hash_ && *local_save_hash_ == host_save_hash_) {
    return LobbyError{"bad_request", "save matches"};
  }
  const auto running = client_->lobby_save_progress().state;
  if (running == mf3::net::LobbySaveProgress::State::Requested ||
      running == mf3::net::LobbySaveProgress::State::Receiving) {
    return LobbyError{"busy", "save transfer"};
  }
  if (!manual && save_auto_requested_) {
    return std::nullopt;  // once per host save; a retry is the player's
  }
  save_auto_requested_ = true;
  opts_.lobby_save_sink->set_save_name(save_name_);
  client_->set_lobby_save_sink(opts_.lobby_save_sink, opts_.lobby_save_sha256);
  if (auto requested = client_->request_lobby_save(now_ms); !requested) {
    return LobbyError{"bad_request", "save transfer"};
  }
  return std::nullopt;
}

void NetMenuLobby::update_host_session_start_locked() {
  if (role_ != Role::Host || !start_requested_ || session_start_ || !self_loaded_) {
    return;
  }
  for (const auto& entry : roster_) {
    if (!entry.second.loaded) {
      return;
    }
  }
  session_start_ = true;
  phase_ = Phase::Started;
}

IMenuLobbyNet::State NetMenuLobby::state() const {
  const std::lock_guard lock(mutex_);
  State st;
  switch (phase_) {
    case Phase::Idle:
      st.phase = "idle";
      break;
    case Phase::Hosting:
      st.phase = "hosting";
      break;
    case Phase::Connecting:
      st.phase = "connecting";
      break;
    case Phase::Lobby:
      st.phase = "lobby";
      break;
    case Phase::Loading:
      st.phase = "loading";
      break;
    case Phase::Started:
      st.phase = "started";
      break;
    case Phase::Closed:
      st.phase = "closed";
      break;
  }
  if (role_ == Role::Host) {
    st.role = "host";
  } else if (role_ == Role::Join) {
    st.role = "join";
  }
  st.error = error_;
  st.start_requested = start_requested_;
  st.session_start = session_start_;

  if (role_ == Role::Host) {
    st.save_name = params_.save_name;
    st.save_changing = change_save_name_.has_value();
    st.save_change_error = change_error_;
    st.manifest = manifest_;
    st.manifest_rev = manifest_rev_;
    Player self;
    self.name = self_name_;
    self.ready = self_ready_;
    self.loaded = self_loaded_;
    self.self = true;
    st.players.push_back(std::move(self));
    for (const auto& [id, peer] : roster_) {
      Player p;
      p.id = id;
      p.name = peer.name;
      p.loaded = peer.loaded;
      p.mod_status = peer.status;
      if (host_ && !handed_off_) {
        p.ready = host_->lobby_ready_mark(id).value_or(false);
        if (const auto rtt = host_->client_rtt_ms(id); rtt && *rtt > 0) {
          p.ping_ms = *rtt;
        }
      }
      st.players.push_back(std::move(p));
    }
    return st;
  }

  if (role_ == Role::Join) {
    st.save_name = save_name_;
    if (local_hash_done_) {
      st.save_match =
          local_save_hash_ && *local_save_hash_ == host_save_hash_ ? "match" : "mismatch";
    }
    st.save_stored_name = save_stored_name_;
    if (client_ && !handed_off_) {
      const mf3::net::LobbySaveProgress& p = client_->lobby_save_progress();
      switch (p.state) {
        case mf3::net::LobbySaveProgress::State::Idle:
          break;
        case mf3::net::LobbySaveProgress::State::Requested:
          st.save_transfer.state = "requested";
          break;
        case mf3::net::LobbySaveProgress::State::Receiving:
          st.save_transfer.state = "receiving";
          break;
        case mf3::net::LobbySaveProgress::State::Done:
          st.save_transfer.state = "done";
          break;
        case mf3::net::LobbySaveProgress::State::Failed:
          st.save_transfer.state = "failed";
          break;
      }
      st.save_transfer.received = p.received_bytes;
      st.save_transfer.total = p.total_bytes;
      if (p.error) {
        st.save_transfer.error = std::string(mf3::core::lobby_save_error_name(*p.error));
      }
    }
    st.manifest = manifest_;
    st.manifest_rev = manifest_rev_;
    const mf3::core::LobbyStateMsg* lobby =
        client_ && !handed_off_ ? client_->lobby_state() : nullptr;
    const ClientId self_id = client_ && !handed_off_ ? client_->client_id() : ClientId{0};
    if (lobby != nullptr) {
      for (const mf3::core::LobbyPlayer& lp : lobby->players) {
        Player p;
        p.name = lp.player_name;
        p.self = lp.client_id == self_id && self_id != 0;
        p.ready = p.self ? self_ready_ : lp.ready;
        p.loaded = p.self && self_loaded_;
        if (!p.self) {
          p.mod_status = lp.status;  // the menu fills the local player's own status
        } else if (const auto rtt = client_->last_rtt_ms(); rtt > 0) {
          p.ping_ms = rtt;
        }
        st.players.push_back(std::move(p));
      }
    }
  }
  return st;
}

std::uint16_t NetMenuLobby::host_port() const {
  const std::lock_guard lock(mutex_);
  return role_ == Role::Host && transport_ ? transport_->local_port() : std::uint16_t{0};
}

std::unique_ptr<mf3::net::LockstepHost> NetMenuLobby::take_host() {
  const std::lock_guard lock(mutex_);
  if (role_ != Role::Host || phase_ != Phase::Started || handed_off_ || !host_) {
    return nullptr;
  }
  handed_off_ = true;
  transport_->close_listener();           // nobody joins a running session (no hot join in v1)
  host_->set_lobby_save_source(nullptr);  // the source stays with the lobby
  return std::move(host_);
}

std::unique_ptr<mf3::net::LockstepClient> NetMenuLobby::take_client() {
  const std::lock_guard lock(mutex_);
  if (role_ != Role::Join || phase_ != Phase::Started || handed_off_ || !client_) {
    return nullptr;
  }
  handed_off_ = true;
  client_->set_lobby_save_sink(nullptr, nullptr);
  return std::move(client_);
}

MenuSession NetMenuLobby::take_started_session() {
  MenuSession session;
  session.host = take_host();
  if (!session.host) {
    session.client = take_client();
  }
  return session;
}

bool NetMenuLobby::session_pending() const {
  const std::lock_guard lock(mutex_);
  return !handed_off_ && (phase_ == Phase::Loading || phase_ == Phase::Started);
}

NetMenuLobby::Job NetMenuLobby::take_job_locked() {
  Job job = pending_job_;
  pending_job_ = Job{};
  return job;
}

void NetMenuLobby::pump_once(TimeMs now_ms) {
  Job job;
  {
    const std::lock_guard lock(mutex_);
    if (!job_running_ && pending_job_.kind != Job::Kind::None) {
      job = take_job_locked();
      job_running_ = true;
    }
  }
  if (job.kind != Job::Kind::None) {
    // Without the lock: hashing a save or connecting may take seconds.
    std::optional<Hash256> hash;
    Result<std::unique_ptr<ITransport>> stream = mf3::core::fail(mf3::core::Errc::Closed);
    if (job.kind == Job::Kind::Connect) {
      stream = transport_->connect(job.address, job.port);
    } else if (opts_.save_sha256) {
      hash = opts_.save_sha256(job.save_name);
    }
    const std::lock_guard lock(mutex_);
    job_running_ = false;
    if (job.generation == generation_) {
      apply_job_locked(job, hash, std::move(stream), now_ms);
    }
  }

  const std::lock_guard lock(mutex_);
  if (handed_off_) {
    return;
  }
  if (host_) {
    pump_host_locked(now_ms);
  } else if (client_) {
    pump_client_locked(now_ms);
  }
}

void NetMenuLobby::apply_job_locked(const Job& job, std::optional<Hash256> hash,
                                    Result<std::unique_ptr<ITransport>> stream, TimeMs now_ms) {
  switch (job.kind) {
    case Job::Kind::None:
      return;
    case Job::Kind::HostHash:
      if (!hash) {
        close_locked("save_unreadable", job.save_name);
        return;
      }
      start_host_locked(*hash);
      return;
    case Job::Kind::Connect: {
      if (!stream) {
        close_locked("connect_failed", job.address + ":" + std::to_string(job.port));
        return;
      }
      mf3::net::ClientConfig cfg = opts_.client_config;
      cfg.player_name = self_name_;
      cfg.client_caps |= mf3::core::kCapModhubSync;
      cfg.save_sha256 = Hash256{};  // not checked for a lobby client (docs/PROTOCOL.md §3.1)
      if (opts_.save_provider != nullptr && opts_.resync_sha256 != nullptr) {
        client_ = std::make_unique<mf3::net::LockstepClient>(
            std::move(*stream), std::move(cfg), opts_.save_provider, opts_.resync_sha256);
      } else {
        client_ = std::make_unique<mf3::net::LockstepClient>(std::move(*stream), std::move(cfg));
      }
      if (auto started = client_->start(now_ms); !started) {
        close_locked("connect_failed", "handshake");
      }
      return;
    }
    case Job::Kind::HostChangeHash:
      apply_save_change_locked(job.save_name, hash, now_ms);
      return;
    case Job::Kind::JoinHash:
      if (job.save_name == save_name_ && job.expected == host_save_hash_) {
        local_save_hash_ = hash;
        local_hash_done_ = true;
        (void)request_save_locked(false, now_ms);
      }
      return;
  }
}

void NetMenuLobby::start_host_locked(const Hash256& save_hash) {
  mf3::net::HostConfig cfg = opts_.host_config;
  cfg.save_sha256 = save_hash;
  cfg.auto_resync_on_desync = params_.auto_resync;
  if (auto valid = mf3::net::validate_host_config(cfg); !valid) {
    close_locked("FAIL_CLOSED", "host configuration");
    return;
  }
  save_hash_ = save_hash;
  const bool resync = opts_.save_provider != nullptr && opts_.resync_sha256 != nullptr;
  host_ = resync ? std::make_unique<mf3::net::LockstepHost>(cfg, opts_.save_provider,
                                                            opts_.resync_sha256)
                 : std::make_unique<mf3::net::LockstepHost>(cfg);
  if (!manifest_ || !host_->set_mod_manifest(*manifest_)) {
    close_locked("MANIFEST_TOO_LARGE", "");
    return;
  }
  if (opts_.lobby_save_source) {
    host_save_source_ = opts_.lobby_save_source(params_.save_name, save_hash);
    host_->set_lobby_save_source(host_save_source_.get());
    if (!resync) {
      host_->set_sha256(opts_.lobby_save_sha256);  // verifies what the source reads
    }
  }
  push_lobby_details_locked();
  phase_ = Phase::Lobby;
}

void NetMenuLobby::pump_host_locked(TimeMs now_ms) {
  if (phase_ == Phase::Started) {  // heartbeats only: the events are the runtime's
    host_->poll(now_ms);
    return;
  }
  if (phase_ == Phase::Lobby) {  // no new players once the start was requested
    for (int i = 0; i < kMaxAcceptsPerPump; ++i) {
      auto stream = transport_->accept();
      if (!stream) {
        break;
      }
      (void)host_->accept_connection(std::move(*stream), now_ms);
    }
  }
  host_->poll(now_ms);
  for (auto& event : host_->take_events()) {
    if (const auto* accepted = std::get_if<mf3::net::HostClientAccepted>(&event)) {
      roster_[accepted->client_id] =
          Peer{.name = accepted->player_name, .loaded = false, .status = std::nullopt};
    } else if (const auto* status = std::get_if<mf3::net::HostClientSyncStatus>(&event)) {
      if (auto it = roster_.find(status->client_id); it != roster_.end()) {
        it->second.status = status->status;
      }
    } else if (const auto* ready = std::get_if<mf3::net::HostClientReady>(&event)) {
      if (auto it = roster_.find(ready->client_id); it != roster_.end()) {
        it->second.loaded = true;
      }
    } else if (const auto* gone = std::get_if<mf3::net::HostClientDisconnected>(&event)) {
      roster_.erase(gone->client_id);
    }
  }
  update_host_session_start_locked();
}

void NetMenuLobby::pump_client_locked(TimeMs now_ms) {
  if (phase_ == Phase::Started) {  // heartbeats only: the events are the runtime's
    client_->poll(now_ms);
    return;
  }
  client_->poll(now_ms);
  for (auto& event : client_->take_events()) {
    if (auto* manifest = std::get_if<mf3::net::ClientModManifest>(&event)) {
      manifest_ = std::move(manifest->manifest);
      manifest_rev_ += 1;
      if (manifest->replaced) {
        // The host selected another save (D-131) and cleared every mark: send false explicitly
        // so that a ready mark still in flight for the old save does not stand.
        self_ready_ = false;
        ready_sent_ = false;
      }
      if (phase_ == Phase::Connecting) {
        phase_ = Phase::Lobby;
      }
    } else if (const auto* rejected = std::get_if<mf3::net::ClientHandshakeRejected>(&event)) {
      client_.reset();  // already closed by the client
      close_locked("rejected", with_message(reason_name(rejected->reason), rejected->message));
      return;
    } else if (const auto* got = std::get_if<mf3::net::ClientLobbySaveReceived>(&event)) {
      if (got->save_sha256 == host_save_hash_) {
        local_save_hash_ = host_save_hash_;
        local_hash_done_ = true;
        const auto stored =
            opts_.lobby_save_sink != nullptr ? opts_.lobby_save_sink->saved_name() : std::nullopt;
        save_stored_name_ = stored && *stored != save_name_ ? *stored : std::string{};
      }
    } else if (std::holds_alternative<mf3::net::ClientLobbyStarted>(event)) {
      start_requested_ = true;
      phase_ = Phase::Loading;
    } else if (std::holds_alternative<mf3::net::ClientSessionStarted>(event)) {
      session_start_ = true;
      phase_ = Phase::Started;
    } else if (const auto* gone = std::get_if<mf3::net::ClientDisconnected>(&event)) {
      client_.reset();  // already closed by the client
      close_locked("disconnected", with_message(reason_name(gone->reason), gone->message));
      return;
    }
  }
  if (!client_) {
    return;
  }
  flush_join_marks_locked();

  // A new LOBBY_STATE: the save of the host may have changed, hash the local one of that name.
  if (client_->lobby_state_revision() != seen_lobby_rev_ && client_->lobby_state() != nullptr) {
    seen_lobby_rev_ = client_->lobby_state_revision();
    const mf3::core::LobbyStateMsg& lobby = *client_->lobby_state();
    if (lobby.save_name != save_name_ || lobby.save_sha256 != host_save_hash_) {
      client_->cancel_lobby_save(now_ms);  // a transfer of the previous save, if any
      save_name_ = lobby.save_name;
      host_save_hash_ = lobby.save_sha256;
      local_save_hash_.reset();
      local_hash_done_ = false;
      save_stored_name_.clear();
      save_auto_requested_ = false;
      if (!save_name_.empty()) {
        pending_job_ = Job{.kind = Job::Kind::JoinHash,
                           .generation = generation_,
                           .save_name = save_name_,
                           .address = {},
                           .port = 0,
                           .expected = host_save_hash_};
      }
    }
  }
}

}  // namespace mf3::bridge
