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

#include "mf3/core/hash.hpp"
#include "mf3/core/lockstep/barrier.hpp"
#include "mf3/core/lockstep/sequencer.hpp"
#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/net/handshake.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/net/transport.hpp"
#include "mf3/core/sync/lobby_save.hpp"
#include "mf3/core/sync/resync_codec.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/core/sync/state_sum.hpp"
#include "mf3/core/types.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/memory_transport.hpp"

namespace mf3::net {

namespace detail {
class LobbySaveReceiver;
}  // namespace detail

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

  // v1 full-save resync policy and limits.
  bool auto_resync_on_desync = true;
  std::uint64_t max_resync_save_bytes = std::uint64_t{512} * 1024 * 1024;
  std::uint64_t max_resync_compressed_bytes = std::uint64_t{576} * 1024 * 1024;
  std::size_t resync_chunk_bytes = std::size_t{128} * 1024;
  int resync_compression_level = mf3::core::kDefaultResyncCompressionLevel;
  std::size_t resync_send_high_water_bytes = std::size_t{512} * 1024;
  // Upper bound on chunks per peer per poll(); the byte budget (high-water) bounds it first.
  // poll() must run at >= 20 Hz during a resync to keep throughput reasonable.
  std::uint32_t resync_max_chunks_per_poll = 16;
  // Host-side failures of a resync attempt (capture start/poll error or timeout, size limit)
  // are retried transparently while no client was sent RESYNC_START. Total attempts
  // including the first one (1 = no retry); 0 is treated as 1.
  std::uint32_t resync_max_attempts = 2;
  // Pause before the next attempt after a retriable failure.
  TimeMs resync_retry_delay_ms = 1000;

  // Timeouts per docs/PROTOCOL.md §5.
  TimeMs handshake_timeout_ms = 5000;
  TimeMs heartbeat_interval_ms = 1000;
  TimeMs idle_timeout_ms = 10000;
  TimeMs loading_timeout_ms = 300000;
  TimeMs drain_timeout_ms = 2000;
  TimeMs eof_drain_timeout_ms = kDefaultEofTimeoutMs;
  TimeMs resync_capture_timeout_ms = 60000;
  TimeMs resync_stall_timeout_ms = 30000;
  TimeMs resync_load_timeout_ms = 300000;
  TimeMs resync_total_timeout_ms = 600000;  // counted from the start of the transfer

  // Lobby phase (mod synchronization, docs/MOD_SYNC.md §7). A lobby client is pinged like a
  // running one; it is dropped with Timeout only after this long without any frame from it (a
  // pong or a MOD_SYNC_STATUS both count). Downloads last minutes, so the default is generous.
  TimeMs lobby_idle_timeout_ms = 60000;
  // A client that sends more MOD_SYNC_STATUS than this in one second is dropped (ProtoError).
  std::uint32_t lobby_max_status_per_second = 100;
  // Lobby save transfer (D-128): a lobby client that asks for the lobby save is sent it from the
  // attached ILobbySaveSource with the resync chunk size, compression level, size limits and
  // per-poll budget above. A transfer that makes no progress for this long fails with Timeout.
  TimeMs lobby_save_stall_timeout_ms = 30000;
};

// Validates HostConfig bounds before constructing LockstepHost (in particular
// max_clients <= kMaxPeersInHello so HELLO_ACCEPT always fits in the 4 KiB
// pre-handshake payload limit).
[[nodiscard]] mf3::core::Result<void> validate_host_config(const HostConfig& config) noexcept;

struct HostClientAccepted {
  mf3::core::ClientId client_id = 0;
  ConnectionId connection = kInvalidConnection;
  std::string player_name;
  // True when the client entered the lobby phase (it set kCapModhubSync) and was sent the manifest.
  bool lobby = false;

  friend bool operator==(const HostClientAccepted&, const HostClientAccepted&) = default;
};

// A lobby client reported its mod synchronization status (every MOD_SYNC_STATUS, not only changes).
struct HostClientSyncStatus {
  mf3::core::ClientId client_id = 0;
  mf3::core::ModSyncStatus status;

  friend bool operator==(const HostClientSyncStatus&, const HostClientSyncStatus&) = default;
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

// The lobby save was streamed completely to a client (LOBBY_SAVE_END sent).
struct HostLobbySaveSent {
  mf3::core::ClientId client_id = 0;
  std::uint64_t transfer_id = 0;
  std::uint64_t uncompressed_bytes = 0;
  std::uint64_t compressed_bytes = 0;

  friend bool operator==(const HostLobbySaveSent&, const HostLobbySaveSent&) = default;
};

// A lobby save request or transfer ended without the save: refused by the host (transfer_id 0),
// failed on the host side, or aborted by the client (`by_client`).
struct HostLobbySaveFailed {
  mf3::core::ClientId client_id = 0;
  std::uint64_t transfer_id = 0;
  mf3::core::LobbySaveError error = mf3::core::LobbySaveError::Cancelled;
  bool by_client = false;

  friend bool operator==(const HostLobbySaveFailed&, const HostLobbySaveFailed&) = default;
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

// Wall-clock durations of the stages of one resync, as seen by the host, in milliseconds.
// Diagnostics only: the struct never takes part in event equality. read/sha/compress are the
// time spent inside the respective calls summed over all peer streams (CPU on the pump
// thread), the other fields are elapsed time between two poll() timestamps.
struct HostResyncTimings {
  // Start of the attempt -> save captured (game save plus hashing) and metadata known.
  std::uint64_t capture_ms = 0;
  // RESYNC_START sent -> last client stream finished (RESYNC_END sent): read, compress, send.
  std::uint64_t transfer_ms = 0;
  // Last RESYNC_END sent -> every client reported ready (client load plus acknowledgement).
  std::uint64_t await_ready_ms = 0;
  // Host loads the captured save into its own game.
  std::uint64_t host_load_ms = 0;
  // start_resync() -> completion; includes retries of failed attempts.
  std::uint64_t total_ms = 0;
  std::uint64_t read_ms = 0;
  std::uint64_t sha_ms = 0;
  std::uint64_t compress_ms = 0;
  // Number of pump_resync() calls and ResyncChunk messages during the transfer stage.
  std::uint64_t transfer_polls = 0;
  std::uint64_t chunks_sent = 0;

  friend bool operator==(const HostResyncTimings&, const HostResyncTimings&) noexcept {
    return true;
  }
};

struct HostResyncStarted {
  std::uint64_t transfer_id = 0;
  mf3::core::WorldNonce new_world_session_nonce = 0;
  mf3::core::Tick new_start_tick = 0;
  std::uint64_t uncompressed_bytes = 0;
  mf3::core::Hash256 save_sha256{};
  std::size_t peer_count = 0;

  friend bool operator==(const HostResyncStarted&, const HostResyncStarted&) = default;
};

struct HostResyncClientReady {
  std::uint64_t transfer_id = 0;
  mf3::core::ClientId client_id = 0;

  friend bool operator==(const HostResyncClientReady&, const HostResyncClientReady&) = default;
};

struct HostResyncClientFailed {
  std::uint64_t transfer_id = 0;
  mf3::core::ClientId client_id = 0;
  mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::ResyncFailed;

  friend bool operator==(const HostResyncClientFailed&, const HostResyncClientFailed&) = default;
};

struct HostResyncCompleted {
  std::uint64_t transfer_id = 0;
  mf3::core::WorldNonce new_world_session_nonce = 0;
  mf3::core::Tick new_start_tick = 0;
  mf3::core::Hash256 save_sha256{};
  std::uint64_t compressed_bytes = 0;
  std::size_t ready_clients = 0;
  // Accepted but not yet emitted commands that were discarded by the sequencer reset.
  std::size_t dropped_commands = 0;
  HostResyncTimings timings{};

  friend bool operator==(const HostResyncCompleted&, const HostResyncCompleted&) = default;
};

// A resync attempt failed on the host side. `reason` is the specific cause (the clients that
// are disconnected always get ResyncFailed). will_retry == true: another attempt with a new
// transfer_id starts after resync_retry_delay_ms. will_retry == false: final; clients taking
// part were disconnected and LockstepHost::halted() is true.
struct HostResyncAborted {
  std::uint64_t transfer_id = 0;
  mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::ResyncFailed;
  std::uint32_t attempt = 1;
  bool will_retry = false;

  friend bool operator==(const HostResyncAborted&, const HostResyncAborted&) = default;
};

using HostEvent =
    std::variant<HostClientAccepted, HostClientSyncStatus, HostClientReady, HostClientRejected,
                 HostClientDisconnected, HostDesyncDetected, HostSimControlChanged,
                 HostResyncStarted, HostResyncClientReady, HostResyncClientFailed,
                 HostResyncCompleted, HostResyncAborted, HostLobbySaveSent, HostLobbySaveFailed>;

class LockstepHost {
 public:
  static constexpr mf3::core::ClientId kHostClientId = 0;

  explicit LockstepHost(HostConfig config);
  LockstepHost(HostConfig config, mf3::core::ISaveProvider* save_provider);
  // `sha256` (optional, may be nullptr) enables host-side verification of the snapshot read
  // by the first resync reader against SaveMetadata::save_sha256.
  LockstepHost(HostConfig config, mf3::core::ISaveProvider* save_provider,
               const mf3::core::ISha256* sha256);
  LockstepHost(const LockstepHost&) = delete;
  LockstepHost& operator=(const LockstepHost&) = delete;
  LockstepHost(LockstepHost&&) = delete;
  LockstepHost& operator=(LockstepHost&&) = delete;
  ~LockstepHost();

  void set_save_provider(mf3::core::ISaveProvider* provider) noexcept { save_provider_ = provider; }
  void set_sha256(const mf3::core::ISha256* sha256) noexcept { sha256_ = sha256; }

  // ---- Lobby phase (docs/MOD_SYNC.md §7, docs/NET_DESIGN.md §7) -------------------------------
  //
  // With a manifest set, a client that sets kCapModhubSync in HELLO_REQ is accepted into the lobby
  // instead of the loading phase: it gets HELLO_ACCEPT and MOD_MANIFEST, reports MOD_SYNC_STATUS,
  // and is given no JOIN_READY / SESSION_START until the host calls lobby_start(). Without a
  // manifest such a client is rejected with FailClosed. The mod set and save hashes of a lobby
  // client are informational (the join may have neither yet); JOIN_READY still verifies the
  // loaded save hash. The lobby needs poll() only; no world has to be running.

  // The manifest every lobby client receives. Fails with BadValue / TooLarge when it is not
  // canonical or does not fit the wire limit; the host keeps its previous manifest then.
  [[nodiscard]] mf3::core::Result<void> set_mod_manifest(
      const mf3::core::ModSyncManifest& manifest);
  [[nodiscard]] bool has_mod_manifest() const noexcept { return mod_manifest_.has_value(); }
  // The host selects another save while the lobby is open (D-131): replaces the save hash
  // (HostConfig::save_sha256, never all zeros) and the manifest, cancels every lobby save
  // transfer, clears the ready mark and the status of every lobby client and sends them the new
  // MOD_MANIFEST followed by LOBBY_STATE at once. Fails with OutOfOrder without a manifest set,
  // after lobby_start() or while a client outside the lobby is connected (it was told the old save
  // in HELLO_ACCEPT); with BadValue for an all-zero hash; with BadValue / TooLarge for a manifest
  // set_mod_manifest() would refuse. On failure nothing changes. Clients that connect later get
  // the new save and manifest.
  [[nodiscard]] mf3::core::Result<void> set_lobby_save(const mf3::core::Hash256& save_sha256,
                                                       const mf3::core::ModSyncManifest& manifest,
                                                       TimeMs now_ms);

  // Clients in the lobby phase (accepted, not yet started).
  [[nodiscard]] std::size_t lobby_client_count() const noexcept;
  // The last reported status of a lobby client (Checking until it reports); nullopt when the
  // client is not in the lobby.
  [[nodiscard]] std::optional<mf3::core::ModSyncStatus> lobby_status(
      mf3::core::ClientId client_id) const;
  // True when every lobby client's last status is Ready (vacuously true without lobby clients).
  [[nodiscard]] bool lobby_ready() const noexcept;
  // The host's decision to start. Fails with OutOfOrder unless lobby_ready(). Sends LOBBY_START
  // to every lobby client, which then load the save and answer JOIN_READY (loading_timeout_ms
  // applies); afterwards new lobby clients are rejected with SessionInProgress.
  [[nodiscard]] mf3::core::Result<void> lobby_start(TimeMs now_ms);

  // What LOBBY_STATE carries besides the clients: the host's name, its own ready mark and the
  // save it selected (the save hash is HostConfig::save_sha256). A change is broadcast on the
  // next poll() (at most every kLobbyStateIntervalMs).
  struct LobbyDetails {
    std::string host_name;
    std::string save_name;
    bool host_ready = false;

    friend bool operator==(const LobbyDetails&, const LobbyDetails&) = default;
  };
  static constexpr TimeMs kLobbyStateIntervalMs = 200;
  void set_lobby_details(LobbyDetails details);
  [[nodiscard]] const LobbyDetails& lobby_details() const noexcept { return lobby_details_; }

  // Lobby save transfer (D-128). With a source attached, a lobby client's LOBBY_SAVE_REQ for the
  // lobby save (HostConfig::save_sha256, never all zeros) starts a transfer of that save to that
  // client; without one, or for another hash, the request is refused with Unavailable. Transfers
  // run in poll() (HostLobbySaveSent / HostLobbySaveFailed), one per client; lobby_start()
  // cancels those still running. With a SHA-256 set (constructor or set_sha256) the bytes read
  // are checked against the hash before LOBBY_SAVE_END. The source must outlive the host.
  void set_lobby_save_source(mf3::core::ILobbySaveSource* source) noexcept {
    lobby_save_source_ = source;
  }
  [[nodiscard]] std::size_t lobby_save_transfer_count() const noexcept;
  // The lobby as LOBBY_STATE describes it: the host first (status Ready), then the lobby clients
  // by client id with their ready mark (LOBBY_READY) and their complete last status.
  [[nodiscard]] std::vector<mf3::core::LobbyPlayer> lobby_players() const;
  // The ready mark of a lobby client (false until it sends LOBBY_READY); nullopt when the client
  // is not in the lobby.
  [[nodiscard]] std::optional<bool> lobby_ready_mark(mf3::core::ClientId client_id) const;
  // Round-trip time of a client's last heartbeat answer in milliseconds (0 before the first).
  [[nodiscard]] std::optional<std::uint32_t> client_rtt_ms(mf3::core::ClientId client_id) const;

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

  // Initiates full-save resync using the attached ISaveProvider (also started
  // automatically after desync when auto_resync_on_desync is true).
  [[nodiscard]] mf3::core::Result<std::uint64_t> start_resync(TimeMs now_ms);

  [[nodiscard]] mf3::core::Tick next_tick() const noexcept { return sequencer_.next_tick(); }
  [[nodiscard]] mf3::core::WorldNonce nonce() const noexcept { return sequencer_.nonce(); }
  [[nodiscard]] mf3::core::Tick start_tick() const noexcept { return cfg_.start_tick; }
  [[nodiscard]] const mf3::core::Hash256& save_sha256() const noexcept { return cfg_.save_sha256; }
  [[nodiscard]] bool paused() const noexcept { return sequencer_.paused(); }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sequencer_.sim_speed(); }
  [[nodiscard]] bool desync_detected() const noexcept { return desync_detected_; }
  [[nodiscard]] bool resync_in_progress() const noexcept { return active_resync_ != nullptr; }
  // True after a resync failed for good (all attempts used): the session cannot continue,
  // can_advance_tick() is false and new HELLOs are rejected (FailClosed). Cleared only by
  // destroying the host (or a later successful start_resync()).
  [[nodiscard]] bool halted() const noexcept { return halted_; }
  [[nodiscard]] std::uint64_t heartbeat_pongs_received() const noexcept {
    return heartbeat_pongs_received_;
  }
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
    Lobby,  // accepted with kCapModhubSync; waiting for Ready statuses and lobby_start()
    AwaitingReady,
    Running,
    ResyncCapturing,
    ResyncStreaming,
    ResyncAwaitingReady,
    ResyncReady,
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
    mf3::core::ModSyncStatus sync_status;  // Lobby phase; Checking until the client reports
    bool lobby_ready_mark = false;         // Lobby phase; LOBBY_READY
    TimeMs status_window_start_ms = 0;
    std::uint32_t statuses_in_window = 0;

    PeerSlot(ConnectionId id, std::unique_ptr<mf3::core::ITransport> stream)
        : conn_id(id), conn(std::move(stream)) {}
  };

  struct DrainingSlot {
    FramedConnection conn;
    std::optional<TimeMs> started_ms;
  };

  struct ActiveResyncState;

  [[nodiscard]] static bool is_resync_phase(PeerPhase phase) noexcept;
  [[nodiscard]] static bool is_active_session_phase(PeerPhase phase) noexcept;
  [[nodiscard]] mf3::core::HostHandshakeConfig handshake_config() const noexcept;
  void process_peer_frame(PeerSlot& slot, const mf3::core::Frame& frame, TimeMs now_ms,
                          bool& dropped);
  void handle_hello(PeerSlot& slot, const mf3::core::HelloReq& req, TimeMs now_ms, bool& dropped);
  void handle_join_ready(PeerSlot& slot, const mf3::core::JoinReady& msg, TimeMs now_ms,
                         bool& dropped);
  void handle_mod_sync_status(PeerSlot& slot, const mf3::core::ModSyncStatusMsg& msg, TimeMs now_ms,
                              bool& dropped);
  void handle_lobby_ready(PeerSlot& slot, const mf3::core::LobbyReady& msg, TimeMs now_ms,
                          bool& dropped);
  // Counts one lobby message of `slot` against lobby_max_status_per_second; false (and the peer
  // dropped) on a flood.
  [[nodiscard]] bool lobby_rate_ok(PeerSlot& slot, TimeMs now_ms, bool& dropped);
  [[nodiscard]] mf3::core::LobbyStateMsg lobby_state_message() const;
  void pump_lobby_state(TimeMs now_ms);
  struct LobbySaveOut;
  void handle_lobby_save_req(PeerSlot& slot, const mf3::core::LobbySaveReq& msg, TimeMs now_ms,
                             bool& dropped);
  void handle_lobby_save_abort(PeerSlot& slot, const mf3::core::LobbySaveAbort& msg, TimeMs now_ms,
                               bool& dropped);
  void pump_lobby_saves(TimeMs now_ms);
  // Ends the transfer to `conn_id` without the save: LOBBY_SAVE_ABORT (unless by the client)
  // and HostLobbySaveFailed.
  void fail_lobby_save(ConnectionId conn_id, mf3::core::LobbySaveError error, bool by_client,
                       TimeMs now_ms);
  void handle_cmd_submit(PeerSlot& slot, const mf3::core::CmdSubmit& msg);
  void handle_sim_control_req(PeerSlot& slot, const mf3::core::SimControlReq& msg);
  void handle_tick_done(PeerSlot& slot, const mf3::core::TickDone& msg, TimeMs now_ms,
                        bool& dropped);
  void handle_state_sum(PeerSlot& slot, const mf3::core::StateSum& msg, TimeMs now_ms,
                        bool& dropped);
  void handle_resync_ready(PeerSlot& slot, const mf3::core::ResyncReady& msg, TimeMs now_ms,
                           bool& dropped);
  void handle_resync_abort(PeerSlot& slot, const mf3::core::ResyncAbort& msg, TimeMs now_ms,
                           bool& dropped);
  void handle_heartbeat_ping(PeerSlot& slot, const mf3::core::HeartbeatPing& msg);
  void handle_heartbeat_pong(PeerSlot& slot, const mf3::core::HeartbeatPong& msg, TimeMs now_ms);
  void handle_disconnect_msg(PeerSlot& slot, const mf3::core::Disconnect& msg, TimeMs now_ms,
                             bool& dropped);

  void report_desync_findings(const std::vector<mf3::core::DesyncFinding>& findings);
  void pump_resync(TimeMs now_ms);
  // Starts (or restarts after a retriable failure) one capture attempt on active_resync_.
  [[nodiscard]] mf3::core::Result<void> begin_resync_attempt(TimeMs now_ms);
  void pump_host_load(TimeMs now_ms);
  void finish_resync(TimeMs now_ms);
  void abort_host_resync(mf3::core::DisconnectReason reason, std::string_view text, TimeMs now_ms);
  void fail_resync_peer(ConnectionId conn_id, mf3::core::DisconnectReason reason,
                        std::string_view text, TimeMs now_ms);
  void maybe_complete_resync(TimeMs now_ms);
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

  template <class T>
  void broadcast_session(Priority priority, const T& msg) {
    const auto encoded = mf3::core::encode_message(msg);
    if (!encoded) {
      return;
    }
    for (auto& entry : peers_) {
      if (is_active_session_phase(entry.second.phase)) {
        (void)entry.second.conn.enqueue_frame(priority, *encoded);
        (void)entry.second.conn.flush();
      }
    }
  }

  HostConfig cfg_;
  mf3::core::Sequencer sequencer_;
  mf3::core::HostPacer pacer_;
  mf3::core::DesyncDetector desync_;
  mf3::core::ISaveProvider* save_provider_ = nullptr;
  const mf3::core::ISha256* sha256_ = nullptr;

  std::optional<mf3::core::ModManifestMsg> mod_manifest_;
  mf3::core::ILobbySaveSource* lobby_save_source_ = nullptr;
  std::map<ConnectionId, std::unique_ptr<LobbySaveOut>> lobby_saves_;
  LobbyDetails lobby_details_;
  bool lobby_state_dirty_ = false;
  std::optional<TimeMs> last_lobby_state_ms_;
  bool lobby_started_ = false;
  bool session_started_ = false;
  bool desync_detected_ = false;
  bool halted_ = false;
  bool resync_pending_start_ = false;
  ConnectionId next_conn_id_ = 1;
  mf3::core::ClientId next_client_id_ = 1;
  std::uint64_t host_seq_ = 0;
  std::uint64_t next_transfer_id_ = 1;
  std::uint64_t heartbeat_pongs_received_ = 0;
  std::unique_ptr<ActiveResyncState> active_resync_;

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

  std::uint64_t max_resync_save_bytes = std::uint64_t{512} * 1024 * 1024;
  std::uint64_t max_resync_compressed_bytes = std::uint64_t{576} * 1024 * 1024;

  TimeMs heartbeat_interval_ms = 1000;
  TimeMs idle_timeout_ms = 10000;
  TimeMs loading_timeout_ms = 300000;
  TimeMs eof_drain_timeout_ms = kDefaultEofTimeoutMs;
  TimeMs resync_stall_timeout_ms = 30000;
  TimeMs resync_load_timeout_ms = 300000;
  TimeMs resync_total_timeout_ms = 600000;  // same default as HostConfig (docs/PROTOCOL.md §5)
  // In the lobby the client drops the host after this long without any frame from it.
  TimeMs lobby_idle_timeout_ms = 60000;
  // Lobby save transfer (D-128): a request or transfer without progress for this long fails
  // with Timeout (the connection stays). The size limits are max_resync_*_bytes.
  TimeMs lobby_save_stall_timeout_ms = 30000;
  // While Desynced the client waits for RESYNC_START while the host captures the
  // save. The idle limit there is max(idle_timeout_ms, resync_capture_timeout_ms + 5000).
  // Keep >= the host's resync_capture_timeout_ms.
  TimeMs resync_capture_timeout_ms = 60000;
};

enum class ClientState : std::uint8_t {
  Idle,
  HandshakeSent,
  Lobby,  // accepted with kCapModhubSync: manifest, mod synchronization, LOBBY_START
  LoadingSave,
  WaitingStart,
  Running,
  Desynced,
  ResyncReceiving,
  ResyncLoading,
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

// MOD_MANIFEST arrived. The state is Lobby; report with send_mod_status(). `replaced` is true
// when the host selected another save in the open lobby (D-131): the manifest replaces the
// previous one, the host cleared the ready mark and the status of this client, and the
// LOBBY_STATE that follows names the new save.
struct ClientModManifest {
  mf3::core::ModSyncManifest manifest;
  bool replaced = false;
};

// LOBBY_START arrived: the state is LoadingSave; load the save and call notify_save_loaded().
struct ClientLobbyStarted {
  friend bool operator==(const ClientLobbyStarted&, const ClientLobbyStarted&) = default;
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

// Wall-clock durations of the stages of one resync, as seen by a client, in milliseconds.
// Diagnostics only: the struct never takes part in event equality. decompress/sha/write are the
// time spent inside the respective calls (pump thread).
struct ClientResyncTimings {
  // RESYNC_START received -> RESYNC_END received (network receive plus decompress/write).
  std::uint64_t receive_ms = 0;
  // RESYNC_END received -> game reported the save loaded and verified (RESYNC_READY sent).
  std::uint64_t load_ms = 0;
  // RESYNC_READY sent -> SESSION_START received (host waiting for other clients and loading).
  std::uint64_t wait_start_ms = 0;
  // RESYNC_START received -> SESSION_START received.
  std::uint64_t total_ms = 0;
  std::uint64_t decompress_ms = 0;
  std::uint64_t sha_ms = 0;
  std::uint64_t write_ms = 0;
  std::uint64_t chunks_received = 0;

  friend bool operator==(const ClientResyncTimings&, const ClientResyncTimings&) noexcept {
    return true;
  }
};

struct ClientResyncStarted {
  std::uint64_t transfer_id = 0;
  mf3::core::WorldNonce new_world_session_nonce = 0;
  mf3::core::Tick new_start_tick = 0;
  std::uint64_t uncompressed_bytes = 0;
  mf3::core::Hash256 save_sha256{};

  friend bool operator==(const ClientResyncStarted&, const ClientResyncStarted&) = default;
};

struct ClientResyncCompleted {
  std::uint64_t transfer_id = 0;
  mf3::core::WorldNonce new_world_session_nonce = 0;
  mf3::core::Tick new_start_tick = 0;
  mf3::core::Hash256 save_sha256{};
  std::uint64_t compressed_bytes = 0;
  ClientResyncTimings timings{};

  friend bool operator==(const ClientResyncCompleted&, const ClientResyncCompleted&) = default;
};

struct ClientResyncFailed {
  std::uint64_t transfer_id = 0;
  mf3::core::DisconnectReason reason = mf3::core::DisconnectReason::ResyncFailed;

  friend bool operator==(const ClientResyncFailed&, const ClientResyncFailed&) = default;
};

// The lobby save arrived complete, hashed to `save_sha256` and was committed by the sink.
struct ClientLobbySaveReceived {
  std::uint64_t transfer_id = 0;
  mf3::core::Hash256 save_sha256{};
  std::uint64_t uncompressed_bytes = 0;

  friend bool operator==(const ClientLobbySaveReceived&, const ClientLobbySaveReceived&) = default;
};

// A lobby save request or transfer ended without the save (`by_host`: the host refused or
// aborted it). Nothing was committed; the lobby connection stays.
struct ClientLobbySaveFailed {
  std::uint64_t transfer_id = 0;
  mf3::core::LobbySaveError error = mf3::core::LobbySaveError::Cancelled;
  bool by_host = false;

  friend bool operator==(const ClientLobbySaveFailed&, const ClientLobbySaveFailed&) = default;
};

using ClientEvent =
    std::variant<ClientHandshakeAccepted, ClientModManifest, ClientLobbyStarted,
                 ClientHandshakeRejected, ClientSessionStarted, ClientCommandAcked,
                 ClientPeerJoined, ClientPeerLeft, ClientDesyncNoticed, ClientDisconnected,
                 ClientResyncStarted, ClientResyncCompleted, ClientResyncFailed,
                 ClientLobbySaveReceived, ClientLobbySaveFailed>;

// Where the lobby save transfer of a client stands (LockstepClient::lobby_save_progress()).
struct LobbySaveProgress {
  enum class State : std::uint8_t {
    Idle,       // nothing requested
    Requested,  // LOBBY_SAVE_REQ sent, waiting for LOBBY_SAVE_START
    Receiving,  // chunks arriving
    Done,       // committed (ClientLobbySaveReceived)
    Failed,     // ended without the save (ClientLobbySaveFailed); `error` says why
  };
  State state = State::Idle;
  std::uint64_t transfer_id = 0;
  mf3::core::Hash256 save_sha256{};  // the requested save
  std::uint64_t received_bytes = 0;  // decompressed bytes written so far
  std::uint64_t total_bytes = 0;     // announced size (0 until LOBBY_SAVE_START)
  std::optional<mf3::core::LobbySaveError> error;

  friend bool operator==(const LobbySaveProgress&, const LobbySaveProgress&) = default;
};

class LockstepClient {
 public:
  LockstepClient(std::unique_ptr<mf3::core::ITransport> transport, ClientConfig config);
  LockstepClient(std::unique_ptr<mf3::core::ITransport> transport, ClientConfig config,
                 mf3::core::ISaveProvider* save_provider, const mf3::core::ISha256* sha256);
  LockstepClient(const LockstepClient&) = delete;
  LockstepClient& operator=(const LockstepClient&) = delete;
  LockstepClient(LockstepClient&&) = delete;
  LockstepClient& operator=(LockstepClient&&) = delete;
  ~LockstepClient();

  void set_resync_handlers(mf3::core::ISaveProvider& provider,
                           const mf3::core::ISha256& sha256) noexcept {
    save_provider_ = &provider;
    sha256_ = &sha256;
  }
  void clear_resync_handlers() noexcept {
    save_provider_ = nullptr;
    sha256_ = nullptr;
  }

  // Sends HELLO_REQ over the connected stream. With client_caps containing kCapModhubSync the
  // client waits in ClientState::Lobby after HELLO_ACCEPT (see LockstepHost, lobby phase); a host
  // without a manifest rejects it with FailClosed. Without the bit nothing changes.
  [[nodiscard]] mf3::core::Result<void> start(TimeMs now_ms);

  void poll(TimeMs now_ms);

  // Lobby phase: reports the mod synchronization status to the host (any number of times, at most
  // HostConfig::lobby_max_status_per_second per second). Fails with OutOfOrder outside the lobby
  // or before the manifest arrived.
  [[nodiscard]] mf3::core::Result<void> send_mod_status(const mf3::core::ModSyncStatus& status);
  // The manifest received in the lobby, or nullptr.
  [[nodiscard]] const mf3::core::ModSyncManifest* mod_manifest() const noexcept {
    return manifest_ ? &*manifest_ : nullptr;
  }
  // Lobby phase: sends the player's ready mark (LOBBY_READY). Same rules as send_mod_status.
  [[nodiscard]] mf3::core::Result<void> send_lobby_ready(bool ready);
  // The last LOBBY_STATE received, or nullptr; the revision grows with every one received.
  [[nodiscard]] const mf3::core::LobbyStateMsg* lobby_state() const noexcept {
    return lobby_state_ ? &*lobby_state_ : nullptr;
  }
  [[nodiscard]] std::uint32_t lobby_state_revision() const noexcept { return lobby_state_rev_; }

  // Lobby save transfer (D-128). The sink stores a received save and `sha256` verifies it; both
  // must outlive the client (nullptr detaches).
  void set_lobby_save_sink(mf3::core::ILobbySaveSink* sink,
                           const mf3::core::ISha256* sha256) noexcept {
    lobby_save_sink_ = sink;
    lobby_save_sha256_ = sha256;
  }
  // Asks the host for the lobby save (LOBBY_STATE's save hash). Fails with OutOfOrder outside the
  // lobby, before a LOBBY_STATE with a save hash or while a request or transfer runs, and with
  // BadValue without a sink or a SHA-256. A previous Done / Failed result is replaced.
  [[nodiscard]] mf3::core::Result<void> request_lobby_save(TimeMs now_ms);
  // Ends a running request or transfer (LOBBY_SAVE_ABORT Cancelled, partial file removed); no-op
  // when nothing runs.
  void cancel_lobby_save(TimeMs now_ms);
  [[nodiscard]] const LobbySaveProgress& lobby_save_progress() const noexcept {
    return lobby_save_progress_;
  }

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
  [[nodiscard]] bool resync_in_progress() const noexcept {
    return state_ == ClientState::ResyncReceiving || state_ == ClientState::ResyncLoading ||
           (state_ == ClientState::WaitingStart && resync_waiting_session_start_);
  }
  [[nodiscard]] bool transport_open() const noexcept { return conn_.is_open(); }
  [[nodiscard]] mf3::core::ClientId client_id() const noexcept { return client_id_; }
  [[nodiscard]] mf3::core::CompanyId assigned_company_id() const noexcept {
    return assigned_company_id_;
  }
  [[nodiscard]] mf3::core::WorldNonce nonce() const noexcept { return nonce_; }
  [[nodiscard]] const mf3::core::Hash256& expected_save_sha256() const noexcept {
    return expected_save_sha256_;
  }
  [[nodiscard]] std::uint64_t lua_seed() const noexcept { return lua_seed_; }
  [[nodiscard]] mf3::core::Tick next_tick() const noexcept { return barrier_.next_tick(); }
  [[nodiscard]] std::uint32_t input_delay_ticks() const noexcept { return input_delay_ticks_; }
  [[nodiscard]] std::uint32_t state_sum_interval_ticks() const noexcept {
    return state_sum_interval_ticks_;
  }
  [[nodiscard]] bool paused() const noexcept { return paused_; }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sim_speed_; }
  [[nodiscard]] std::uint32_t last_rtt_ms() const noexcept { return last_rtt_ms_; }
  [[nodiscard]] std::uint64_t heartbeat_pongs_received() const noexcept {
    return heartbeat_pongs_received_;
  }
  [[nodiscard]] const std::vector<mf3::core::PeerInfo>& peers() const noexcept { return peers_; }

  [[nodiscard]] std::vector<ClientEvent> take_events();

 private:
  struct ActiveClientResync;

  void handle_frame(const mf3::core::Frame& frame, TimeMs now_ms);
  void handle_hello_accept(const mf3::core::HelloAccept& msg, TimeMs now_ms);
  void handle_hello_reject(const mf3::core::FrameHeader& header, const mf3::core::HelloReject& msg,
                           TimeMs now_ms);
  void handle_session_start(const mf3::core::SessionStart& msg, TimeMs now_ms);
  void handle_mod_manifest(mf3::core::ModManifestMsg msg, TimeMs now_ms);
  void handle_lobby_start(TimeMs now_ms);
  void handle_lobby_save_start(const mf3::core::LobbySaveStart& msg, TimeMs now_ms);
  void handle_lobby_save_chunk(const mf3::core::LobbySaveChunk& msg, TimeMs now_ms);
  void handle_lobby_save_end(const mf3::core::LobbySaveEnd& msg, TimeMs now_ms);
  void handle_lobby_save_abort(const mf3::core::LobbySaveAbort& msg, TimeMs now_ms);
  void pump_lobby_save(TimeMs now_ms);
  // Ends the running request or transfer without the save; `notify_host` sends LOBBY_SAVE_ABORT.
  void fail_lobby_save(mf3::core::LobbySaveError error, bool by_host, bool notify_host);
  void handle_tick_bundle(mf3::core::TickBundle bundle, TimeMs now_ms);
  void handle_resync_start(const mf3::core::ResyncStart& msg, TimeMs now_ms);
  void handle_resync_chunk(const mf3::core::ResyncChunk& msg, TimeMs now_ms);
  void handle_resync_end(const mf3::core::ResyncEnd& msg, TimeMs now_ms);
  void handle_resync_abort(const mf3::core::ResyncAbort& msg, TimeMs now_ms);
  void pump_resync_loading(TimeMs now_ms);
  void abort_resync(std::uint64_t transfer_id, mf3::core::DisconnectReason reason,
                    std::string_view message, TimeMs now_ms);
  void send_heartbeat_if_due(TimeMs now_ms);
  void fail_protocol(std::string_view message, std::optional<TimeMs> now_ms = std::nullopt);
  void transition_disconnected(mf3::core::DisconnectReason reason, std::string_view message,
                               bool graceful_close, std::optional<TimeMs> now_ms = std::nullopt);

  FramedConnection conn_;
  ClientConfig cfg_;
  mf3::core::TickBarrier barrier_;
  ClientState state_ = ClientState::Idle;
  mf3::core::ISaveProvider* save_provider_ = nullptr;
  const mf3::core::ISha256* sha256_ = nullptr;

  mf3::core::ClientId client_id_ = 0;
  mf3::core::CompanyId assigned_company_id_ = 0;
  mf3::core::WorldNonce nonce_ = 0;
  std::optional<mf3::core::WorldNonce> previous_nonce_;
  std::uint64_t lua_seed_ = 0;
  std::uint32_t input_delay_ticks_ = 2;
  std::uint32_t state_sum_interval_ticks_ = 30;
  bool paused_ = false;
  std::uint8_t sim_speed_ = 1;
  mf3::core::Hash256 expected_save_sha256_{};
  std::optional<mf3::core::ModSyncManifest> manifest_;
  std::optional<mf3::core::LobbyStateMsg> lobby_state_;
  std::uint32_t lobby_state_rev_ = 0;
  mf3::core::ILobbySaveSink* lobby_save_sink_ = nullptr;
  const mf3::core::ISha256* lobby_save_sha256_ = nullptr;
  std::unique_ptr<detail::LobbySaveReceiver> lobby_save_rx_;
  LobbySaveProgress lobby_save_progress_;
  TimeMs lobby_save_last_ms_ = 0;

  std::uint64_t next_client_seq_ = 1;
  TimeMs phase_entered_ms_ = 0;
  TimeMs last_activity_ms_ = 0;
  TimeMs last_ping_sent_ms_ = 0;
  std::uint32_t last_rtt_ms_ = 0;
  std::uint64_t heartbeat_pongs_received_ = 0;

  bool resync_waiting_session_start_ = false;
  std::uint64_t completed_resync_transfer_id_ = 0;
  std::uint64_t completed_resync_compressed_bytes_ = 0;
  TimeMs resync_started_ms_ = 0;
  ClientResyncTimings completed_resync_timings_;
  TimeMs completed_resync_ready_ms_ = 0;
  mf3::core::Tick completed_resync_start_tick_ = 0;
  std::unique_ptr<ActiveClientResync> resync_;
  // Reused decompression output buffer (allocated once, not zeroed per chunk).
  std::vector<std::uint8_t> resync_out_buf_;

  std::vector<mf3::core::PeerInfo> peers_;
  std::vector<ClientEvent> events_;
};

}  // namespace mf3::net
