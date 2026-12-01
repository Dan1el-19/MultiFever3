#pragma once

// LockstepHost and LockstepClient session state machines built strictly on top
// of ITransport and the wire codec. Completely independent of game_bridge/ and
// OS APIs; driven explicitly by caller-provided monotonic timestamps (`TimeMs`)
// so multi-peer loops can run deterministically in memory.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "mf3/net/codec.hpp"
#include "mf3/net/transport.hpp"
#include "mf3/net/types.hpp"

namespace mf3::net {

enum class SimControlPolicy : std::uint8_t {
  HostOnly = 0,     // only host may pause or change speed
  AnyCanPause = 1,  // any peer may pause/unpause; only host changes speed
  Anyone = 2,       // any peer may pause/unpause and change speed
};

// ---- Host ------------------------------------------------------------------

struct HostConfig {
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;
  Hash256 bridge_sha256{};
  Hash256 mod_set_sha256{};
  Hash256 save_sha256{};
  bool require_matching_save = false;
  bool fail_closed = false;

  WorldNonce world_session_nonce = 1;
  std::uint64_t lua_seed = 0;
  Tick start_tick = 0;
  CompanyId default_company_id = 1;
  std::uint32_t max_clients = 8;

  std::uint32_t input_delay_ticks = 2;
  std::uint32_t max_lead_ticks = 8;
  std::uint32_t checksum_interval_ticks = 30;
  std::uint32_t tick_rate_hz = 5;
  std::uint8_t initial_sim_speed = 1;
  bool initial_paused = false;
  SimControlPolicy sim_control_policy = SimControlPolicy::AnyCanPause;
  bool pause_on_client_disconnect = false;

  TimeMs handshake_timeout_ms = 5000;
  TimeMs heartbeat_interval_ms = 1000;
  TimeMs idle_timeout_ms = 10000;
};

struct HostClientAccepted {
  ClientId client_id = 0;
  PeerId peer = kInvalidPeer;
  std::string player_name;
  bool need_save_transfer = false;

  friend bool operator==(const HostClientAccepted&, const HostClientAccepted&) = default;
};

struct HostClientReady {
  ClientId client_id = 0;
  Tick join_tick = 0;

  friend bool operator==(const HostClientReady&, const HostClientReady&) = default;
};

struct HostClientRejected {
  PeerId peer = kInvalidPeer;
  RejectReason reason = RejectReason::BadHandshake;

  friend bool operator==(const HostClientRejected&, const HostClientRejected&) = default;
};

struct HostClientDisconnected {
  ClientId client_id = 0;
  DisconnectReason reason = DisconnectReason::Normal;

  friend bool operator==(const HostClientDisconnected&, const HostClientDisconnected&) = default;
};

struct HostDesyncDetected {
  Tick tick = 0;
  ClientId client_id = 0;
  std::uint16_t component_id = 0;
  std::uint64_t host_value = 0;
  std::uint64_t client_value = 0;

  friend bool operator==(const HostDesyncDetected&, const HostDesyncDetected&) = default;
};

struct HostSimControlChanged {
  Tick effective_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;

  friend bool operator==(const HostSimControlChanged&, const HostSimControlChanged&) = default;
};

using HostEvent = std::variant<HostClientAccepted, HostClientReady, HostClientRejected,
                               HostClientDisconnected, HostDesyncDetected, HostSimControlChanged>;

class LockstepHost {
 public:
  static constexpr ClientId kHostClientId = 0;

  LockstepHost(ITransport& transport, HostConfig config);

  void poll(TimeMs now_ms);

  // Queues a command originating from the local host player. Returns the
  // scheduled tick on success.
  [[nodiscard]] Result<Tick> submit_local_command(CompanyId acting_company_id,
                                                  OpaqueCommand command);

  // Schedules a pause or speed change from the host.
  [[nodiscard]] Result<Tick> set_pause(bool paused);
  [[nodiscard]] Result<Tick> set_speed(std::uint8_t speed);

  // True when not halted by desync and every Running client is within
  // max_lead_ticks behind next_tick().
  [[nodiscard]] bool can_advance_tick() const noexcept;

  // Emits the next TickBundle, broadcasts it to all Running clients on
  // Channel::Lockstep, advances next_tick(), and returns the bundle for local
  // execution by the host simulation.
  [[nodiscard]] Result<TickBundle> advance_tick();

  // Records the host's own state checksum for `tick` and checks against any
  // client checksums already received for that tick.
  [[nodiscard]] Result<void> record_local_checksum(Tick tick, std::uint64_t combined_hash,
                                                   std::vector<ChecksumComponent> components = {});

  // Streams save bytes over Channel::Bulk to a client currently awaiting a
  // save transfer.
  [[nodiscard]] Result<void> send_save_data(ClientId client_id,
                                            std::span<const std::uint8_t> save_bytes,
                                            const Hash256& save_sha256,
                                            std::size_t chunk_size = kMaxSaveChunkBytes);

  [[nodiscard]] Result<void> kick(ClientId client_id, DisconnectReason reason,
                                  std::string_view message = {});
  void shutdown(std::string_view message = "host shutdown");

  [[nodiscard]] Tick next_tick() const noexcept { return next_tick_; }
  [[nodiscard]] WorldNonce nonce() const noexcept { return cfg_.world_session_nonce; }
  [[nodiscard]] bool paused() const noexcept { return paused_; }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sim_speed_; }
  [[nodiscard]] bool desync_detected() const noexcept { return desync_detected_; }
  [[nodiscard]] std::size_t active_client_count() const noexcept;
  [[nodiscard]] std::size_t total_client_count() const noexcept { return peers_.size(); }
  [[nodiscard]] std::vector<PeerInfo> active_peers() const;
  [[nodiscard]] std::optional<Tick> slowest_client_tick() const noexcept;

  [[nodiscard]] std::vector<HostEvent> take_events();

 private:
  enum class PeerPhase : std::uint8_t {
    AwaitingHello,
    AwaitingSaveTransfer,
    AwaitingReady,
    Running,
  };

  struct PeerSlot {
    PeerId peer = kInvalidPeer;
    ClientId client_id = 0;
    CompanyId company_id = 0;
    std::string player_name;
    PeerPhase phase = PeerPhase::AwaitingHello;
    TimeMs connected_at_ms = 0;
    TimeMs last_activity_ms = 0;
    TimeMs last_ping_sent_ms = 0;
    std::uint64_t last_client_seq = 0;
    Tick next_expected_tick = 0;
    std::uint32_t last_rtt_ms = 0;
  };

  struct PendingTickCmds {
    std::vector<ScheduledCommand> cmds;
    std::size_t payload_bytes = 0;
  };

  struct PendingSimChange {
    std::optional<bool> paused;
    std::optional<std::uint8_t> sim_speed;
  };

  struct StoredChecksum {
    std::uint64_t combined_hash = 0;
    std::vector<ChecksumComponent> components;  // sorted, unique component_id
  };

  void handle_transport_event(const TransportEvent& ev, TimeMs now_ms);
  void handle_raw_message(PeerSlot& slot, Channel channel, std::span<const std::uint8_t> bytes,
                          TimeMs now_ms);
  void handle_hello(PeerSlot& slot, const HelloReq& req, TimeMs now_ms);
  void handle_join_ready(PeerSlot& slot, const JoinReady& msg);
  void handle_cmd_submit(PeerSlot& slot, const CmdSubmit& msg);
  void handle_tick_ack(PeerSlot& slot, const TickAck& msg);
  void handle_sim_control_req(PeerSlot& slot, const SimControlReq& msg);
  void handle_state_checksum(PeerSlot& slot, const StateChecksum& msg);
  void handle_heartbeat_ping(const PeerSlot& slot, const HeartbeatPing& msg);
  void handle_heartbeat_pong(PeerSlot& slot, const HeartbeatPong& msg, TimeMs now_ms);
  void handle_disconnect_msg(PeerSlot& slot, const Disconnect& msg);

  void drop_peer(PeerId peer, DisconnectReason reason, bool send_disconnect, std::string_view text);
  void broadcast_running(Channel channel, const Message& msg);
  void send_msg(PeerId peer, Channel channel, DeliveryMode mode, const Message& msg);
  void check_checksum_pair(Tick tick, ClientId client_id, const StoredChecksum& host_sum,
                           const StoredChecksum& client_sum);
  void prune_checksums();
  void check_timeouts_and_heartbeats(TimeMs now_ms);

  ITransport& transport_;
  HostConfig cfg_;
  Tick next_tick_ = 0;
  bool paused_ = false;
  std::uint8_t sim_speed_ = 1;
  bool desync_detected_ = false;
  ClientId next_client_id_ = 1;
  std::uint64_t host_seq_ = 0;
  std::uint64_t next_ping_id_ = 1;
  std::uint64_t next_transfer_id_ = 1;

  std::map<PeerId, PeerSlot> peers_;
  std::map<ClientId, PeerId> client_to_peer_;
  std::map<Tick, PendingTickCmds> pending_cmds_;
  std::map<Tick, PendingSimChange> pending_sim_changes_;
  std::map<Tick, StoredChecksum> host_checksums_;
  std::map<std::pair<Tick, ClientId>, StoredChecksum> waiting_client_checksums_;
  std::vector<HostEvent> events_;
  std::vector<TransportEvent> poll_scratch_;
};

// ---- Client ----------------------------------------------------------------

struct ClientConfig {
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;
  Hash256 bridge_sha256{};
  Hash256 mod_set_sha256{};
  std::optional<Hash256> local_save_sha256;
  std::string player_name = "Player";
  std::uint32_t client_caps = 0;
  std::uint32_t max_buffered_ticks = 1024;

  TimeMs heartbeat_interval_ms = 1000;
  TimeMs idle_timeout_ms = 10000;
};

enum class ClientState : std::uint8_t {
  Idle,
  HandshakeSent,
  AwaitingSaveTransfer,
  LoadingSave,
  WaitingStart,
  Running,
  Desynced,
  Rejected,
  Disconnected,
};

struct ClientHandshakeAccepted {
  ClientId client_id = 0;
  CompanyId company_id = 0;
  WorldNonce world_session_nonce = 0;
  std::uint64_t lua_seed = 0;
  Tick start_tick = 0;
  Hash256 expected_save_sha256{};
  bool need_save_transfer = false;

  friend bool operator==(const ClientHandshakeAccepted&, const ClientHandshakeAccepted&) = default;
};

struct ClientHandshakeRejected {
  RejectReason reason = RejectReason::BadHandshake;
  std::uint16_t host_proto_ver = kProtocolVersion;
  std::string message;

  friend bool operator==(const ClientHandshakeRejected&, const ClientHandshakeRejected&) = default;
};

struct ClientSaveTransferComplete {
  std::uint64_t transfer_id = 0;
  Hash256 expected_save_sha256{};
  Bytes data;

  friend bool operator==(const ClientSaveTransferComplete&,
                         const ClientSaveTransferComplete&) = default;
};

struct ClientSessionStarted {
  Tick start_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;

  friend bool operator==(const ClientSessionStarted&, const ClientSessionStarted&) = default;
};

struct ClientCommandAcked {
  std::uint64_t client_seq = 0;
  bool accepted = false;
  CmdRejectReason reject_reason = CmdRejectReason::None;
  Tick scheduled_tick = 0;

  friend bool operator==(const ClientCommandAcked&, const ClientCommandAcked&) = default;
};

struct ClientPeerJoined {
  PeerInfo peer;
  Tick join_tick = 0;

  friend bool operator==(const ClientPeerJoined&, const ClientPeerJoined&) = default;
};

struct ClientPeerLeft {
  ClientId client_id = 0;
  DisconnectReason reason = DisconnectReason::Normal;
  Tick leave_tick = 0;

  friend bool operator==(const ClientPeerLeft&, const ClientPeerLeft&) = default;
};

struct ClientDesyncNoticed {
  Tick tick = 0;
  ClientId diverging_client_id = 0;
  std::uint16_t component_id = 0;
  std::uint64_t host_value = 0;
  std::uint64_t client_value = 0;

  friend bool operator==(const ClientDesyncNoticed&, const ClientDesyncNoticed&) = default;
};

struct ClientDisconnected {
  DisconnectReason reason = DisconnectReason::Normal;
  std::string message;

  friend bool operator==(const ClientDisconnected&, const ClientDisconnected&) = default;
};

using ClientEvent =
    std::variant<ClientHandshakeAccepted, ClientHandshakeRejected, ClientSaveTransferComplete,
                 ClientSessionStarted, ClientCommandAcked, ClientPeerJoined, ClientPeerLeft,
                 ClientDesyncNoticed, ClientDisconnected>;

class LockstepClient {
 public:
  LockstepClient(ITransport& transport, ClientConfig config);

  // Initiates the handshake over an already-connected transport peer handle.
  [[nodiscard]] Result<void> connect(PeerId host_peer, TimeMs now_ms);

  void poll(TimeMs now_ms);

  // Confirms that the client loaded (or verified locally) the save matching
  // expected_save_sha256. Sends JoinReady to the host.
  [[nodiscard]] Result<void> notify_save_loaded(const Hash256& loaded_save_sha256, bool ok);

  // Submits a command to the host sequencer. Returns the assigned client_seq.
  [[nodiscard]] Result<std::uint64_t> submit_command(CompanyId acting_company_id,
                                                     OpaqueCommand command);

  [[nodiscard]] Result<std::uint64_t> request_pause(bool paused);
  [[nodiscard]] Result<std::uint64_t> request_speed(std::uint8_t speed);

  // Client tick barrier.
  [[nodiscard]] bool can_execute_next_tick() const noexcept { return next_tick_ < granted_end_; }

  // Consumes the bundle for next_tick(), advances next_tick(), and sends
  // TickAck to the host.
  [[nodiscard]] Result<TickBundle> consume_next_tick();

  // Sends a StateChecksum for a completed tick.
  [[nodiscard]] Result<void> submit_checksum(Tick tick, std::uint64_t combined_hash,
                                             std::vector<ChecksumComponent> components = {});

  void disconnect(DisconnectReason reason = DisconnectReason::Normal,
                  std::string_view message = {});

  [[nodiscard]] ClientState state() const noexcept { return state_; }
  [[nodiscard]] ClientId client_id() const noexcept { return client_id_; }
  [[nodiscard]] CompanyId assigned_company_id() const noexcept { return assigned_company_id_; }
  [[nodiscard]] WorldNonce nonce() const noexcept { return nonce_; }
  [[nodiscard]] std::uint64_t lua_seed() const noexcept { return lua_seed_; }
  [[nodiscard]] Tick next_tick() const noexcept { return next_tick_; }
  [[nodiscard]] std::uint32_t input_delay_ticks() const noexcept { return input_delay_ticks_; }
  [[nodiscard]] std::uint32_t checksum_interval_ticks() const noexcept {
    return checksum_interval_ticks_;
  }
  [[nodiscard]] bool paused() const noexcept { return paused_; }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sim_speed_; }
  [[nodiscard]] std::uint32_t last_rtt_ms() const noexcept { return last_rtt_ms_; }
  [[nodiscard]] const std::vector<PeerInfo>& peers() const noexcept { return peers_; }

  [[nodiscard]] std::vector<ClientEvent> take_events();

 private:
  struct IncomingTransfer {
    std::uint64_t transfer_id = 0;
    std::uint64_t total_bytes = 0;
    Hash256 expected_save_sha256{};
    Bytes buffer;
    bool active = false;
  };

  void handle_raw_message(Channel channel, std::span<const std::uint8_t> bytes, TimeMs now_ms);
  void handle_hello_accept(const HelloAccept& msg);
  void handle_hello_reject(const PacketHeader& header, const HelloReject& msg);
  void handle_session_start(const SessionStart& msg);
  void handle_tick_bundle(TickBundle bundle);
  void handle_save_start(const SaveTransferStart& msg);
  void handle_save_chunk(const SaveTransferChunk& msg);
  void handle_save_end(const SaveTransferEnd& msg);
  void fail_protocol(std::string_view message);
  void transition_disconnected(DisconnectReason reason, std::string_view message,
                               bool notify_transport);
  Result<void> send_msg(Channel channel, DeliveryMode mode, const Message& msg);

  ITransport& transport_;
  ClientConfig cfg_;
  PeerId host_peer_ = kInvalidPeer;
  ClientState state_ = ClientState::Idle;

  ClientId client_id_ = 0;
  CompanyId assigned_company_id_ = 0;
  WorldNonce nonce_ = 0;
  std::uint64_t lua_seed_ = 0;
  std::uint32_t input_delay_ticks_ = 2;
  std::uint32_t checksum_interval_ticks_ = 30;
  bool paused_ = false;
  std::uint8_t sim_speed_ = 1;
  Hash256 expected_save_sha256_{};

  Tick next_tick_ = 0;
  Tick granted_end_ = 0;
  std::deque<TickBundle> bundles_;

  std::uint64_t next_client_seq_ = 1;
  std::uint64_t next_ping_id_ = 1;
  TimeMs last_activity_ms_ = 0;
  TimeMs last_ping_sent_ms_ = 0;
  std::uint32_t last_rtt_ms_ = 0;

  IncomingTransfer transfer_;
  std::vector<PeerInfo> peers_;
  std::vector<ClientEvent> events_;
  std::vector<TransportEvent> poll_scratch_;
};

}  // namespace mf3::net
