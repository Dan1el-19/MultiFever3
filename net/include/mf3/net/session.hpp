#pragma once

// LockstepHost and LockstepClient session state machines built directly on top
// of mf3::core primitives (Sequencer, TickBarrier, HostPacer, DesyncDetector,
// classify_first_frame/check_hello, FrameDecoder, protocol.hpp) and the single
// stream-based mf3::core::ITransport wrapped by FramedConnection.

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "mf3/core/lockstep/barrier.hpp"
#include "mf3/core/lockstep/sequencer.hpp"
#include "mf3/core/net/handshake.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/net/transport.hpp"
#include "mf3/core/sync/state_sum.hpp"
#include "mf3/core/types.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/memory_transport.hpp"

namespace mf3::net {

using ConnectionId = std::uint32_t;
inline constexpr ConnectionId kInvalidConnection = 0;

// Opaque command wrapper mapped directly onto mf3::core::CmdSubmit / BundleCmd.
// `cmd_kind` carries the u16 command tag; `payload` carries opaque serialized bytes.
struct OpaqueCommand {
  mf3::core::CmdKind cmd_kind = mf3::core::CmdKind::NativeCmd;
  mf3::core::Bytes payload;
  std::optional<mf3::core::BBoxQ8> bbox = std::nullopt;

  friend bool operator==(const OpaqueCommand&, const OpaqueCommand&) = default;
};

enum class SimControlPolicy : std::uint8_t {
  HostOnly = 0,     // only host may pause or change speed
  AnyCanPause = 1,  // any peer may pause/unpause; only host changes speed
  Anyone = 2,       // any peer may pause/unpause and change speed
};

// ---- Host ------------------------------------------------------------------

struct HostConfig {
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;
  mf3::core::Hash256 hook_set_sha256{};
  mf3::core::Hash256 mod_set_sha256{};
  mf3::core::Hash256 save_sha256{};
  bool fail_closed = false;

  mf3::core::WorldNonce world_session_nonce = 1;
  std::uint64_t lua_seed = 0;
  mf3::core::Tick start_tick = 0;
  mf3::core::CompanyId default_company_id = 1;
  std::uint32_t max_clients = 8;
  // Bounds unauthenticated connections sitting in AwaitingHello before HELLO_REQ.
  std::uint32_t max_pending_handshakes = 16;

  std::uint32_t input_delay_ticks = 2;
  std::uint32_t max_lead_ticks = 8;
  std::uint32_t state_sum_interval_ticks = 30;
  std::uint32_t tick_rate_hz = 5;
  // Host-side policy limit per command (enforced by Sequencer with
  // CmdRejectReason::PayloadTooLarge). Decoding always uses the protocol
  // constant mf3::core::kMaxCmdData (512 KiB).
  std::size_t max_cmd_data_bytes = mf3::core::kMaxCmdData;
  std::uint32_t max_cmd_bytes_per_tick = static_cast<std::uint32_t>(mf3::core::kMaxBundleCmdBytes);
  bool initial_paused = false;
  std::uint8_t initial_sim_speed = 1;
  SimControlPolicy sim_control_policy = SimControlPolicy::AnyCanPause;
  bool pause_on_client_disconnect = false;

  // Timeouts per docs/PROTOCOL.md §5.
  TimeMs handshake_timeout_ms = 5000;
  TimeMs heartbeat_interval_ms = 1000;
  TimeMs idle_timeout_ms = 10000;
  TimeMs loading_timeout_ms = 300000;
  TimeMs drain_timeout_ms = 2000;
  TimeMs eof_drain_timeout_ms = kDefaultEofTimeoutMs;
};

// Validates HostConfig bounds before constructing LockstepHost (in particular
// max_clients <= kMaxPeersInHello so HELLO_ACCEPT always fits in the 4 KiB
// pre-handshake payload limit).
[[nodiscard]] mf3::core::Result<void> validate_host_config(const HostConfig& config) noexcept;

struct HostClientAccepted {
  mf3::core::ClientId client_id = 0;
  ConnectionId connection = kInvalidConnection;
  std::string player_name;

  friend bool operator==(const HostClientAccepted&, const HostClientAccepted&) = default;
};

struct HostClientReady {
  mf3::core::ClientId client_id = 0;
  mf3::core::Tick join_tick = 0;

  friend bool operator==(const HostClientReady&, const HostClientReady&) = default;
};

struct HostClientRejected {
  ConnectionId connection = kInvalidConnection;
  mf3::core::RejectReason reason = mf3::core::RejectReason::BadHandshake;

  friend bool operator==(const HostClientRejected&, const HostClientRejected&) = default;
};

struct HostClientDisconnected {
  mf3::core::ClientId client_id = 0;
  mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::Normal;

  friend bool operator==(const HostClientDisconnected&, const HostClientDisconnected&) = default;
};

struct HostDesyncDetected {
  mf3::core::Tick tick = 0;
  mf3::core::ClientId client_id = 0;
  std::uint16_t sum_id = 0;

  friend bool operator==(const HostDesyncDetected&, const HostDesyncDetected&) = default;
};

struct HostSimControlChanged {
  mf3::core::Tick effective_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;

  friend bool operator==(const HostSimControlChanged&, const HostSimControlChanged&) = default;
};

using HostEvent = std::variant<HostClientAccepted, HostClientReady, HostClientRejected,
                               HostClientDisconnected, HostDesyncDetected, HostSimControlChanged>;

class LockstepHost {
 public:
  static constexpr mf3::core::ClientId kHostClientId = 0;

  explicit LockstepHost(HostConfig config);

  // Registers a newly accepted TCP or in-memory stream. Fails with TooLarge
  // (closing the stream immediately) when max_pending_handshakes is reached.
  [[nodiscard]] mf3::core::Result<ConnectionId> accept_connection(
      std::unique_ptr<mf3::core::ITransport> stream, TimeMs now_ms);

  void poll(TimeMs now_ms);

  // Queues a command originating from the local host player through Sequencer.
  [[nodiscard]] mf3::core::Result<mf3::core::Tick> submit_local_command(
      mf3::core::CompanyId acting_company_id, OpaqueCommand command);

  // Schedules a pause or speed transition through Sequencer.
  [[nodiscard]] mf3::core::Result<mf3::core::Tick> set_pause(bool paused);
  [[nodiscard]] mf3::core::Result<mf3::core::Tick> set_speed(std::uint8_t speed);

  // True when not halted by desync and HostPacer allows emitting next_tick().
  [[nodiscard]] bool can_advance_tick() const noexcept;

  // Emits the next TickBundle via Sequencer, broadcasts it to all Running
  // clients on Priority::Lockstep, and returns it for host execution.
  [[nodiscard]] mf3::core::Result<mf3::core::TickBundle> advance_tick();

  // Records host state sums into DesyncDetector and broadcasts DesyncNotice on
  // any divergence.
  [[nodiscard]] mf3::core::Result<void> record_local_state_sum(
      mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums);

  [[nodiscard]] mf3::core::Result<void> kick(mf3::core::ClientId client_id,
                                             mf3::core::DisconnectReason reason,
                                             std::string_view message = {},
                                             std::optional<TimeMs> now_ms = std::nullopt);
  void shutdown(std::string_view message = "host shutdown",
                std::optional<TimeMs> now_ms = std::nullopt);

  [[nodiscard]] mf3::core::Tick next_tick() const noexcept { return sequencer_.next_tick(); }
  [[nodiscard]] mf3::core::WorldNonce nonce() const noexcept { return sequencer_.nonce(); }
  [[nodiscard]] bool paused() const noexcept { return sequencer_.paused(); }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sequencer_.sim_speed(); }
  [[nodiscard]] bool desync_detected() const noexcept { return desync_detected_; }
  [[nodiscard]] std::uint32_t max_clients() const noexcept { return cfg_.max_clients; }
  [[nodiscard]] std::size_t active_client_count() const noexcept;
  [[nodiscard]] std::size_t pending_handshake_count() const noexcept;
  [[nodiscard]] std::size_t draining_connection_count() const noexcept { return draining_.size(); }
  [[nodiscard]] std::vector<mf3::core::PeerInfo> active_peers() const;
  [[nodiscard]] std::optional<mf3::core::Tick> slowest_client_tick() const noexcept {
    return pacer_.slowest_next_tick();
  }

  [[nodiscard]] std::vector<HostEvent> take_events();

 private:
  enum class PeerPhase : std::uint8_t {
    AwaitingHello,
    AwaitingReady,
    Running,
  };

  struct PeerSlot {
    ConnectionId conn_id = kInvalidConnection;
    FramedConnection conn;
    mf3::core::ClientId client_id = 0;
    mf3::core::CompanyId company_id = 0;
    std::string player_name;
    PeerPhase phase = PeerPhase::AwaitingHello;
    TimeMs phase_entered_ms = 0;
    TimeMs last_activity_ms = 0;
    TimeMs last_ping_sent_ms = 0;
    std::uint64_t last_client_seq = 0;
    std::uint32_t last_rtt_ms = 0;

    PeerSlot(ConnectionId id, std::unique_ptr<mf3::core::ITransport> stream)
        : conn_id(id), conn(std::move(stream)) {}
  };

  struct DrainingSlot {
    FramedConnection conn;
    std::optional<TimeMs> started_ms;
  };

  [[nodiscard]] mf3::core::HostHandshakeConfig handshake_config() const noexcept;
  void process_peer_frame(PeerSlot& slot, const mf3::core::Frame& frame, TimeMs now_ms,
                          bool& dropped);
  void handle_hello(PeerSlot& slot, const mf3::core::HelloReq& req, TimeMs now_ms, bool& dropped);
  void handle_join_ready(PeerSlot& slot, const mf3::core::JoinReady& msg, TimeMs now_ms,
                         bool& dropped);
  void handle_cmd_submit(PeerSlot& slot, const mf3::core::CmdSubmit& msg);
  void handle_sim_control_req(PeerSlot& slot, const mf3::core::SimControlReq& msg);
  void handle_tick_done(PeerSlot& slot, const mf3::core::TickDone& msg, TimeMs now_ms,
                        bool& dropped);
  void handle_state_sum(PeerSlot& slot, const mf3::core::StateSum& msg, TimeMs now_ms,
                        bool& dropped);
  void handle_heartbeat_ping(PeerSlot& slot, const mf3::core::HeartbeatPing& msg);
  void handle_heartbeat_pong(PeerSlot& slot, const mf3::core::HeartbeatPong& msg, TimeMs now_ms);
  void handle_disconnect_msg(PeerSlot& slot, const mf3::core::Disconnect& msg, TimeMs now_ms,
                             bool& dropped);

  void report_desync_findings(const std::vector<mf3::core::DesyncFinding>& findings);
  void reject_peer(ConnectionId conn_id, mf3::core::RejectReason reason, std::string_view text,
                   TimeMs now_ms);
  void drop_peer(ConnectionId conn_id, mf3::core::DisconnectReason reason, bool send_disconnect,
                 std::string_view text, std::optional<TimeMs> now_ms);
  void move_to_draining(FramedConnection conn, std::optional<TimeMs> now_ms);
  void pump_draining(TimeMs now_ms);
  void check_timeouts_and_heartbeats(TimeMs now_ms);

  template <class T>
  void broadcast_running(Priority priority, const T& msg) {
    const auto encoded = mf3::core::encode_message(msg);
    if (!encoded) {
      return;
    }
    for (auto& entry : peers_) {
      if (entry.second.phase == PeerPhase::Running) {
        (void)entry.second.conn.enqueue_frame(priority, *encoded);
        (void)entry.second.conn.flush();
      }
    }
  }

  HostConfig cfg_;
  mf3::core::Sequencer sequencer_;
  mf3::core::HostPacer pacer_;
  mf3::core::DesyncDetector desync_;

  bool desync_detected_ = false;
  ConnectionId next_conn_id_ = 1;
  mf3::core::ClientId next_client_id_ = 1;
  std::uint64_t host_seq_ = 0;

  std::map<ConnectionId, PeerSlot> peers_;
  std::map<mf3::core::ClientId, ConnectionId> client_to_conn_;
  std::vector<DrainingSlot> draining_;
  std::vector<HostEvent> events_;
};

// ---- Client ----------------------------------------------------------------

struct ClientConfig {
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;
  mf3::core::Hash256 hook_set_sha256{};
  mf3::core::Hash256 mod_set_sha256{};
  mf3::core::Hash256 save_sha256{};
  std::string player_name = "Player";
  std::uint32_t client_caps = 0;
  std::uint32_t max_buffered_ticks = 1024;
  // Local submission cap (clamped to protocol constant mf3::core::kMaxCmdData).
  // Decoding TickBundle always uses mf3::core::kMaxCmdData so differing configs
  // never trigger ProtoError.
  std::size_t max_cmd_data_bytes = mf3::core::kMaxCmdData;

  TimeMs heartbeat_interval_ms = 1000;
  TimeMs idle_timeout_ms = 10000;
  TimeMs loading_timeout_ms = 300000;
  TimeMs eof_drain_timeout_ms = kDefaultEofTimeoutMs;
};

enum class ClientState : std::uint8_t {
  Idle,
  HandshakeSent,
  LoadingSave,
  WaitingStart,
  Running,
  Desynced,
  Rejected,
  Disconnected,
};

struct ClientHandshakeAccepted {
  mf3::core::ClientId client_id = 0;
  mf3::core::CompanyId company_id = 0;
  mf3::core::WorldNonce world_session_nonce = 0;
  std::uint64_t lua_seed = 0;
  mf3::core::Tick start_tick = 0;
  mf3::core::Hash256 expected_save_sha256{};

  friend bool operator==(const ClientHandshakeAccepted&, const ClientHandshakeAccepted&) = default;
};

struct ClientHandshakeRejected {
  mf3::core::RejectReason reason = mf3::core::RejectReason::BadHandshake;
  std::uint16_t host_proto_ver = mf3::core::kProtoVersion;
  std::string message;

  friend bool operator==(const ClientHandshakeRejected&, const ClientHandshakeRejected&) = default;
};

struct ClientSessionStarted {
  mf3::core::Tick start_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;

  friend bool operator==(const ClientSessionStarted&, const ClientSessionStarted&) = default;
};

struct ClientCommandAcked {
  std::uint64_t client_seq = 0;
  bool accepted = false;
  mf3::core::CmdRejectReason reject_reason = mf3::core::CmdRejectReason::None;
  mf3::core::Tick scheduled_tick = 0;

  friend bool operator==(const ClientCommandAcked&, const ClientCommandAcked&) = default;
};

struct ClientPeerJoined {
  mf3::core::PeerInfo peer;
  mf3::core::Tick join_tick = 0;

  friend bool operator==(const ClientPeerJoined&, const ClientPeerJoined&) = default;
};

struct ClientPeerLeft {
  mf3::core::ClientId client_id = 0;
  mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::Normal;
  mf3::core::Tick leave_tick = 0;

  friend bool operator==(const ClientPeerLeft&, const ClientPeerLeft&) = default;
};

struct ClientDesyncNoticed {
  mf3::core::Tick tick = 0;
  std::uint16_t sum_id = 0;

  friend bool operator==(const ClientDesyncNoticed&, const ClientDesyncNoticed&) = default;
};

struct ClientDisconnected {
  mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::Normal;
  std::string message;

  friend bool operator==(const ClientDisconnected&, const ClientDisconnected&) = default;
};

using ClientEvent = std::variant<ClientHandshakeAccepted, ClientHandshakeRejected,
                                 ClientSessionStarted, ClientCommandAcked, ClientPeerJoined,
                                 ClientPeerLeft, ClientDesyncNoticed, ClientDisconnected>;

class LockstepClient {
 public:
  LockstepClient(std::unique_ptr<mf3::core::ITransport> transport, ClientConfig config);

  // Sends HELLO_REQ over the connected stream.
  [[nodiscard]] mf3::core::Result<void> start(TimeMs now_ms);

  void poll(TimeMs now_ms);

  // Confirms local verification/loading of the shared save. When `ok` is false,
  // sends JoinReady(ok=false), flushes & closes the transport, transitions to
  // Disconnected and emits ClientDisconnected.
  [[nodiscard]] mf3::core::Result<void> notify_save_loaded(
      const mf3::core::Hash256& loaded_save_sha256, bool ok);

  [[nodiscard]] mf3::core::Result<std::uint64_t> submit_command(
      mf3::core::CompanyId acting_company_id, OpaqueCommand command);

  [[nodiscard]] mf3::core::Result<std::uint64_t> request_pause(bool paused);
  [[nodiscard]] mf3::core::Result<std::uint64_t> request_speed(std::uint8_t speed);

  [[nodiscard]] bool can_execute_next_tick() const noexcept {
    return state_ == ClientState::Running && barrier_.may_simulate();
  }

  // Consumes the next tick from TickBarrier, updates paused/sim_speed, and
  // sends TickDone to the host.
  [[nodiscard]] mf3::core::Result<mf3::core::TickBundle> consume_next_tick();

  [[nodiscard]] mf3::core::Result<void> submit_state_sum(mf3::core::Tick tick,
                                                         std::vector<mf3::core::SumEntry> sums);

  void disconnect(mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::Normal,
                  std::string_view message = {});

  [[nodiscard]] ClientState state() const noexcept { return state_; }
  [[nodiscard]] bool transport_open() const noexcept { return conn_.is_open(); }
  [[nodiscard]] mf3::core::ClientId client_id() const noexcept { return client_id_; }
  [[nodiscard]] mf3::core::CompanyId assigned_company_id() const noexcept {
    return assigned_company_id_;
  }
  [[nodiscard]] mf3::core::WorldNonce nonce() const noexcept { return nonce_; }
  [[nodiscard]] std::uint64_t lua_seed() const noexcept { return lua_seed_; }
  [[nodiscard]] mf3::core::Tick next_tick() const noexcept { return barrier_.next_tick(); }
  [[nodiscard]] std::uint32_t input_delay_ticks() const noexcept { return input_delay_ticks_; }
  [[nodiscard]] std::uint32_t state_sum_interval_ticks() const noexcept {
    return state_sum_interval_ticks_;
  }
  [[nodiscard]] bool paused() const noexcept { return paused_; }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sim_speed_; }
  [[nodiscard]] std::uint32_t last_rtt_ms() const noexcept { return last_rtt_ms_; }
  [[nodiscard]] const std::vector<mf3::core::PeerInfo>& peers() const noexcept { return peers_; }

  [[nodiscard]] std::vector<ClientEvent> take_events();

 private:
  void handle_frame(const mf3::core::Frame& frame, TimeMs now_ms);
  void handle_hello_accept(const mf3::core::HelloAccept& msg, TimeMs now_ms);
  void handle_hello_reject(const mf3::core::FrameHeader& header, const mf3::core::HelloReject& msg,
                           TimeMs now_ms);
  void handle_session_start(const mf3::core::SessionStart& msg, TimeMs now_ms);
  void handle_tick_bundle(mf3::core::TickBundle bundle, TimeMs now_ms);
  void fail_protocol(std::string_view message, std::optional<TimeMs> now_ms = std::nullopt);
  void transition_disconnected(mf3::core::DisconnectReason reason, std::string_view message,
                               bool graceful_close, std::optional<TimeMs> now_ms = std::nullopt);

  FramedConnection conn_;
  ClientConfig cfg_;
  mf3::core::TickBarrier barrier_;
  ClientState state_ = ClientState::Idle;

  mf3::core::ClientId client_id_ = 0;
  mf3::core::CompanyId assigned_company_id_ = 0;
  mf3::core::WorldNonce nonce_ = 0;
  std::uint64_t lua_seed_ = 0;
  std::uint32_t input_delay_ticks_ = 2;
  std::uint32_t state_sum_interval_ticks_ = 30;
  bool paused_ = false;
  std::uint8_t sim_speed_ = 1;
  mf3::core::Hash256 expected_save_sha256_{};

  std::uint64_t next_client_seq_ = 1;
  TimeMs phase_entered_ms_ = 0;
  TimeMs last_activity_ms_ = 0;
  TimeMs last_ping_sent_ms_ = 0;
  std::uint32_t last_rtt_ms_ = 0;

  std::vector<mf3::core::PeerInfo> peers_;
  std::vector<ClientEvent> events_;
};

}  // namespace mf3::net
