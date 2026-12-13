#include "mf3/net/session.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <set>
#include <string>
#include <utility>

#include "lobby_save_transfer.hpp"
#include "mf3/core/modset/mod_sync_codec.hpp"

namespace mf3::net {
namespace {

using mf3::core::CmdAck;
using mf3::core::CmdRejectReason;
using mf3::core::CmdSubmit;
using mf3::core::DesyncFinding;
using mf3::core::DesyncNotice;
using mf3::core::Disconnect;
using mf3::core::DisconnectReason;
using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::FirstFrameAction;
using mf3::core::Frame;
using mf3::core::FrameHeader;
using mf3::core::FrameLimits;
using mf3::core::Hash256;
using mf3::core::HeartbeatPing;
using mf3::core::HeartbeatPong;
using mf3::core::HelloAccept;
using mf3::core::HelloReject;
using mf3::core::HelloReq;
using mf3::core::HostHandshakeConfig;
using mf3::core::ISaveReader;
using mf3::core::ISaveWriter;
using mf3::core::ISha256Stream;
using mf3::core::JoinReady;
using mf3::core::LobbyPlayer;
using mf3::core::LobbyReady;
using mf3::core::LobbySaveAbort;
using mf3::core::LobbySaveChunk;
using mf3::core::LobbySaveEnd;
using mf3::core::LobbySaveError;
using mf3::core::LobbySaveReq;
using mf3::core::LobbySaveStart;
using mf3::core::LobbyStart;
using mf3::core::LobbyStateMsg;
using mf3::core::ModManifestMsg;
using mf3::core::ModSyncManifest;
using mf3::core::ModSyncStatus;
using mf3::core::ModSyncStatusMsg;
using mf3::core::MsgType;
using mf3::core::PeerInfo;
using mf3::core::PeerJoined;
using mf3::core::PeerLeft;
using mf3::core::Phase;
using mf3::core::RejectReason;
using mf3::core::Result;
using mf3::core::ResyncAbort;
using mf3::core::ResyncChunk;
using mf3::core::ResyncCodec;
using mf3::core::ResyncEnd;
using mf3::core::ResyncReady;
using mf3::core::ResyncStart;
using mf3::core::SaveMetadata;
using mf3::core::SequencerConfig;
using mf3::core::SessionStart;
using mf3::core::SimControlAction;
using mf3::core::SimControlReq;
using mf3::core::StateSum;
using mf3::core::Tick;
using mf3::core::TickBundle;
using mf3::core::TickDone;
using mf3::core::WorldNonce;
using mf3::core::ZstdStreamCompressor;
using mf3::core::ZstdStreamDecompressor;

constexpr std::size_t kMaxIncomingBytesPerPoll = std::size_t{2} * 1024 * 1024;
constexpr std::size_t kResyncReadChunkSize = std::size_t{64} * 1024;
constexpr std::size_t kResyncDecompressBufSize = std::size_t{64} * 1024;

HostConfig sanitize_host_config(HostConfig cfg) noexcept {
  cfg.max_clients = std::min<std::uint32_t>(
      cfg.max_clients, static_cast<std::uint32_t>(mf3::core::kMaxPeersInHello));
  cfg.max_cmd_data_bytes = std::min(cfg.max_cmd_data_bytes, mf3::core::kMaxCmdData);
  cfg.max_cmd_bytes_per_tick = std::min<std::uint32_t>(
      cfg.max_cmd_bytes_per_tick, static_cast<std::uint32_t>(mf3::core::kMaxBundleCmdBytes));
  cfg.resync_chunk_bytes =
      std::clamp<std::size_t>(cfg.resync_chunk_bytes, 1, mf3::core::kMaxResyncChunk);
  cfg.resync_compression_level =
      std::clamp(cfg.resync_compression_level, mf3::core::kMinResyncCompressionLevel,
                 mf3::core::kMaxResyncCompressionLevel);
  cfg.resync_max_chunks_per_poll = std::max<std::uint32_t>(1, cfg.resync_max_chunks_per_poll);
  cfg.resync_send_high_water_bytes = std::max<std::size_t>(1, cfg.resync_send_high_water_bytes);
  cfg.resync_max_attempts = std::max<std::uint32_t>(1, cfg.resync_max_attempts);
  return cfg;
}

SequencerConfig make_sequencer_config(const HostConfig& cfg) noexcept {
  SequencerConfig sc;
  sc.input_delay_ticks = cfg.input_delay_ticks;
  sc.max_cmd_bytes_per_tick = cfg.max_cmd_bytes_per_tick;
  sc.max_cmd_bytes = cfg.max_cmd_data_bytes;
  sc.initial_paused = cfg.initial_paused;
  sc.initial_sim_speed = cfg.initial_sim_speed;
  return sc;
}

std::uint32_t make_desync_window(const HostConfig& cfg) noexcept {
  const std::uint64_t scaled = static_cast<std::uint64_t>(cfg.state_sum_interval_ticks) * 8ULL;
  return static_cast<std::uint32_t>(std::max<std::uint64_t>(64ULL, scaled));
}

// World session nonce of the session that follows a resync: splitmix64 finalizer over
// old_nonce ^ (transfer_id * golden-ratio constant). Own code (the game bridge only mixes
// nonces into seeds, it has no nonce derivation to share). Never zero, never old_nonce.
WorldNonce derive_resync_nonce(WorldNonce old_nonce, std::uint64_t transfer_id) noexcept {
  std::uint64_t z = old_nonce ^ (transfer_id * 0x9E3779B97F4A7C15ULL);
  z += 0x9E3779B97F4A7C15ULL;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
  z ^= z >> 31;
  if (z == old_nonce) {
    ++z;
  }
  if (z == 0) {
    z = 1;
    if (z == old_nonce) {
      z = 2;
    }
  }
  return z;
}

// Adds the wall-clock time of its scope to an accumulator (resync stage diagnostics).
class ScopedAccumulate {
 public:
  explicit ScopedAccumulate(std::chrono::nanoseconds& total) noexcept
      : total_(total), start_(std::chrono::steady_clock::now()) {}
  ScopedAccumulate(const ScopedAccumulate&) = delete;
  ScopedAccumulate& operator=(const ScopedAccumulate&) = delete;
  ~ScopedAccumulate() { total_ += std::chrono::steady_clock::now() - start_; }

 private:
  std::chrono::nanoseconds& total_;
  std::chrono::steady_clock::time_point start_;
};

std::uint64_t to_ms(std::chrono::nanoseconds ns) noexcept {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(ns).count());
}

std::uint64_t elapsed_ms(TimeMs from, TimeMs to) noexcept { return to >= from ? to - from : 0; }

detail::LobbySaveLimits lobby_save_limits(const HostConfig& cfg) noexcept {
  detail::LobbySaveLimits l;
  l.chunk_bytes = cfg.resync_chunk_bytes;
  l.max_save_bytes = cfg.max_resync_save_bytes;
  l.max_compressed_bytes = cfg.max_resync_compressed_bytes;
  l.compression_level = cfg.resync_compression_level;
  return l;
}

detail::LobbySaveLimits lobby_save_limits(const ClientConfig& cfg) noexcept {
  detail::LobbySaveLimits l;
  l.max_save_bytes = cfg.max_resync_save_bytes;
  l.max_compressed_bytes = cfg.max_resync_compressed_bytes;
  return l;
}

bool is_zero_hash(const Hash256& h) noexcept {
  return std::ranges::all_of(h, [](std::uint8_t b) { return b == 0; });
}

}  // namespace

struct LockstepHost::LobbySaveOut {
  std::unique_ptr<detail::LobbySaveSender> sender;
  std::uint64_t transfer_id = 0;
  TimeMs last_progress_ms = 0;
  mf3::core::Bytes buf;
};

struct LockstepHost::ActiveResyncState {
  enum class Stage : std::uint8_t {
    Capturing,
    Transferring,
    HostLoading,  // all clients ready, host loads the snapshot into its own game
    RetryWait,    // attempt failed on the host side, waiting before the next attempt
  };

  struct PeerStream {
    std::unique_ptr<ISaveReader> reader;
    std::unique_ptr<ZstdStreamCompressor> compressor;
    mf3::core::Bytes read_buf;
    std::size_t read_pos = 0;
    std::size_t read_len = 0;
    bool reader_eof = false;
    mf3::core::Bytes chunk_buf;
    std::uint64_t uncompressed_read = 0;
    std::uint64_t compressed_sent = 0;
    TimeMs last_progress_ms = 0;
    // Streaming SHA-256 of the bytes read (first reader only, when an ISha256 is attached).
    std::unique_ptr<mf3::core::ISha256Stream> sha;
  };

  std::uint64_t transfer_id = 0;
  std::uint32_t attempt = 1;
  // True once any client was sent RESYNC_START in this attempt: a retry is then impossible
  // (clients treat RESYNC_ABORT as final).
  bool clients_notified = false;
  bool sha_assigned = false;
  TimeMs retry_at_ms = 0;
  TimeMs host_load_started_ms = 0;
  WorldNonce old_nonce = 0;
  WorldNonce new_nonce = 0;
  Stage stage = Stage::Capturing;
  TimeMs started_ms = 0;
  TimeMs transfer_started_ms = 0;
  // Diagnostics (HostResyncTimings).
  TimeMs first_started_ms = 0;
  TimeMs last_stream_end_ms = 0;
  std::chrono::nanoseconds read_time{0};
  std::chrono::nanoseconds sha_time{0};
  std::chrono::nanoseconds compress_time{0};
  std::uint64_t transfer_polls = 0;
  std::uint64_t chunks_sent = 0;
  SaveMetadata meta;
  std::uint64_t last_compressed_bytes = 0;
  std::map<ConnectionId, PeerStream> streams;
  std::set<mf3::core::ClientId> reported_failures;
};

struct LockstepClient::ActiveClientResync {
  std::uint64_t transfer_id = 0;
  WorldNonce new_nonce = 0;
  Tick new_start_tick = 0;
  std::uint64_t expected_compressed_bytes = 0;
  std::uint64_t expected_uncompressed_bytes = 0;
  Hash256 expected_sha256{};
  std::uint64_t received_compressed_bytes = 0;
  std::uint64_t decompressed_bytes = 0;
  TimeMs started_ms = 0;
  TimeMs last_progress_ms = 0;
  // Diagnostics (ClientResyncTimings).
  TimeMs end_received_ms = 0;
  std::chrono::nanoseconds decompress_time{0};
  std::chrono::nanoseconds sha_time{0};
  std::chrono::nanoseconds write_time{0};
  std::uint64_t chunks_received = 0;
  std::unique_ptr<ZstdStreamDecompressor> decompressor;
  std::unique_ptr<ISha256Stream> sha256_stream;
  std::unique_ptr<ISaveWriter> writer;
};

Result<void> validate_host_config(const HostConfig& config) noexcept {
  if (config.max_clients > mf3::core::kMaxPeersInHello) {
    return fail(Errc::TooLarge);
  }
  if (config.max_cmd_data_bytes > mf3::core::kMaxCmdData) {
    return fail(Errc::TooLarge);
  }
  if (config.max_cmd_bytes_per_tick > mf3::core::kMaxBundleCmdBytes) {
    return fail(Errc::TooLarge);
  }
  if (!mf3::core::is_valid_sim_speed(config.initial_sim_speed)) {
    return fail(Errc::BadValue);
  }
  if (config.resync_chunk_bytes == 0) {
    return fail(Errc::BadValue);
  }
  if (config.resync_chunk_bytes > mf3::core::kMaxResyncChunk) {
    return fail(Errc::TooLarge);
  }
  if (config.resync_compression_level < mf3::core::kMinResyncCompressionLevel ||
      config.resync_compression_level > mf3::core::kMaxResyncCompressionLevel) {
    return fail(Errc::BadValue);
  }
  if (config.max_resync_save_bytes == 0 || config.max_resync_compressed_bytes == 0 ||
      config.resync_max_chunks_per_poll == 0 || config.resync_send_high_water_bytes == 0) {
    return fail(Errc::BadValue);
  }
  return {};
}

// ---- LockstepHost ----------------------------------------------------------

LockstepHost::LockstepHost(HostConfig config) : LockstepHost(config, nullptr) {}

LockstepHost::LockstepHost(HostConfig config, mf3::core::ISaveProvider* save_provider)
    : LockstepHost(config, save_provider, nullptr) {}

LockstepHost::LockstepHost(HostConfig config, mf3::core::ISaveProvider* save_provider,
                           const mf3::core::ISha256* sha256)
    : cfg_(sanitize_host_config(config)),
      sequencer_(cfg_.world_session_nonce, cfg_.start_tick, make_sequencer_config(cfg_)),
      pacer_(cfg_.world_session_nonce, cfg_.max_lead_ticks),
      desync_(cfg_.world_session_nonce, make_desync_window(cfg_)),
      save_provider_(save_provider),
      sha256_(sha256) {}

LockstepHost::~LockstepHost() {
  if (active_resync_ != nullptr && save_provider_ != nullptr) {
    save_provider_->release_snapshot(active_resync_->transfer_id);
  }
}

bool LockstepHost::is_resync_phase(PeerPhase phase) noexcept {
  return phase == PeerPhase::ResyncCapturing || phase == PeerPhase::ResyncStreaming ||
         phase == PeerPhase::ResyncAwaitingReady || phase == PeerPhase::ResyncReady;
}

bool LockstepHost::is_active_session_phase(PeerPhase phase) noexcept {
  return phase == PeerPhase::Running || is_resync_phase(phase);
}

HostHandshakeConfig LockstepHost::handshake_config() const noexcept {
  HostHandshakeConfig hc;
  hc.game_build = cfg_.game_build;
  hc.hook_set_sha256 = cfg_.hook_set_sha256;
  hc.mod_set_sha256 = cfg_.mod_set_sha256;
  hc.save_sha256 = cfg_.save_sha256;
  hc.max_clients = cfg_.max_clients;
  hc.fail_closed = cfg_.fail_closed || halted_;
  hc.session_in_progress =
      session_started_ || sequencer_.next_tick() > cfg_.start_tick || resync_in_progress();
  hc.lobby_available = mod_manifest_.has_value();
  hc.lobby_closed = lobby_started_;
  return hc;
}

Result<ConnectionId> LockstepHost::accept_connection(std::unique_ptr<mf3::core::ITransport> stream,
                                                     TimeMs now_ms) {
  if (stream == nullptr || !stream->is_open()) {
    return fail(Errc::Closed);
  }
  if (pending_handshake_count() >= cfg_.max_pending_handshakes) {
    stream->close();
    return fail(Errc::TooLarge);
  }

  const ConnectionId conn_id = next_conn_id_++;
  auto [it, inserted] = peers_.try_emplace(conn_id, conn_id, std::move(stream));
  if (!inserted) {
    return fail(Errc::OutOfOrder);
  }
  it->second.phase = PeerPhase::AwaitingHello;
  it->second.phase_entered_ms = now_ms;
  it->second.last_activity_ms = now_ms;
  it->second.last_ping_sent_ms = now_ms;
  return conn_id;
}

void LockstepHost::poll(TimeMs now_ms) {
  std::vector<ConnectionId> ids;
  ids.reserve(peers_.size());
  for (const auto& entry : peers_) {
    ids.push_back(entry.first);
  }

  for (const ConnectionId conn_id : ids) {
    const auto it = peers_.find(conn_id);
    if (it == peers_.end()) {
      continue;
    }
    PeerSlot& slot = it->second;
    (void)slot.conn.flush(now_ms);
    const auto pump_res = slot.conn.pump_incoming(kMaxIncomingBytesPerPoll);

    bool dropped = false;
    while (auto frame_res = slot.conn.poll_frame()) {
      if (!frame_res->has_value()) {
        const bool send_disc = slot.phase != PeerPhase::AwaitingHello;
        drop_peer(conn_id, DisconnectReason::ProtoError, send_disc, "frame decode error", now_ms);
        dropped = true;
        break;
      }
      process_peer_frame(slot, **frame_res, now_ms, dropped);
      if (dropped) {
        break;
      }
    }

    if (!dropped && !pump_res) {
      drop_peer(conn_id, DisconnectReason::Normal, false, "transport closed", now_ms);
    }
  }

  check_timeouts_and_heartbeats(now_ms);
  pump_lobby_state(now_ms);
  pump_lobby_saves(now_ms);

  if (resync_pending_start_ && !resync_in_progress() && save_provider_ != nullptr) {
    (void)start_resync(now_ms);
  }
  if (resync_in_progress()) {
    pump_resync(now_ms);
  }

  pump_draining(now_ms);
}

void LockstepHost::process_peer_frame(PeerSlot& slot, const Frame& frame, TimeMs now_ms,
                                      bool& dropped) {
  if (slot.phase == PeerPhase::AwaitingHello) {
    const FirstFrameAction action = mf3::core::classify_first_frame(frame.header);
    if (action == FirstFrameAction::Close) {
      drop_peer(slot.conn_id, DisconnectReason::ProtoError, false, "expected HelloReq", now_ms);
      dropped = true;
      return;
    }
    if (action == FirstFrameAction::RejectProtoMismatch) {
      reject_peer(slot.conn_id, RejectReason::ProtoMismatch, "protocol version mismatch", now_ms);
      dropped = true;
      return;
    }
    const auto req = HelloReq::decode(frame.payload);
    if (!req) {
      reject_peer(slot.conn_id, RejectReason::BadHandshake, "malformed HelloReq", now_ms);
      dropped = true;
      return;
    }
    slot.last_activity_ms = now_ms;
    handle_hello(slot, *req, now_ms, dropped);
    return;
  }

  slot.last_activity_ms = now_ms;
  switch (frame.header.msg_type) {
    case MsgType::JoinReady: {
      const auto msg = JoinReady::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad JoinReady", now_ms);
        dropped = true;
        return;
      }
      handle_join_ready(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::ModSyncStatus: {
      const auto msg = ModSyncStatusMsg::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad ModSyncStatus", now_ms);
        dropped = true;
        return;
      }
      handle_mod_sync_status(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::LobbyReady: {
      const auto msg = LobbyReady::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad LobbyReady", now_ms);
        dropped = true;
        return;
      }
      handle_lobby_ready(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::LobbySaveReq: {
      const auto msg = LobbySaveReq::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad LobbySaveReq", now_ms);
        dropped = true;
        return;
      }
      handle_lobby_save_req(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::LobbySaveAbort: {
      const auto msg = LobbySaveAbort::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad LobbySaveAbort", now_ms);
        dropped = true;
        return;
      }
      handle_lobby_save_abort(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::CmdSubmit: {
      const auto msg = CmdSubmit::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad CmdSubmit", now_ms);
        dropped = true;
        return;
      }
      handle_cmd_submit(slot, *msg);
      return;
    }
    case MsgType::SimControlReq: {
      const auto msg = SimControlReq::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad SimControlReq", now_ms);
        dropped = true;
        return;
      }
      handle_sim_control_req(slot, *msg);
      return;
    }
    case MsgType::TickDone: {
      const auto msg = TickDone::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad TickDone", now_ms);
        dropped = true;
        return;
      }
      handle_tick_done(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::StateSum: {
      const auto msg = StateSum::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad StateSum", now_ms);
        dropped = true;
        return;
      }
      handle_state_sum(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::ResyncReady: {
      const auto msg = ResyncReady::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad ResyncReady", now_ms);
        dropped = true;
        return;
      }
      handle_resync_ready(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::ResyncAbort: {
      const auto msg = ResyncAbort::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad ResyncAbort", now_ms);
        dropped = true;
        return;
      }
      handle_resync_abort(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::HeartbeatPing: {
      const auto msg = HeartbeatPing::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad HeartbeatPing", now_ms);
        dropped = true;
        return;
      }
      handle_heartbeat_ping(slot, *msg);
      return;
    }
    case MsgType::HeartbeatPong: {
      const auto msg = HeartbeatPong::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad HeartbeatPong", now_ms);
        dropped = true;
        return;
      }
      handle_heartbeat_pong(slot, *msg, now_ms);
      return;
    }
    case MsgType::Disconnect: {
      const auto msg = Disconnect::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, false, "bad Disconnect", now_ms);
        dropped = true;
        return;
      }
      handle_disconnect_msg(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::HelloReq:
    case MsgType::HelloAccept:
    case MsgType::HelloReject:
    case MsgType::PeerJoined:
    case MsgType::PeerLeft:
    case MsgType::SessionStart:
    case MsgType::ModManifest:
    case MsgType::LobbyStart:
    case MsgType::LobbyState:
    case MsgType::LobbySaveStart:
    case MsgType::LobbySaveChunk:
    case MsgType::LobbySaveEnd:
    case MsgType::CmdAck:
    case MsgType::TickBundle:
    case MsgType::DesyncNotice:
    case MsgType::ResyncStart:
    case MsgType::ResyncChunk:
    case MsgType::ResyncEnd:
      drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected client message",
                now_ms);
      dropped = true;
      return;
  }
}

void LockstepHost::handle_hello(PeerSlot& slot, const HelloReq& req, TimeMs now_ms, bool& dropped) {
  const auto reject_reason = mf3::core::check_hello(
      req, handshake_config(), static_cast<std::uint32_t>(client_to_conn_.size()));
  if (reject_reason.has_value()) {
    reject_peer(slot.conn_id, *reject_reason, "handshake rejected", now_ms);
    dropped = true;
    return;
  }

  const mf3::core::ClientId cid = next_client_id_++;
  const std::vector<PeerInfo> existing = active_peers();

  const bool lobby = (req.client_caps & mf3::core::kCapModhubSync) != 0;

  slot.client_id = cid;
  slot.company_id = cfg_.default_company_id;
  slot.player_name = req.player_name;
  slot.phase = lobby ? PeerPhase::Lobby : PeerPhase::AwaitingReady;
  slot.phase_entered_ms = now_ms;
  slot.last_activity_ms = now_ms;
  slot.last_ping_sent_ms = now_ms;
  slot.conn.set_phase(Phase::Established);
  client_to_conn_[cid] = slot.conn_id;

  HelloAccept accept;
  accept.client_id = cid;
  accept.assigned_company_id = slot.company_id;
  accept.world_session_nonce = sequencer_.nonce();
  accept.lua_seed = cfg_.lua_seed;
  accept.state_sum_interval_ticks = cfg_.state_sum_interval_ticks;
  accept.tick_rate_hz = cfg_.tick_rate_hz;
  accept.save_sha256 = cfg_.save_sha256;
  accept.start_tick = sequencer_.next_tick();
  accept.input_delay_ticks = cfg_.input_delay_ticks;
  accept.paused = sequencer_.paused();
  accept.sim_speed = sequencer_.sim_speed();
  accept.peers = existing;
  (void)slot.conn.send_message(Priority::Control, accept, FrameLimits{}.pre_handshake_max_payload);
  if (lobby && mod_manifest_.has_value()) {  // check_hello() guarantees the manifest is set
    (void)slot.conn.send_message(Priority::Control, *mod_manifest_);
    // The newcomer gets the lobby at once; the others on the next broadcast.
    (void)slot.conn.send_message(Priority::Control, lobby_state_message());
    lobby_state_dirty_ = true;
  }
  (void)slot.conn.flush(now_ms);

  events_.emplace_back(HostClientAccepted{
      .client_id = cid,
      .connection = slot.conn_id,
      .player_name = slot.player_name,
      .lobby = lobby,
  });
}

void LockstepHost::handle_join_ready(PeerSlot& slot, const JoinReady& msg, TimeMs now_ms,
                                     bool& dropped) {
  if (slot.phase != PeerPhase::AwaitingReady) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected JoinReady", now_ms);
    dropped = true;
    return;
  }
  if (msg.world_session_nonce != sequencer_.nonce()) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "wrong nonce in JoinReady", now_ms);
    dropped = true;
    return;
  }
  if (session_started_ || sequencer_.next_tick() > cfg_.start_tick || resync_in_progress()) {
    drop_peer(slot.conn_id, DisconnectReason::ResyncFailed, true, "session already in progress",
              now_ms);
    dropped = true;
    return;
  }
  if (!msg.ok || msg.loaded_save_sha256 != cfg_.save_sha256) {
    drop_peer(slot.conn_id, DisconnectReason::ResyncFailed, true, "save verification failed",
              now_ms);
    dropped = true;
    return;
  }

  const Tick join_tick = sequencer_.next_tick();
  slot.phase = PeerPhase::Running;
  slot.phase_entered_ms = now_ms;
  pacer_.add_client(slot.client_id, join_tick);

  SessionStart start;
  start.world_session_nonce = sequencer_.nonce();
  start.start_tick = join_tick;
  start.paused = sequencer_.paused();
  start.sim_speed = sequencer_.sim_speed();
  (void)slot.conn.send_message(Priority::Control, start);
  (void)slot.conn.flush();

  PeerJoined joined;
  joined.peer = PeerInfo{
      .client_id = slot.client_id,
      .company_id = slot.company_id,
      .player_name = slot.player_name,
  };
  joined.join_tick = join_tick;

  const auto encoded = mf3::core::encode_message(joined);
  if (encoded) {
    for (auto& entry : peers_) {
      if (entry.second.phase == PeerPhase::Running && entry.first != slot.conn_id) {
        (void)entry.second.conn.enqueue_frame(Priority::Control, *encoded);
        (void)entry.second.conn.flush();
      }
    }
  }

  events_.emplace_back(HostClientReady{.client_id = slot.client_id, .join_tick = join_tick});
}

void LockstepHost::handle_mod_sync_status(PeerSlot& slot, const ModSyncStatusMsg& msg,
                                          TimeMs now_ms, bool& dropped) {
  if (slot.phase != PeerPhase::Lobby) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected ModSyncStatus", now_ms);
    dropped = true;
    return;
  }
  if (!lobby_rate_ok(slot, now_ms, dropped)) {
    return;
  }
  if (slot.sync_status != msg.status) {
    lobby_state_dirty_ = true;
  }
  slot.sync_status = msg.status;
  events_.emplace_back(HostClientSyncStatus{.client_id = slot.client_id, .status = msg.status});
}

bool LockstepHost::lobby_rate_ok(PeerSlot& slot, TimeMs now_ms, bool& dropped) {
  constexpr TimeMs kStatusWindowMs = 1000;
  if (now_ms < slot.status_window_start_ms ||
      now_ms - slot.status_window_start_ms >= kStatusWindowMs) {
    slot.status_window_start_ms = now_ms;
    slot.statuses_in_window = 0;
  }
  if (++slot.statuses_in_window > cfg_.lobby_max_status_per_second) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "lobby message flood", now_ms);
    dropped = true;
    return false;
  }
  return true;
}

void LockstepHost::handle_lobby_ready(PeerSlot& slot, const LobbyReady& msg, TimeMs now_ms,
                                      bool& dropped) {
  if (slot.phase != PeerPhase::Lobby) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected LobbyReady", now_ms);
    dropped = true;
    return;
  }
  if (!lobby_rate_ok(slot, now_ms, dropped)) {
    return;
  }
  if (slot.lobby_ready_mark != msg.ready) {
    slot.lobby_ready_mark = msg.ready;
    lobby_state_dirty_ = true;
  }
}

void LockstepHost::handle_lobby_save_req(PeerSlot& slot, const LobbySaveReq& msg, TimeMs now_ms,
                                         bool& dropped) {
  if (slot.phase != PeerPhase::Lobby) {
    if (!lobby_started_) {
      drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected LobbySaveReq",
                now_ms);
      dropped = true;
    }
    return;  // sent before the client saw LOBBY_START: the lobby is over, nothing to send
  }
  if (!lobby_rate_ok(slot, now_ms, dropped)) {
    return;
  }
  lobby_saves_.erase(slot.conn_id);  // a new request replaces a running transfer

  const auto refuse = [&](LobbySaveError error) {
    (void)slot.conn.send_message(Priority::Control,
                                 LobbySaveAbort{.transfer_id = 0, .error = error});
    (void)slot.conn.flush(now_ms);
    events_.emplace_back(HostLobbySaveFailed{
        .client_id = slot.client_id, .transfer_id = 0, .error = error, .by_client = false});
  };
  if (lobby_save_source_ == nullptr || is_zero_hash(cfg_.save_sha256) ||
      msg.save_sha256 != cfg_.save_sha256) {
    refuse(LobbySaveError::Unavailable);
    return;
  }
  auto file = lobby_save_source_->open(msg.save_sha256);
  if (!file) {
    refuse(file.error() == Errc::NotFound ? LobbySaveError::Unavailable
                                          : LobbySaveError::ReadFailed);
    return;
  }
  const std::uint64_t size = file->uncompressed_bytes;
  auto sender = detail::LobbySaveSender::create(std::move(*file), msg.save_sha256, sha256_,
                                                lobby_save_limits(cfg_));
  if (!sender) {
    refuse(sender.error() == Errc::TooLarge ? LobbySaveError::TooLarge
                                            : LobbySaveError::ReadFailed);
    return;
  }
  auto out = std::make_unique<LobbySaveOut>();
  out->sender = std::move(*sender);
  out->transfer_id = next_transfer_id_++;
  out->last_progress_ms = now_ms;
  (void)slot.conn.send_message(Priority::Control, LobbySaveStart{.transfer_id = out->transfer_id,
                                                                 .codec = ResyncCodec::ZstdFrame,
                                                                 .uncompressed_bytes = size,
                                                                 .save_sha256 = msg.save_sha256});
  (void)slot.conn.flush(now_ms);
  lobby_saves_.emplace(slot.conn_id, std::move(out));
}

void LockstepHost::handle_lobby_save_abort(PeerSlot& slot, const LobbySaveAbort& msg, TimeMs now_ms,
                                           bool& dropped) {
  if (slot.phase != PeerPhase::Lobby) {
    if (!lobby_started_) {
      drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected LobbySaveAbort",
                now_ms);
      dropped = true;
    }
    return;
  }
  if (!lobby_rate_ok(slot, now_ms, dropped)) {
    return;
  }
  const auto it = lobby_saves_.find(slot.conn_id);
  if (it == lobby_saves_.end() || it->second->transfer_id != msg.transfer_id) {
    return;  // stale: the transfer already ended or was replaced
  }
  fail_lobby_save(slot.conn_id, msg.error, true, now_ms);
}

void LockstepHost::fail_lobby_save(ConnectionId conn_id, LobbySaveError error, bool by_client,
                                   TimeMs now_ms) {
  const auto it = lobby_saves_.find(conn_id);
  if (it == lobby_saves_.end()) {
    return;
  }
  const std::uint64_t tid = it->second->transfer_id;
  lobby_saves_.erase(it);
  const auto peer = peers_.find(conn_id);
  if (peer == peers_.end()) {
    return;
  }
  if (!by_client) {
    (void)peer->second.conn.send_message(Priority::Control,
                                         LobbySaveAbort{.transfer_id = tid, .error = error});
    (void)peer->second.conn.flush(now_ms);
  }
  events_.emplace_back(HostLobbySaveFailed{.client_id = peer->second.client_id,
                                           .transfer_id = tid,
                                           .error = error,
                                           .by_client = by_client});
}

std::size_t LockstepHost::lobby_save_transfer_count() const noexcept { return lobby_saves_.size(); }

void LockstepHost::pump_lobby_saves(TimeMs now_ms) {
  std::vector<ConnectionId> ids;
  ids.reserve(lobby_saves_.size());
  for (const auto& entry : lobby_saves_) {
    ids.push_back(entry.first);
  }
  for (const ConnectionId conn_id : ids) {
    const auto peer = peers_.find(conn_id);
    const auto it = lobby_saves_.find(conn_id);
    if (it == lobby_saves_.end()) {
      continue;
    }
    if (peer == peers_.end() || peer->second.phase != PeerPhase::Lobby) {
      lobby_saves_.erase(it);
      continue;
    }
    PeerSlot& slot = peer->second;
    LobbySaveOut& out = *it->second;

    const std::size_t prev_queued = slot.conn.queued_bytes();
    (void)slot.conn.flush(now_ms);
    if (slot.conn.queued_bytes() < prev_queued) {
      out.last_progress_ms = now_ms;
    }

    std::optional<LobbySaveError> failure;
    bool finished = false;
    std::uint32_t chunks = 0;
    while (chunks < cfg_.resync_max_chunks_per_poll &&
           slot.conn.queued_bytes() < cfg_.resync_send_high_water_bytes) {
      const std::uint64_t offset = out.sender->compressed_sent();
      const auto step = out.sender->next(out.buf);
      if (step == detail::LobbySaveSender::Step::Failed) {
        failure = out.sender->error();
        break;
      }
      if (step == detail::LobbySaveSender::Step::End) {
        (void)slot.conn.send_message(Priority::Bulk,
                                     LobbySaveEnd{.transfer_id = out.transfer_id,
                                                  .compressed_bytes = out.sender->compressed_sent(),
                                                  .save_sha256 = cfg_.save_sha256});
        (void)slot.conn.flush(now_ms);
        finished = true;
        break;
      }
      LobbySaveChunk chunk;
      chunk.transfer_id = out.transfer_id;
      chunk.byte_offset = offset;
      chunk.data = out.buf;
      if (!slot.conn.send_message(Priority::Bulk, chunk)) {
        failure = LobbySaveError::Cancelled;
        break;
      }
      out.last_progress_ms = now_ms;
      ++chunks;
      (void)slot.conn.flush(now_ms);
    }

    if (finished) {
      events_.emplace_back(HostLobbySaveSent{.client_id = slot.client_id,
                                             .transfer_id = out.transfer_id,
                                             .uncompressed_bytes = out.sender->uncompressed_bytes(),
                                             .compressed_bytes = out.sender->compressed_sent()});
      lobby_saves_.erase(conn_id);
      continue;
    }
    if (!failure && cfg_.lobby_save_stall_timeout_ms != 0 && now_ms >= out.last_progress_ms &&
        now_ms - out.last_progress_ms >= cfg_.lobby_save_stall_timeout_ms) {
      failure = LobbySaveError::Timeout;
    }
    if (failure) {
      fail_lobby_save(conn_id, *failure, false, now_ms);
    }
  }
}

void LockstepHost::handle_cmd_submit(PeerSlot& slot, const CmdSubmit& msg) {
  const auto send_ack = [&](const CmdAck& ack) {
    (void)slot.conn.send_message(Priority::Lockstep, ack);
    (void)slot.conn.flush();
  };
  const auto reject_ack = [&](CmdRejectReason reason) {
    send_ack(CmdAck{
        .client_seq = msg.client_seq,
        .accepted = false,
        .reject_reason = reason,
        .scheduled_tick = 0,
    });
  };

  if (resync_in_progress() || is_resync_phase(slot.phase)) {
    reject_ack(CmdRejectReason::ResyncInProgress);
    return;
  }
  if (slot.phase != PeerPhase::Running) {
    reject_ack(CmdRejectReason::NotReady);
    return;
  }
  if (desync_detected_) {
    reject_ack(CmdRejectReason::DesyncHalted);
    return;
  }
  if (msg.world_session_nonce != sequencer_.nonce()) {
    reject_ack(CmdRejectReason::InvalidNonce);
    return;
  }
  if (msg.client_seq == 0 || msg.client_seq <= slot.last_client_seq) {
    reject_ack(CmdRejectReason::OutOfOrderSeq);
    return;
  }

  // TODO(B3 / Phase 4): verify msg.acting_company_id against slot.company_id
  // and reject with CmdRejectReason::OwnershipDenied when Separate Companies lands.
  const CmdAck ack = sequencer_.submit(slot.client_id, msg);
  if (ack.accepted) {
    // Advance last_client_seq strictly after all validations and queueing succeed.
    slot.last_client_seq = msg.client_seq;
  }
  send_ack(ack);
}

void LockstepHost::handle_sim_control_req(PeerSlot& slot, const SimControlReq& msg) {
  const auto send_ack = [&](const CmdAck& ack) {
    (void)slot.conn.send_message(Priority::Control, ack);
    (void)slot.conn.flush();
  };
  const auto reject_ack = [&](CmdRejectReason reason) {
    send_ack(CmdAck{
        .client_seq = msg.client_seq,
        .accepted = false,
        .reject_reason = reason,
        .scheduled_tick = 0,
    });
  };

  if (resync_in_progress() || is_resync_phase(slot.phase)) {
    reject_ack(CmdRejectReason::ResyncInProgress);
    return;
  }
  if (slot.phase != PeerPhase::Running) {
    reject_ack(CmdRejectReason::NotReady);
    return;
  }
  if (desync_detected_) {
    reject_ack(CmdRejectReason::DesyncHalted);
    return;
  }
  if (msg.world_session_nonce != sequencer_.nonce()) {
    reject_ack(CmdRejectReason::InvalidNonce);
    return;
  }
  if (msg.client_seq == 0 || msg.client_seq <= slot.last_client_seq) {
    reject_ack(CmdRejectReason::OutOfOrderSeq);
    return;
  }

  const bool allowed = (cfg_.sim_control_policy == SimControlPolicy::Anyone) ||
                       (cfg_.sim_control_policy == SimControlPolicy::AnyCanPause &&
                        msg.action == SimControlAction::SetPause);
  if (!allowed) {
    reject_ack(CmdRejectReason::PermissionDenied);
    return;
  }

  const Result<Tick> scheduled = msg.action == SimControlAction::SetPause
                                     ? sequencer_.schedule_pause(msg.value == 1)
                                     : sequencer_.schedule_speed(msg.value);
  if (!scheduled) {
    reject_ack(CmdRejectReason::ResyncInProgress);
    return;
  }

  // Advance last_client_seq only after policy and scheduler validation succeed.
  slot.last_client_seq = msg.client_seq;
  send_ack(CmdAck{
      .client_seq = msg.client_seq,
      .accepted = true,
      .reject_reason = CmdRejectReason::None,
      .scheduled_tick = *scheduled,
  });
}

void LockstepHost::handle_tick_done(PeerSlot& slot, const TickDone& msg, TimeMs now_ms,
                                    bool& dropped) {
  if (is_resync_phase(slot.phase)) {
    if (active_resync_ != nullptr && msg.world_session_nonce == active_resync_->old_nonce) {
      return;  // Ignore delayed in-flight TickDone from before resync started.
    }
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "wrong nonce in TickDone", now_ms);
    dropped = true;
    return;
  }
  if (slot.phase != PeerPhase::Running) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "TickDone before Running", now_ms);
    dropped = true;
    return;
  }
  if (msg.completed_tick >= sequencer_.next_tick()) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "TickDone ahead of host", now_ms);
    dropped = true;
    return;
  }
  if (!pacer_.on_tick_done(slot.client_id, msg)) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "invalid TickDone", now_ms);
    dropped = true;
  }
}

void LockstepHost::handle_state_sum(PeerSlot& slot, const StateSum& msg, TimeMs now_ms,
                                    bool& dropped) {
  if (is_resync_phase(slot.phase)) {
    if (active_resync_ != nullptr && msg.world_session_nonce == active_resync_->old_nonce) {
      return;  // Ignore delayed in-flight StateSum from before resync started.
    }
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "wrong nonce in StateSum", now_ms);
    dropped = true;
    return;
  }
  if (slot.phase != PeerPhase::Running) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "StateSum before Running", now_ms);
    dropped = true;
    return;
  }
  const auto findings = desync_.record_client(slot.client_id, msg);
  if (!findings) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "invalid StateSum", now_ms);
    dropped = true;
    return;
  }
  report_desync_findings(*findings);
}

void LockstepHost::handle_resync_ready(PeerSlot& slot, const ResyncReady& msg, TimeMs now_ms,
                                       bool& dropped) {
  if (active_resync_ == nullptr ||
      active_resync_->stage != ActiveResyncState::Stage::Transferring ||
      slot.phase != PeerPhase::ResyncAwaitingReady ||
      msg.transfer_id != active_resync_->transfer_id) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected ResyncReady", now_ms);
    dropped = true;
    return;
  }

  const bool hash_matches = (msg.loaded_save_sha256 == active_resync_->meta.save_sha256);
  if (!hash_matches && (msg.loaded_ok || msg.loaded_save_sha256 != Hash256{})) {
    fail_resync_peer(slot.conn_id, DisconnectReason::ResyncHashMismatch,
                     "resync save sha256 mismatch", now_ms);
    dropped = true;
    return;
  }
  if (!msg.loaded_ok || !hash_matches) {
    fail_resync_peer(slot.conn_id, DisconnectReason::ResyncFailed, "client save load failed",
                     now_ms);
    dropped = true;
    return;
  }

  slot.phase = PeerPhase::ResyncReady;
  slot.phase_entered_ms = now_ms;
  events_.emplace_back(HostResyncClientReady{
      .transfer_id = active_resync_->transfer_id,
      .client_id = slot.client_id,
  });
  // Completion (and a possible host abort that drops peers, including this one) runs from
  // pump_resync() at the end of poll(), never while this peer's frames are being processed.
}

void LockstepHost::handle_resync_abort(PeerSlot& slot, const ResyncAbort& msg, TimeMs now_ms,
                                       bool& dropped) {
  if (active_resync_ == nullptr || !is_resync_phase(slot.phase) ||
      msg.transfer_id != active_resync_->transfer_id) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected ResyncAbort", now_ms);
    dropped = true;
    return;
  }

  const mf3::core::ClientId cid = slot.client_id;
  active_resync_->streams.erase(slot.conn_id);
  if (cid != 0 && active_resync_->reported_failures.insert(cid).second) {
    events_.emplace_back(HostResyncClientFailed{
        .transfer_id = active_resync_->transfer_id,
        .client_id = cid,
        .reason = msg.reason,
    });
  }
  drop_peer(slot.conn_id, msg.reason, true, "client aborted resync", now_ms);
  dropped = true;
}

void LockstepHost::handle_heartbeat_ping(PeerSlot& slot, const HeartbeatPing& msg) {
  HeartbeatPong pong;
  pong.echo_timestamp_us = msg.timestamp_us;
  pong.completed_tick =
      sequencer_.next_tick() > cfg_.start_tick ? sequencer_.next_tick() - 1 : cfg_.start_tick;
  (void)slot.conn.send_message(Priority::Control, pong);
  (void)slot.conn.flush();
}

void LockstepHost::handle_heartbeat_pong(PeerSlot& slot, const HeartbeatPong& msg, TimeMs now_ms) {
  ++heartbeat_pongs_received_;
  const std::uint64_t now_us = now_ms * 1000ULL;
  if (now_us >= msg.echo_timestamp_us) {
    const std::uint64_t rtt_ms = (now_us - msg.echo_timestamp_us) / 1000ULL;
    slot.last_rtt_ms = static_cast<std::uint32_t>(std::min<std::uint64_t>(rtt_ms, 0xFFFFFFFFULL));
  }
}

void LockstepHost::handle_disconnect_msg(PeerSlot& slot, const Disconnect& msg, TimeMs now_ms,
                                         bool& dropped) {
  drop_peer(slot.conn_id, msg.reason, false, msg.message, now_ms);
  dropped = true;
}

Result<Tick> LockstepHost::submit_local_command(mf3::core::CompanyId acting_company_id,
                                                OpaqueCommand command) {
  if (desync_detected_ || resync_in_progress()) {
    return fail(Errc::OutOfOrder);
  }
  if (command.payload.size() > std::min(cfg_.max_cmd_data_bytes, mf3::core::kMaxCmdData)) {
    return fail(Errc::TooLarge);
  }

  CmdSubmit sub;
  sub.world_session_nonce = sequencer_.nonce();
  sub.client_seq = ++host_seq_;
  sub.acting_company_id = acting_company_id;
  sub.cmd_kind = command.cmd_kind;
  sub.bbox = command.bbox;
  sub.cmd_data = std::move(command.payload);

  const CmdAck ack = sequencer_.submit(kHostClientId, sub);
  if (!ack.accepted) {
    const bool size_or_queue = ack.reject_reason == CmdRejectReason::QueueFull ||
                               ack.reject_reason == CmdRejectReason::PayloadTooLarge;
    return fail(size_or_queue ? Errc::TooLarge : Errc::BadValue);
  }
  return ack.scheduled_tick;
}

Result<Tick> LockstepHost::set_pause(bool paused) {
  if (desync_detected_ || resync_in_progress()) {
    return fail(Errc::OutOfOrder);
  }
  return sequencer_.schedule_pause(paused);
}

Result<Tick> LockstepHost::set_speed(std::uint8_t speed) {
  if (desync_detected_ || resync_in_progress()) {
    return fail(Errc::OutOfOrder);
  }
  return sequencer_.schedule_speed(speed);
}

bool LockstepHost::can_advance_tick() const noexcept {
  return !desync_detected_ && !halted_ && !resync_in_progress() &&
         pacer_.can_emit(sequencer_.next_tick());
}

Result<TickBundle> LockstepHost::advance_tick() {
  if (!can_advance_tick()) {
    return fail(Errc::OutOfOrder);
  }
  session_started_ = true;
  const bool prev_paused = sequencer_.paused();
  const std::uint8_t prev_speed = sequencer_.sim_speed();

  TickBundle bundle = sequencer_.emit_next();
  if (bundle.paused != prev_paused || bundle.sim_speed != prev_speed) {
    events_.emplace_back(HostSimControlChanged{
        .effective_tick = bundle.target_tick,
        .paused = bundle.paused,
        .sim_speed = bundle.sim_speed,
    });
  }

  broadcast_running(Priority::Lockstep, bundle);
  return bundle;
}

Result<void> LockstepHost::record_local_state_sum(Tick tick,
                                                  std::vector<mf3::core::SumEntry> sums) {
  StateSum msg;
  msg.world_session_nonce = sequencer_.nonce();
  msg.tick = tick;
  msg.sums = std::move(sums);
  const auto findings = desync_.record_host(msg);
  if (!findings) {
    return fail(findings.error());
  }
  report_desync_findings(*findings);
  return {};
}

Result<std::uint64_t> LockstepHost::start_resync(TimeMs now_ms) {
  if (save_provider_ == nullptr || resync_in_progress()) {
    return fail(Errc::OutOfOrder);
  }

  const WorldNonce old_nonce = sequencer_.nonce();

  session_started_ = true;
  resync_pending_start_ = false;
  halted_ = false;
  sequencer_.set_resync_in_progress(true);

  auto state = std::make_unique<ActiveResyncState>();
  state->first_started_ms = now_ms;
  state->old_nonce = old_nonce;
  // The nonce is derived from the first transfer id of this resync; retries keep it.
  state->new_nonce = derive_resync_nonce(old_nonce, next_transfer_id_);
  active_resync_ = std::move(state);

  const auto begin_res = begin_resync_attempt(now_ms);
  // begin_resync_attempt already ran the common failure path (retry or halt). Only a final
  // failure (no resync left in progress) is reported to the caller as an error.
  if (!begin_res && !resync_in_progress()) {
    return fail(begin_res.error());
  }
  const std::uint64_t tid = active_resync_->transfer_id;
  pump_resync(now_ms);
  return tid;
}

Result<void> LockstepHost::begin_resync_attempt(TimeMs now_ms) {
  ActiveResyncState& st = *active_resync_;
  st.transfer_id = next_transfer_id_++;
  st.stage = ActiveResyncState::Stage::Capturing;
  st.started_ms = now_ms;
  st.transfer_started_ms = 0;
  st.meta = SaveMetadata{};
  st.last_compressed_bytes = 0;
  st.streams.clear();
  st.reported_failures.clear();
  st.clients_notified = false;
  st.sha_assigned = false;
  st.last_stream_end_ms = 0;
  st.read_time = std::chrono::nanoseconds{0};
  st.sha_time = std::chrono::nanoseconds{0};
  st.compress_time = std::chrono::nanoseconds{0};
  st.transfer_polls = 0;
  st.chunks_sent = 0;

  for (auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::Running) {
      entry.second.phase = PeerPhase::ResyncCapturing;
      entry.second.phase_entered_ms = now_ms;
    }
  }

  const auto cap_res =
      save_provider_->begin_capture(st.transfer_id, sequencer_.next_tick(), st.new_nonce);
  if (!cap_res) {
    const auto err = cap_res.error();
    abort_host_resync(DisconnectReason::ResyncFailed, "save capture could not start", now_ms);
    return fail(err);
  }
  return {};
}

Result<void> LockstepHost::kick(mf3::core::ClientId client_id, DisconnectReason reason,
                                std::string_view message, std::optional<TimeMs> now_ms) {
  const auto map_it = client_to_conn_.find(client_id);
  if (map_it == client_to_conn_.end()) {
    return fail(Errc::UnknownClient);
  }
  drop_peer(map_it->second, reason, true, message, now_ms);
  return {};
}

void LockstepHost::shutdown(std::string_view message, std::optional<TimeMs> now_ms) {
  if (active_resync_ != nullptr && save_provider_ != nullptr) {
    save_provider_->release_snapshot(active_resync_->transfer_id);
  }
  active_resync_.reset();
  resync_pending_start_ = false;
  sequencer_.set_resync_in_progress(false);

  std::vector<ConnectionId> ids;
  ids.reserve(peers_.size());
  for (const auto& entry : peers_) {
    ids.push_back(entry.first);
  }
  for (const ConnectionId conn_id : ids) {
    if (peers_.contains(conn_id)) {
      drop_peer(conn_id, DisconnectReason::HostShutdown, true, message, now_ms);
    }
  }
}

std::size_t LockstepHost::active_client_count() const noexcept {
  std::size_t count = 0;
  for (const auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::Running) {
      ++count;
    }
  }
  return count;
}

Result<void> LockstepHost::set_mod_manifest(const ModSyncManifest& manifest) {
  // encode_manifest() refuses a non-canonical or oversized manifest: the same checks every
  // receiver applies, so a manifest that is set here always decodes on the other side.
  const auto bytes = mf3::core::encode_manifest(manifest);
  if (!bytes) {
    return fail(bytes.error());
  }
  mod_manifest_ = ModManifestMsg{.manifest = manifest};
  return {};
}

Result<void> LockstepHost::set_lobby_save(const Hash256& save_sha256,
                                          const ModSyncManifest& manifest, TimeMs now_ms) {
  if (!mod_manifest_.has_value() || lobby_started_ || session_started_) {
    return fail(Errc::OutOfOrder);
  }
  // A client outside the lobby was told the old save in HELLO_ACCEPT and loads it now.
  if (std::ranges::any_of(peers_, [](const auto& entry) {
        return entry.second.phase != PeerPhase::AwaitingHello &&
               entry.second.phase != PeerPhase::Lobby;
      })) {
    return fail(Errc::OutOfOrder);
  }
  if (is_zero_hash(save_sha256)) {
    return fail(Errc::BadValue);
  }
  if (const auto bytes = mf3::core::encode_manifest(manifest); !bytes) {
    return fail(bytes.error());
  }
  std::vector<ConnectionId> transfers;
  transfers.reserve(lobby_saves_.size());
  for (const auto& entry : lobby_saves_) {
    transfers.push_back(entry.first);
  }
  for (const ConnectionId conn_id : transfers) {
    fail_lobby_save(conn_id, LobbySaveError::Cancelled, false, now_ms);
  }
  cfg_.save_sha256 = save_sha256;
  mod_manifest_ = ModManifestMsg{.manifest = manifest};
  for (auto& entry : peers_) {
    PeerSlot& slot = entry.second;
    if (slot.phase == PeerPhase::Lobby) {
      slot.lobby_ready_mark = false;
      slot.sync_status = ModSyncStatus{};
    }
  }
  // MOD_MANIFEST first: a client takes the LOBBY_STATE that follows as the state of the new save.
  const auto manifest_frame = mf3::core::encode_message(*mod_manifest_);
  const auto state_frame = mf3::core::encode_message(lobby_state_message());
  for (auto& entry : peers_) {
    PeerSlot& slot = entry.second;
    if (slot.phase != PeerPhase::Lobby) {
      continue;
    }
    if (manifest_frame) {
      (void)slot.conn.enqueue_frame(Priority::Control, *manifest_frame);
    }
    if (state_frame) {
      (void)slot.conn.enqueue_frame(Priority::Control, *state_frame);
    }
    (void)slot.conn.flush(now_ms);
  }
  lobby_state_dirty_ = false;
  last_lobby_state_ms_ = now_ms;
  return {};
}

std::size_t LockstepHost::lobby_client_count() const noexcept {
  std::size_t count = 0;
  for (const auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::Lobby) {
      ++count;
    }
  }
  return count;
}

std::optional<ModSyncStatus> LockstepHost::lobby_status(mf3::core::ClientId client_id) const {
  const auto conn = client_to_conn_.find(client_id);
  if (conn == client_to_conn_.end()) {
    return std::nullopt;
  }
  const auto peer = peers_.find(conn->second);
  if (peer == peers_.end() || peer->second.phase != PeerPhase::Lobby) {
    return std::nullopt;
  }
  return peer->second.sync_status;
}

bool LockstepHost::lobby_ready() const noexcept {
  return std::ranges::all_of(peers_, [](const auto& entry) {
    return entry.second.phase != PeerPhase::Lobby ||
           entry.second.sync_status.state == mf3::core::SyncState::Ready;
  });
}

void LockstepHost::set_lobby_details(LobbyDetails details) {
  if (details.save_name.size() > mf3::core::kMaxLobbySaveName) {
    details.save_name.resize(mf3::core::kMaxLobbySaveName);
  }
  if (details.host_name.size() > mf3::core::kMaxPlayerName) {
    details.host_name.resize(mf3::core::kMaxPlayerName);
  }
  if (details != lobby_details_) {
    lobby_details_ = std::move(details);
    lobby_state_dirty_ = true;
  }
}

std::vector<LobbyPlayer> LockstepHost::lobby_players() const {
  std::vector<LobbyPlayer> out;
  LobbyPlayer host;
  host.client_id = kHostClientId;
  host.player_name = lobby_details_.host_name;
  host.ready = lobby_details_.host_ready;
  host.status.state = mf3::core::SyncState::Ready;  // the manifest is the host's own mod set
  out.push_back(std::move(host));
  std::vector<const PeerSlot*> lobby;
  for (const auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::Lobby) {
      lobby.push_back(&entry.second);
    }
  }
  std::ranges::sort(lobby, {}, [](const PeerSlot* slot) { return slot->client_id; });
  for (const PeerSlot* slot : lobby) {
    LobbyPlayer p;
    p.client_id = slot->client_id;
    p.player_name = slot->player_name;
    p.ready = slot->lobby_ready_mark;
    p.status = slot->sync_status;
    p.issue_count = static_cast<std::uint32_t>(slot->sync_status.issues.size());
    out.push_back(std::move(p));
  }
  return out;
}

LobbyStateMsg LockstepHost::lobby_state_message() const {
  LobbyStateMsg msg;
  msg.save_name = lobby_details_.save_name;
  msg.save_sha256 = cfg_.save_sha256;
  msg.players = lobby_players();
  if (msg.players.size() > mf3::core::kMaxLobbyPlayers) {
    msg.players.resize(mf3::core::kMaxLobbyPlayers);
  }
  for (LobbyPlayer& p : msg.players) {
    if (p.status.issues.size() > mf3::core::kMaxLobbyIssuesPerPlayer) {
      p.status.issues.resize(mf3::core::kMaxLobbyIssuesPerPlayer);
    }
  }
  return msg;
}

void LockstepHost::pump_lobby_state(TimeMs now_ms) {
  if (!lobby_state_dirty_ || lobby_started_) {
    return;
  }
  if (last_lobby_state_ms_ && now_ms >= *last_lobby_state_ms_ &&
      now_ms - *last_lobby_state_ms_ < kLobbyStateIntervalMs) {
    return;
  }
  lobby_state_dirty_ = false;
  last_lobby_state_ms_ = now_ms;
  const auto encoded = mf3::core::encode_message(lobby_state_message());
  if (!encoded) {
    return;
  }
  for (auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::Lobby) {
      (void)entry.second.conn.enqueue_frame(Priority::Control, *encoded);
      (void)entry.second.conn.flush(now_ms);
    }
  }
}

std::optional<bool> LockstepHost::lobby_ready_mark(mf3::core::ClientId client_id) const {
  const auto conn = client_to_conn_.find(client_id);
  if (conn == client_to_conn_.end()) {
    return std::nullopt;
  }
  const auto peer = peers_.find(conn->second);
  if (peer == peers_.end() || peer->second.phase != PeerPhase::Lobby) {
    return std::nullopt;
  }
  return peer->second.lobby_ready_mark;
}

std::optional<std::uint32_t> LockstepHost::client_rtt_ms(mf3::core::ClientId client_id) const {
  const auto conn = client_to_conn_.find(client_id);
  if (conn == client_to_conn_.end()) {
    return std::nullopt;
  }
  const auto peer = peers_.find(conn->second);
  if (peer == peers_.end()) {
    return std::nullopt;
  }
  return peer->second.last_rtt_ms;
}

Result<void> LockstepHost::lobby_start(TimeMs now_ms) {
  if (!lobby_ready()) {
    return fail(Errc::OutOfOrder);
  }
  std::vector<ConnectionId> transfers;
  transfers.reserve(lobby_saves_.size());
  for (const auto& entry : lobby_saves_) {
    transfers.push_back(entry.first);
  }
  for (const ConnectionId conn_id : transfers) {
    fail_lobby_save(conn_id, LobbySaveError::Cancelled, false, now_ms);
  }
  lobby_started_ = true;
  for (auto& entry : peers_) {
    PeerSlot& slot = entry.second;
    if (slot.phase != PeerPhase::Lobby) {
      continue;
    }
    slot.phase = PeerPhase::AwaitingReady;
    slot.phase_entered_ms = now_ms;
    (void)slot.conn.send_message(Priority::Control, LobbyStart{});
    (void)slot.conn.flush(now_ms);
  }
  return {};
}

std::size_t LockstepHost::pending_handshake_count() const noexcept {
  std::size_t count = 0;
  for (const auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::AwaitingHello) {
      ++count;
    }
  }
  return count;
}

std::vector<PeerInfo> LockstepHost::active_peers() const {
  std::vector<PeerInfo> out;
  for (const auto& entry : peers_) {
    const PeerSlot& slot = entry.second;
    if (is_active_session_phase(slot.phase)) {
      out.push_back(PeerInfo{
          .client_id = slot.client_id,
          .company_id = slot.company_id,
          .player_name = slot.player_name,
      });
    }
  }
  return out;
}

std::vector<HostEvent> LockstepHost::take_events() {
  std::vector<HostEvent> out;
  out.swap(events_);
  return out;
}

void LockstepHost::report_desync_findings(const std::vector<DesyncFinding>& findings) {
  if (findings.empty()) {
    return;
  }
  desync_detected_ = true;
  for (const DesyncFinding& f : findings) {
    DesyncNotice notice;
    notice.world_session_nonce = sequencer_.nonce();
    notice.tick = f.tick;
    notice.sum_id = f.sum_id;
    broadcast_running(Priority::Control, notice);

    events_.emplace_back(HostDesyncDetected{
        .tick = f.tick,
        .client_id = f.client,
        .sum_id = f.sum_id,
    });
  }
  if (save_provider_ != nullptr && cfg_.auto_resync_on_desync && !resync_in_progress() &&
      !halted_) {
    resync_pending_start_ = true;
  }
}

void LockstepHost::pump_resync(TimeMs now_ms) {
  if (active_resync_ == nullptr || save_provider_ == nullptr) {
    return;
  }

  if (active_resync_->stage == ActiveResyncState::Stage::RetryWait) {
    if (now_ms >= active_resync_->retry_at_ms) {
      (void)begin_resync_attempt(now_ms);  // failure goes through abort_host_resync
    }
    return;
  }
  if (active_resync_->stage == ActiveResyncState::Stage::HostLoading) {
    pump_host_load(now_ms);
    return;
  }

  const std::uint64_t tid = active_resync_->transfer_id;

  if (active_resync_->stage == ActiveResyncState::Stage::Capturing) {
    if (cfg_.resync_capture_timeout_ms != 0 && now_ms >= active_resync_->started_ms &&
        now_ms - active_resync_->started_ms >= cfg_.resync_capture_timeout_ms) {
      abort_host_resync(DisconnectReason::ResyncTimeout, "save capture timed out", now_ms);
      return;
    }

    const auto cap_res = save_provider_->poll_capture(tid);
    if (!cap_res) {
      abort_host_resync(DisconnectReason::ResyncFailed, "save capture failed", now_ms);
      return;
    }
    if (!cap_res->has_value()) {
      return;
    }

    const SaveMetadata meta = **cap_res;
    if (meta.uncompressed_bytes > cfg_.max_resync_save_bytes) {
      abort_host_resync(DisconnectReason::ResyncTooLarge, "captured save exceeds limit", now_ms);
      return;
    }

    active_resync_->meta = meta;
    active_resync_->stage = ActiveResyncState::Stage::Transferring;
    active_resync_->transfer_started_ms = now_ms;

    std::vector<ConnectionId> targets;
    for (const auto& entry : peers_) {
      if (entry.second.phase == PeerPhase::ResyncCapturing) {
        targets.push_back(entry.first);
      }
    }

    std::size_t started_peers = 0;
    for (const ConnectionId conn_id : targets) {
      const auto it = peers_.find(conn_id);
      if (it == peers_.end()) {
        continue;
      }

      auto reader = save_provider_->open_reader(tid);
      auto compressor =
          ZstdStreamCompressor::create(cfg_.resync_compression_level, meta.uncompressed_bytes);
      if (!reader || !compressor) {
        fail_resync_peer(conn_id, DisconnectReason::ResyncFailed,
                         "failed to open save resync stream", now_ms);
        continue;
      }

      ActiveResyncState::PeerStream ps;
      ps.reader = std::move(*reader);
      ps.compressor = std::move(*compressor);
      ps.read_buf.resize(kResyncReadChunkSize);
      ps.chunk_buf.resize(cfg_.resync_chunk_bytes);
      ps.last_progress_ms = now_ms;
      if (sha256_ != nullptr && !active_resync_->sha_assigned) {
        ps.sha = sha256_->create_stream();
        active_resync_->sha_assigned = ps.sha != nullptr;
      }
      active_resync_->streams.emplace(conn_id, std::move(ps));
      active_resync_->clients_notified = true;

      ResyncStart start_msg;
      start_msg.transfer_id = tid;
      start_msg.codec = ResyncCodec::ZstdFrame;
      start_msg.compressed_bytes = 0;  // streamed on the fly
      start_msg.uncompressed_bytes = meta.uncompressed_bytes;
      start_msg.new_world_session_nonce = active_resync_->new_nonce;
      start_msg.new_start_tick = meta.start_tick;
      start_msg.save_sha256 = meta.save_sha256;
      (void)it->second.conn.send_message(Priority::Control, start_msg);
      (void)it->second.conn.flush(now_ms);
      it->second.phase = PeerPhase::ResyncStreaming;
      it->second.phase_entered_ms = now_ms;
      ++started_peers;
    }

    events_.emplace_back(HostResyncStarted{
        .transfer_id = tid,
        .new_world_session_nonce = active_resync_->new_nonce,
        .new_start_tick = meta.start_tick,
        .uncompressed_bytes = meta.uncompressed_bytes,
        .save_sha256 = meta.save_sha256,
        .peer_count = started_peers,
    });

    if (started_peers == 0) {
      maybe_complete_resync(now_ms);
      return;
    }
  }

  if (active_resync_ == nullptr ||
      active_resync_->stage != ActiveResyncState::Stage::Transferring) {
    return;
  }

  ++active_resync_->transfer_polls;
  std::vector<ConnectionId> streaming_ids;
  for (const auto& entry : active_resync_->streams) {
    streaming_ids.push_back(entry.first);
  }

  for (const ConnectionId conn_id : streaming_ids) {
    const auto slot_it = peers_.find(conn_id);
    const auto stream_it = active_resync_->streams.find(conn_id);
    if (slot_it == peers_.end() || stream_it == active_resync_->streams.end()) {
      continue;
    }
    PeerSlot& slot = slot_it->second;
    ActiveResyncState::PeerStream& ps = stream_it->second;

    const std::size_t prev_queued = slot.conn.queued_bytes();
    (void)slot.conn.flush(now_ms);
    if (slot.conn.queued_bytes() < prev_queued) {
      ps.last_progress_ms = now_ms;
    }

    bool peer_failed = false;
    bool host_wide_failure = false;
    DisconnectReason fail_reason = DisconnectReason::ResyncFailed;
    std::string fail_text;

    std::uint32_t chunks_emitted = 0;
    while (chunks_emitted < cfg_.resync_max_chunks_per_poll &&
           slot.conn.queued_bytes() < cfg_.resync_send_high_water_bytes) {
      std::size_t chunk_filled = 0;
      bool stream_finished = false;

      while (chunk_filled < cfg_.resync_chunk_bytes) {
        if (ps.read_pos >= ps.read_len && !ps.reader_eof) {
          const auto read_res = [&] {
            const ScopedAccumulate timer(active_resync_->read_time);
            return ps.reader->read(ps.read_buf);
          }();
          if (!read_res) {
            // A snapshot that cannot be read to the end is the host's fault, not the client's.
            peer_failed = true;
            host_wide_failure = true;
            fail_reason = DisconnectReason::ResyncFailed;
            fail_text = "save reader failed";
            break;
          }
          if (*read_res == 0) {
            ps.reader_eof = true;
            if (ps.uncompressed_read != active_resync_->meta.uncompressed_bytes) {
              peer_failed = true;
              host_wide_failure = true;
              fail_reason = DisconnectReason::ResyncFailed;
              fail_text = "save reader ended before declared size";
              break;
            }
            const ScopedAccumulate sha_timer(active_resync_->sha_time);
            if (ps.sha != nullptr && ps.sha->finalize() != active_resync_->meta.save_sha256) {
              // The snapshot itself is bad: every client would receive the same bytes.
              // Checked before the compressor is flushed, so no RESYNC_END is sent.
              peer_failed = true;
              host_wide_failure = true;
              fail_reason = DisconnectReason::ResyncHashMismatch;
              fail_text = "captured save sha256 mismatch";
              break;
            }
          } else {
            if (ps.sha != nullptr) {
              const ScopedAccumulate sha_timer(active_resync_->sha_time);
              ps.sha->update(std::span<const std::uint8_t>(ps.read_buf).first(*read_res));
            }
            ps.read_pos = 0;
            ps.read_len = *read_res;
            ps.uncompressed_read += *read_res;
            if (ps.uncompressed_read > active_resync_->meta.uncompressed_bytes) {
              peer_failed = true;
              host_wide_failure = true;
              fail_reason = DisconnectReason::ResyncTooLarge;
              fail_text = "save reader exceeded declared size";
              break;
            }
          }
        }

        const std::span<const std::uint8_t> in_span =
            ps.reader_eof ? std::span<const std::uint8_t>{}
                          : std::span<const std::uint8_t>(ps.read_buf)
                                .subspan(ps.read_pos, ps.read_len - ps.read_pos);
        const auto out_span = std::span<std::uint8_t>(ps.chunk_buf).subspan(chunk_filled);
        std::size_t consumed = 0;
        const auto step = [&] {
          const ScopedAccumulate timer(active_resync_->compress_time);
          return ps.compressor->compress(in_span, consumed, out_span, ps.reader_eof);
        }();
        if (!step) {
          peer_failed = true;
          fail_reason = DisconnectReason::ResyncFailed;
          fail_text = "zstd compression failed";
          break;
        }
        ps.read_pos += consumed;
        chunk_filled += step->bytes_written;
        if (step->finished) {
          stream_finished = true;
          break;
        }
        if (consumed == 0 && step->bytes_written == 0 && !ps.reader_eof) {
          break;
        }
      }

      if (peer_failed) {
        break;
      }

      if (chunk_filled > 0) {
        if (ps.compressed_sent > cfg_.max_resync_compressed_bytes ||
            chunk_filled > cfg_.max_resync_compressed_bytes - ps.compressed_sent) {
          peer_failed = true;
          fail_reason = DisconnectReason::ResyncTooLarge;
          fail_text = "compressed save exceeds limit";
          break;
        }
        ResyncChunk chunk_msg;
        chunk_msg.transfer_id = tid;
        chunk_msg.byte_offset = ps.compressed_sent;
        chunk_msg.data.assign(ps.chunk_buf.begin(),
                              ps.chunk_buf.begin() + static_cast<std::ptrdiff_t>(chunk_filled));
        if (!slot.conn.send_message(Priority::Bulk, chunk_msg)) {
          peer_failed = true;
          fail_reason = DisconnectReason::ResyncFailed;
          fail_text = "failed to enqueue ResyncChunk";
          break;
        }
        ps.compressed_sent += chunk_filled;
        ps.last_progress_ms = now_ms;
        ++chunks_emitted;
        ++active_resync_->chunks_sent;
        // Drain the socket so the byte budget (high-water) is re-evaluated against what the
        // peer actually accepted: a fast reader gets up to resync_max_chunks_per_poll chunks.
        (void)slot.conn.flush(now_ms);
      }

      if (stream_finished) {
        active_resync_->last_compressed_bytes = ps.compressed_sent;
        ResyncEnd end_msg;
        end_msg.transfer_id = tid;
        end_msg.compressed_bytes = ps.compressed_sent;
        end_msg.save_sha256 = active_resync_->meta.save_sha256;
        (void)slot.conn.send_message(Priority::Bulk, end_msg);
        (void)slot.conn.flush(now_ms);
        slot.phase = PeerPhase::ResyncAwaitingReady;
        slot.phase_entered_ms = now_ms;
        active_resync_->last_stream_end_ms = now_ms;
        active_resync_->streams.erase(conn_id);
        break;
      }
    }

    if (peer_failed) {
      if (host_wide_failure) {
        abort_host_resync(fail_reason, fail_text, now_ms);
        return;
      }
      fail_resync_peer(conn_id, fail_reason, fail_text, now_ms);
      continue;
    }

    (void)slot.conn.flush(now_ms);
  }

  std::vector<ConnectionId> timed_out;
  for (const auto& entry : peers_) {
    const PeerSlot& slot = entry.second;
    if (slot.phase == PeerPhase::ResyncStreaming) {
      const auto stream_it = active_resync_->streams.find(entry.first);
      const TimeMs last_prog = stream_it != active_resync_->streams.end()
                                   ? stream_it->second.last_progress_ms
                                   : slot.phase_entered_ms;
      const bool stalled = cfg_.resync_stall_timeout_ms != 0 && now_ms >= last_prog &&
                           now_ms - last_prog >= cfg_.resync_stall_timeout_ms;
      const bool total_expired =
          cfg_.resync_total_timeout_ms != 0 && now_ms >= active_resync_->transfer_started_ms &&
          now_ms - active_resync_->transfer_started_ms >= cfg_.resync_total_timeout_ms;
      if (stalled || total_expired) {
        timed_out.push_back(entry.first);
      }
    } else if (slot.phase == PeerPhase::ResyncAwaitingReady) {
      const bool load_expired = cfg_.resync_load_timeout_ms != 0 &&
                                now_ms >= slot.phase_entered_ms &&
                                now_ms - slot.phase_entered_ms >= cfg_.resync_load_timeout_ms;
      const bool total_expired =
          cfg_.resync_total_timeout_ms != 0 && now_ms >= active_resync_->transfer_started_ms &&
          now_ms - active_resync_->transfer_started_ms >= cfg_.resync_total_timeout_ms;
      if (load_expired || total_expired) {
        timed_out.push_back(entry.first);
      }
    }
  }

  for (const ConnectionId conn_id : timed_out) {
    fail_resync_peer(conn_id, DisconnectReason::ResyncTimeout, "resync timed out", now_ms);
  }

  maybe_complete_resync(now_ms);
}

void LockstepHost::abort_host_resync(DisconnectReason reason, std::string_view text,
                                     TimeMs now_ms) {
  if (active_resync_ == nullptr) {
    return;
  }
  ActiveResyncState& st = *active_resync_;
  const std::uint64_t tid = st.transfer_id;
  const std::uint32_t attempt = st.attempt;

  // Always release: a failed begin_capture may have allocated partial state.
  if (save_provider_ != nullptr) {
    save_provider_->release_snapshot(tid);
  }

  // Retry is transparent only while no client was told about this attempt (clients treat
  // RESYNC_ABORT as final).
  if (!st.clients_notified && attempt < cfg_.resync_max_attempts) {
    events_.emplace_back(HostResyncAborted{
        .transfer_id = tid, .reason = reason, .attempt = attempt, .will_retry = true});
    st.streams.clear();
    st.reported_failures.clear();
    st.attempt = attempt + 1;
    st.stage = ActiveResyncState::Stage::RetryWait;
    st.retry_at_ms = now_ms + cfg_.resync_retry_delay_ms;
    return;
  }

  // Final: every client that took part gets DISCONNECT(ResyncFailed) (the host is at fault,
  // not the client), and the host halts.
  std::vector<ConnectionId> affected;
  for (const auto& entry : peers_) {
    if (is_resync_phase(entry.second.phase)) {
      affected.push_back(entry.first);
    }
  }
  for (const ConnectionId conn_id : affected) {
    fail_resync_peer(conn_id, DisconnectReason::ResyncFailed, text, now_ms);
  }

  active_resync_.reset();
  resync_pending_start_ = false;
  halted_ = true;
  sequencer_.set_resync_in_progress(false);
  events_.emplace_back(HostResyncAborted{
      .transfer_id = tid, .reason = reason, .attempt = attempt, .will_retry = false});
}

void LockstepHost::fail_resync_peer(ConnectionId conn_id, DisconnectReason reason,
                                    std::string_view text, TimeMs now_ms) {
  const auto it = peers_.find(conn_id);
  if (it == peers_.end()) {
    return;
  }
  if (active_resync_ != nullptr) {
    ResyncAbort abort_msg;
    abort_msg.transfer_id = active_resync_->transfer_id;
    abort_msg.reason = reason;
    (void)it->second.conn.send_message(Priority::Control, abort_msg);

    const mf3::core::ClientId cid = it->second.client_id;
    if (cid != 0 && active_resync_->reported_failures.insert(cid).second) {
      events_.emplace_back(HostResyncClientFailed{
          .transfer_id = active_resync_->transfer_id,
          .client_id = cid,
          .reason = reason,
      });
    }
    active_resync_->streams.erase(conn_id);
  }
  drop_peer(conn_id, reason, true, text, now_ms);
}

void LockstepHost::maybe_complete_resync(TimeMs now_ms) {
  if (active_resync_ == nullptr ||
      active_resync_->stage != ActiveResyncState::Stage::Transferring) {
    return;
  }

  for (const auto& entry : peers_) {
    const PeerPhase p = entry.second.phase;
    if (p == PeerPhase::ResyncCapturing || p == PeerPhase::ResyncStreaming ||
        p == PeerPhase::ResyncAwaitingReady) {
      return;
    }
  }

  // All remaining clients loaded the save: now load it into the host's own game.
  const auto load_res =
      save_provider_ != nullptr
          ? save_provider_->begin_host_load(active_resync_->transfer_id, active_resync_->meta,
                                            active_resync_->new_nonce)
          : Result<void>{};
  if (!load_res) {
    abort_host_resync(DisconnectReason::ResyncFailed, "host save load could not start", now_ms);
    return;
  }
  active_resync_->stage = ActiveResyncState::Stage::HostLoading;
  active_resync_->host_load_started_ms = now_ms;
  pump_host_load(now_ms);
}

void LockstepHost::pump_host_load(TimeMs now_ms) {
  if (active_resync_ == nullptr || active_resync_->stage != ActiveResyncState::Stage::HostLoading) {
    return;
  }
  if (save_provider_ != nullptr) {
    const auto poll_res =
        save_provider_->poll_host_load(active_resync_->transfer_id, active_resync_->meta);
    if (!poll_res) {
      abort_host_resync(DisconnectReason::ResyncFailed, "host save load failed", now_ms);
      return;
    }
    const std::optional<Hash256>& loaded = *poll_res;
    if (!loaded.has_value()) {
      const TimeMs started = active_resync_->host_load_started_ms;
      if (cfg_.resync_load_timeout_ms != 0 && now_ms >= started &&
          now_ms - started >= cfg_.resync_load_timeout_ms) {
        abort_host_resync(DisconnectReason::ResyncTimeout, "host save load timed out", now_ms);
      }
      return;
    }
    if (*loaded != active_resync_->meta.save_sha256) {
      abort_host_resync(DisconnectReason::ResyncHashMismatch, "host loaded save sha256 mismatch",
                        now_ms);
      return;
    }
  }
  finish_resync(now_ms);
}

void LockstepHost::finish_resync(TimeMs now_ms) {
  const std::uint64_t tid = active_resync_->transfer_id;
  const WorldNonce new_nonce = active_resync_->new_nonce;
  const SaveMetadata meta = active_resync_->meta;
  const std::uint64_t compressed_bytes = active_resync_->last_compressed_bytes;

  HostResyncTimings timings;
  {
    const ActiveResyncState& st = *active_resync_;
    timings.capture_ms = elapsed_ms(st.started_ms, st.transfer_started_ms);
    timings.transfer_ms =
        st.last_stream_end_ms != 0 ? elapsed_ms(st.transfer_started_ms, st.last_stream_end_ms) : 0;
    timings.await_ready_ms =
        st.last_stream_end_ms != 0 ? elapsed_ms(st.last_stream_end_ms, st.host_load_started_ms) : 0;
    timings.host_load_ms = elapsed_ms(st.host_load_started_ms, now_ms);
    timings.total_ms = elapsed_ms(st.first_started_ms, now_ms);
    timings.read_ms = to_ms(st.read_time);
    timings.sha_ms = to_ms(st.sha_time);
    timings.compress_ms = to_ms(st.compress_time);
    timings.transfer_polls = st.transfer_polls;
    timings.chunks_sent = st.chunks_sent;
  }

  // Accepted but not yet emitted commands vanish with the reset.
  const std::size_t dropped_commands = sequencer_.pending_command_count();

  cfg_.world_session_nonce = new_nonce;
  cfg_.start_tick = meta.start_tick;
  cfg_.save_sha256 = meta.save_sha256;
  sequencer_.reset(new_nonce, meta.start_tick);
  desync_.reset(new_nonce);
  pacer_.reset(new_nonce);
  desync_detected_ = false;
  halted_ = false;
  resync_pending_start_ = false;

  std::size_t ready_clients = 0;
  for (auto& entry : peers_) {
    PeerSlot& slot = entry.second;
    if (slot.phase != PeerPhase::ResyncReady) {
      continue;
    }
    slot.phase = PeerPhase::Running;
    slot.phase_entered_ms = now_ms;
    slot.last_activity_ms = now_ms;
    slot.last_ping_sent_ms = now_ms;
    pacer_.add_client(slot.client_id, meta.start_tick);

    SessionStart start;
    start.world_session_nonce = new_nonce;
    start.start_tick = meta.start_tick;
    start.paused = sequencer_.paused();
    start.sim_speed = sequencer_.sim_speed();
    (void)slot.conn.send_message(Priority::Control, start);
    (void)slot.conn.flush(now_ms);
    ++ready_clients;
  }

  if (save_provider_ != nullptr) {
    save_provider_->release_snapshot(tid);
  }
  active_resync_.reset();

  // Emitted in the same poll() that re-enables can_advance_tick(): the caller drains events
  // (and applies new_world_session_nonce to the host's reseed) before the first advance_tick().
  events_.emplace_back(HostResyncCompleted{
      .transfer_id = tid,
      .new_world_session_nonce = new_nonce,
      .new_start_tick = meta.start_tick,
      .save_sha256 = meta.save_sha256,
      .compressed_bytes = compressed_bytes,
      .ready_clients = ready_clients,
      .dropped_commands = dropped_commands,
      .timings = timings,
  });
}

void LockstepHost::reject_peer(ConnectionId conn_id, RejectReason reason, std::string_view text,
                               TimeMs now_ms) {
  const auto it = peers_.find(conn_id);
  if (it == peers_.end()) {
    return;
  }
  HelloReject rej;
  rej.reason = reason;
  rej.message = std::string(text);
  (void)it->second.conn.send_message(Priority::Control, rej,
                                     FrameLimits{}.pre_handshake_max_payload);
  it->second.conn.close_gracefully(now_ms, cfg_.eof_drain_timeout_ms);

  FramedConnection conn = std::move(it->second.conn);
  peers_.erase(it);
  events_.emplace_back(HostClientRejected{.connection = conn_id, .reason = reason});
  move_to_draining(std::move(conn), now_ms);
}

void LockstepHost::drop_peer(ConnectionId conn_id, DisconnectReason reason, bool send_disconnect,
                             std::string_view text, std::optional<TimeMs> now_ms) {
  const auto it = peers_.find(conn_id);
  if (it == peers_.end()) {
    return;
  }

  const mf3::core::ClientId cid = it->second.client_id;
  const PeerPhase old_phase = it->second.phase;
  const bool was_active = is_active_session_phase(old_phase);
  if (old_phase == PeerPhase::Lobby) {
    lobby_state_dirty_ = true;
  }
  lobby_saves_.erase(conn_id);

  if (active_resync_ != nullptr && is_resync_phase(old_phase)) {
    active_resync_->streams.erase(conn_id);
    if (cid != 0 && active_resync_->reported_failures.insert(cid).second) {
      events_.emplace_back(HostResyncClientFailed{
          .transfer_id = active_resync_->transfer_id,
          .client_id = cid,
          .reason = reason,
      });
    }
  }

  if (send_disconnect) {
    Disconnect disc;
    disc.reason = reason;
    disc.message = std::string(text);
    (void)it->second.conn.send_message(Priority::Control, disc);
    it->second.conn.close_gracefully(now_ms, cfg_.eof_drain_timeout_ms);
  } else {
    it->second.conn.close_immediately();
  }

  FramedConnection conn = std::move(it->second.conn);
  peers_.erase(it);
  if (cid != 0) {
    client_to_conn_.erase(cid);
    pacer_.remove_client(cid);
    events_.emplace_back(HostClientDisconnected{.client_id = cid, .reason = reason});
  }
  if (was_active) {
    PeerLeft left;
    left.client_id = cid;
    left.reason = reason;
    left.leave_tick = sequencer_.next_tick();
    broadcast_session(Priority::Control, left);
    if (old_phase == PeerPhase::Running && cfg_.pause_on_client_disconnect &&
        !sequencer_.paused()) {
      (void)sequencer_.schedule_pause(true);
    }
  }

  move_to_draining(std::move(conn), now_ms);
}

void LockstepHost::move_to_draining(FramedConnection conn, std::optional<TimeMs> now_ms) {
  if (conn.is_open()) {
    draining_.push_back(DrainingSlot{.conn = std::move(conn), .started_ms = now_ms});
  }
}

void LockstepHost::pump_draining(TimeMs now_ms) {
  for (auto& slot : draining_) {
    if (!slot.started_ms.has_value()) {
      slot.started_ms = now_ms;
    }
    (void)slot.conn.flush(now_ms);
    const TimeMs started = *slot.started_ms;
    if (slot.conn.is_open() && now_ms >= started && now_ms - started >= cfg_.drain_timeout_ms) {
      slot.conn.close_immediately();
    }
  }
  std::erase_if(draining_, [](const DrainingSlot& s) { return !s.conn.is_open(); });
}

void LockstepHost::check_timeouts_and_heartbeats(TimeMs now_ms) {
  struct TimedOut {
    ConnectionId id = kInvalidConnection;
    bool send_disconnect = false;
  };
  std::vector<TimedOut> expired;

  for (auto& entry : peers_) {
    PeerSlot& slot = entry.second;
    if (slot.phase == PeerPhase::AwaitingHello) {
      if (now_ms >= slot.phase_entered_ms &&
          now_ms - slot.phase_entered_ms >= cfg_.handshake_timeout_ms) {
        expired.push_back(TimedOut{.id = entry.first, .send_disconnect = false});
      }
      continue;
    }

    if (slot.phase == PeerPhase::AwaitingReady) {
      // Loading a shared save from disk can take much longer than running idle timeout.
      if (now_ms >= slot.phase_entered_ms &&
          now_ms - slot.phase_entered_ms >= cfg_.loading_timeout_ms) {
        expired.push_back(TimedOut{.id = entry.first, .send_disconnect = true});
      }
      continue;
    }

    // Idle limit applies in every resync phase except ResyncAwaitingReady, where the client may
    // block its thread loading the save (it resumes pinging once it sends RESYNC_READY).
    if (slot.phase != PeerPhase::ResyncAwaitingReady) {
      const TimeMs idle_limit =
          slot.phase == PeerPhase::Lobby ? cfg_.lobby_idle_timeout_ms : cfg_.idle_timeout_ms;
      if (now_ms >= slot.last_activity_ms && now_ms - slot.last_activity_ms >= idle_limit) {
        expired.push_back(TimedOut{.id = entry.first, .send_disconnect = true});
        continue;
      }
    }

    if (cfg_.heartbeat_interval_ms != 0 && now_ms >= slot.last_ping_sent_ms &&
        now_ms - slot.last_ping_sent_ms >= cfg_.heartbeat_interval_ms) {
      slot.last_ping_sent_ms = now_ms;
      HeartbeatPing ping;
      ping.timestamp_us = now_ms * 1000ULL;
      (void)slot.conn.send_message(Priority::Control, ping);
      (void)slot.conn.flush(now_ms);
    }
  }

  for (const TimedOut& item : expired) {
    drop_peer(item.id, DisconnectReason::Timeout, item.send_disconnect, "connection timed out",
              now_ms);
  }
}

// ---- LockstepClient --------------------------------------------------------

LockstepClient::LockstepClient(std::unique_ptr<mf3::core::ITransport> transport,
                               ClientConfig config)
    : LockstepClient(std::move(transport), std::move(config), nullptr, nullptr) {}

LockstepClient::LockstepClient(std::unique_ptr<mf3::core::ITransport> transport,
                               ClientConfig config, mf3::core::ISaveProvider* save_provider,
                               const mf3::core::ISha256* sha256)
    : conn_(std::move(transport)),
      cfg_(std::move(config)),
      barrier_(0, 0, cfg_.max_buffered_ticks),
      save_provider_(save_provider),
      sha256_(sha256) {}

LockstepClient::~LockstepClient() {
  if (resync_ != nullptr && resync_->writer != nullptr) {
    resync_->writer->abort();
  }
}

Result<void> LockstepClient::start(TimeMs now_ms) {
  if (state_ != ClientState::Idle) {
    return fail(Errc::OutOfOrder);
  }
  if (!conn_.is_open()) {
    return fail(Errc::Closed);
  }

  phase_entered_ms_ = now_ms;
  last_activity_ms_ = now_ms;
  last_ping_sent_ms_ = now_ms;

  HelloReq req;
  req.game_build = cfg_.game_build;
  req.mf3_version = cfg_.mf3_version;
  req.hook_set_sha256 = cfg_.hook_set_sha256;
  req.mod_set_sha256 = cfg_.mod_set_sha256;
  req.save_sha256 = cfg_.save_sha256;
  req.player_name = cfg_.player_name;
  req.client_caps = cfg_.client_caps;

  if (const auto res =
          conn_.send_message(Priority::Control, req, FrameLimits{}.pre_handshake_max_payload);
      !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  state_ = ClientState::HandshakeSent;
  return {};
}

void LockstepClient::poll(TimeMs now_ms) {
  // Always flush pending frames and advance graceful EOF drain (even after
  // transitioning to Disconnected, e.g. Disconnect or JoinReady(false)).
  (void)conn_.flush(now_ms);

  if (state_ == ClientState::Idle || state_ == ClientState::Disconnected ||
      state_ == ClientState::Rejected) {
    return;
  }

  const auto pump_res = conn_.pump_incoming(kMaxIncomingBytesPerPoll);
  while (auto frame_res = conn_.poll_frame()) {
    if (!frame_res->has_value()) {
      fail_protocol("frame decode error from host", now_ms);
      return;
    }
    handle_frame(**frame_res, now_ms);
    if (state_ == ClientState::Disconnected || state_ == ClientState::Rejected) {
      return;
    }
  }

  if (!pump_res && state_ != ClientState::Disconnected && state_ != ClientState::Rejected) {
    if (resync_ != nullptr && resync_->writer != nullptr) {
      resync_->writer->abort();
      const std::uint64_t tid = resync_->transfer_id;
      resync_.reset();
      events_.emplace_back(
          ClientResyncFailed{.transfer_id = tid, .reason = DisconnectReason::Normal});
    }
    transition_disconnected(DisconnectReason::Normal, "connection closed by host", false, now_ms);
    return;
  }

  if (state_ == ClientState::HandshakeSent) {
    if (cfg_.idle_timeout_ms != 0 && now_ms >= last_activity_ms_ &&
        now_ms - last_activity_ms_ >= cfg_.idle_timeout_ms) {
      transition_disconnected(DisconnectReason::Timeout, "handshake timed out", true, now_ms);
    }
    return;
  }

  if (state_ == ClientState::Lobby) {
    if (cfg_.lobby_idle_timeout_ms != 0 && now_ms >= last_activity_ms_ &&
        now_ms - last_activity_ms_ >= cfg_.lobby_idle_timeout_ms) {
      transition_disconnected(DisconnectReason::Timeout, "host timed out", true, now_ms);
      return;
    }
    send_heartbeat_if_due(now_ms);
    pump_lobby_save(now_ms);
    return;
  }

  if (state_ == ClientState::LoadingSave ||
      (state_ == ClientState::WaitingStart && !resync_waiting_session_start_)) {
    if (cfg_.loading_timeout_ms != 0 && now_ms >= phase_entered_ms_ &&
        now_ms - phase_entered_ms_ >= cfg_.loading_timeout_ms) {
      transition_disconnected(DisconnectReason::Timeout, "save load timed out", true, now_ms);
    }
    return;
  }

  if (state_ == ClientState::ResyncReceiving) {
    if (resync_ != nullptr) {
      const bool stalled = cfg_.resync_stall_timeout_ms != 0 &&
                           now_ms >= resync_->last_progress_ms &&
                           now_ms - resync_->last_progress_ms >= cfg_.resync_stall_timeout_ms;
      const bool total_expired = cfg_.resync_total_timeout_ms != 0 &&
                                 now_ms >= resync_->started_ms &&
                                 now_ms - resync_->started_ms >= cfg_.resync_total_timeout_ms;
      if (stalled || total_expired) {
        abort_resync(resync_->transfer_id, DisconnectReason::ResyncTimeout,
                     "resync download timed out", now_ms);
        return;
      }
    }
    send_heartbeat_if_due(now_ms);
    return;
  }

  if (state_ == ClientState::ResyncLoading) {
    pump_resync_loading(now_ms);
    if (state_ == ClientState::ResyncLoading && resync_ != nullptr) {
      const bool load_expired = cfg_.resync_load_timeout_ms != 0 && now_ms >= phase_entered_ms_ &&
                                now_ms - phase_entered_ms_ >= cfg_.resync_load_timeout_ms;
      const bool total_expired = cfg_.resync_total_timeout_ms != 0 &&
                                 now_ms >= resync_->started_ms &&
                                 now_ms - resync_->started_ms >= cfg_.resync_total_timeout_ms;
      if (load_expired || total_expired) {
        abort_resync(resync_->transfer_id, DisconnectReason::ResyncTimeout, "resync load timed out",
                     now_ms);
        return;
      }
      send_heartbeat_if_due(now_ms);
    } else if (state_ == ClientState::WaitingStart) {
      send_heartbeat_if_due(now_ms);
    }
    return;
  }

  if (state_ == ClientState::WaitingStart && resync_waiting_session_start_) {
    // After RESYNC_READY the host may load the save itself (up to its own
    // resync_load_timeout_ms) before sending SESSION_START. The client does not know
    // the host's config, so allow ClientConfig::resync_load_timeout_ms + a margin.
    // The idle timeout does not apply here; the host keeps pinging while it can.
    constexpr TimeMs kHostLoadMarginMs = 10000;
    const bool wait_expired =
        cfg_.resync_load_timeout_ms != 0 && now_ms >= phase_entered_ms_ &&
        now_ms - phase_entered_ms_ >= cfg_.resync_load_timeout_ms + kHostLoadMarginMs;
    // The overall resync budget is extended by the same host-load window.
    const bool total_expired = cfg_.resync_total_timeout_ms != 0 && now_ms >= resync_started_ms_ &&
                               now_ms - resync_started_ms_ >= cfg_.resync_total_timeout_ms +
                                                                  cfg_.resync_load_timeout_ms +
                                                                  kHostLoadMarginMs;
    if (wait_expired || total_expired) {
      const std::uint64_t tid = completed_resync_transfer_id_;
      resync_waiting_session_start_ = false;
      Disconnect disc;
      disc.reason = DisconnectReason::ResyncTimeout;
      disc.message = "resync session start timed out";
      (void)conn_.send_message(Priority::Control, disc);
      events_.emplace_back(
          ClientResyncFailed{.transfer_id = tid, .reason = DisconnectReason::ResyncTimeout});
      transition_disconnected(DisconnectReason::ResyncTimeout, "resync session start timed out",
                              true, now_ms);
      return;
    }
    send_heartbeat_if_due(now_ms);
    return;
  }

  // Running or Desynced: enforce idle timeout and send periodic heartbeats. While
  // Desynced the host may be busy capturing the save, so allow for that.
  TimeMs idle_limit = cfg_.idle_timeout_ms;
  if (state_ == ClientState::Desynced && idle_limit != 0) {
    idle_limit = std::max(idle_limit, cfg_.resync_capture_timeout_ms + 5000);
  }
  if (idle_limit != 0 && now_ms >= last_activity_ms_ && now_ms - last_activity_ms_ >= idle_limit) {
    transition_disconnected(DisconnectReason::Timeout, "host timed out", true, now_ms);
    return;
  }

  send_heartbeat_if_due(now_ms);
}

void LockstepClient::send_heartbeat_if_due(TimeMs now_ms) {
  if (cfg_.heartbeat_interval_ms != 0 && now_ms >= last_ping_sent_ms_ &&
      now_ms - last_ping_sent_ms_ >= cfg_.heartbeat_interval_ms) {
    last_ping_sent_ms_ = now_ms;
    HeartbeatPing ping;
    ping.timestamp_us = now_ms * 1000ULL;
    (void)conn_.send_message(Priority::Control, ping);
    (void)conn_.flush(now_ms);
  }
}

void LockstepClient::handle_frame(const Frame& frame, TimeMs now_ms) {
  last_activity_ms_ = now_ms;

  if (frame.header.msg_type == MsgType::HelloReject) {
    const auto rej = HelloReject::decode(frame.payload);
    if (!rej) {
      fail_protocol("malformed HelloReject", now_ms);
      return;
    }
    handle_hello_reject(frame.header, *rej, now_ms);
    return;
  }

  if (state_ == ClientState::HandshakeSent && frame.header.proto_ver != mf3::core::kProtoVersion) {
    fail_protocol("unexpected protocol version", now_ms);
    return;
  }

  switch (frame.header.msg_type) {
    case MsgType::HelloAccept: {
      const auto msg = HelloAccept::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed HelloAccept", now_ms);
        return;
      }
      handle_hello_accept(*msg, now_ms);
      return;
    }
    case MsgType::SessionStart: {
      const auto msg = SessionStart::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed SessionStart", now_ms);
        return;
      }
      handle_session_start(*msg, now_ms);
      return;
    }
    case MsgType::ModManifest: {
      auto msg = ModManifestMsg::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed ModManifest", now_ms);
        return;
      }
      handle_mod_manifest(std::move(*msg), now_ms);
      return;
    }
    case MsgType::LobbyStart: {
      if (!LobbyStart::decode(frame.payload)) {
        fail_protocol("malformed LobbyStart", now_ms);
        return;
      }
      handle_lobby_start(now_ms);
      return;
    }
    case MsgType::LobbyState: {
      auto msg = LobbyStateMsg::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed LobbyState", now_ms);
        return;
      }
      if (state_ != ClientState::Lobby || !manifest_.has_value()) {
        fail_protocol("unexpected LobbyState", now_ms);
        return;
      }
      lobby_state_ = std::move(*msg);
      ++lobby_state_rev_;
      if (!is_zero_hash(lobby_state_->save_sha256)) {
        expected_save_sha256_ = lobby_state_->save_sha256;  // the host may select another save
      }
      return;
    }
    case MsgType::LobbySaveStart: {
      const auto msg = LobbySaveStart::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed LobbySaveStart", now_ms);
        return;
      }
      handle_lobby_save_start(*msg, now_ms);
      return;
    }
    case MsgType::LobbySaveChunk: {
      const auto msg = LobbySaveChunk::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed LobbySaveChunk", now_ms);
        return;
      }
      handle_lobby_save_chunk(*msg, now_ms);
      return;
    }
    case MsgType::LobbySaveEnd: {
      const auto msg = LobbySaveEnd::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed LobbySaveEnd", now_ms);
        return;
      }
      handle_lobby_save_end(*msg, now_ms);
      return;
    }
    case MsgType::LobbySaveAbort: {
      const auto msg = LobbySaveAbort::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed LobbySaveAbort", now_ms);
        return;
      }
      handle_lobby_save_abort(*msg, now_ms);
      return;
    }
    case MsgType::TickBundle: {
      auto msg = TickBundle::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed TickBundle", now_ms);
        return;
      }
      handle_tick_bundle(std::move(*msg), now_ms);
      return;
    }
    case MsgType::CmdAck: {
      const auto msg = CmdAck::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed CmdAck", now_ms);
        return;
      }
      if (state_ == ClientState::Desynced || state_ == ClientState::ResyncReceiving ||
          state_ == ClientState::ResyncLoading ||
          (state_ == ClientState::WaitingStart && resync_waiting_session_start_)) {
        return;  // ignore in-flight acks arriving during desync/resync
      }
      events_.emplace_back(ClientCommandAcked{
          .client_seq = msg->client_seq,
          .accepted = msg->accepted,
          .reject_reason = msg->reject_reason,
          .scheduled_tick = msg->scheduled_tick,
      });
      return;
    }
    case MsgType::PeerJoined: {
      const auto msg = PeerJoined::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed PeerJoined", now_ms);
        return;
      }
      peers_.push_back(msg->peer);
      events_.emplace_back(ClientPeerJoined{.peer = msg->peer, .join_tick = msg->join_tick});
      return;
    }
    case MsgType::PeerLeft: {
      const auto msg = PeerLeft::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed PeerLeft", now_ms);
        return;
      }
      std::erase_if(peers_, [&](const PeerInfo& p) { return p.client_id == msg->client_id; });
      events_.emplace_back(ClientPeerLeft{
          .client_id = msg->client_id,
          .reason = msg->reason,
          .leave_tick = msg->leave_tick,
      });
      return;
    }
    case MsgType::DesyncNotice: {
      const auto msg = DesyncNotice::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed DesyncNotice", now_ms);
        return;
      }
      if (resync_in_progress() && previous_nonce_.has_value() &&
          msg->world_session_nonce == *previous_nonce_) {
        return;  // ignore late DesyncNotice for the pre-resync session
      }
      if (msg->world_session_nonce != nonce_) {
        fail_protocol("wrong nonce in DesyncNotice", now_ms);
        return;
      }
      if (state_ == ClientState::Running) {
        state_ = ClientState::Desynced;
      }
      events_.emplace_back(ClientDesyncNoticed{.tick = msg->tick, .sum_id = msg->sum_id});
      return;
    }
    case MsgType::ResyncStart: {
      const auto msg = ResyncStart::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed ResyncStart", now_ms);
        return;
      }
      handle_resync_start(*msg, now_ms);
      return;
    }
    case MsgType::ResyncChunk: {
      const auto msg = ResyncChunk::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed ResyncChunk", now_ms);
        return;
      }
      handle_resync_chunk(*msg, now_ms);
      return;
    }
    case MsgType::ResyncEnd: {
      const auto msg = ResyncEnd::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed ResyncEnd", now_ms);
        return;
      }
      handle_resync_end(*msg, now_ms);
      return;
    }
    case MsgType::ResyncAbort: {
      const auto msg = ResyncAbort::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed ResyncAbort", now_ms);
        return;
      }
      handle_resync_abort(*msg, now_ms);
      return;
    }
    case MsgType::HeartbeatPing: {
      const auto msg = HeartbeatPing::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed HeartbeatPing", now_ms);
        return;
      }
      HeartbeatPong pong;
      pong.echo_timestamp_us = msg->timestamp_us;
      pong.completed_tick = barrier_.next_tick() > 0 ? barrier_.next_tick() - 1 : 0;
      (void)conn_.send_message(Priority::Control, pong);
      (void)conn_.flush(now_ms);
      return;
    }
    case MsgType::HeartbeatPong: {
      const auto msg = HeartbeatPong::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed HeartbeatPong", now_ms);
        return;
      }
      ++heartbeat_pongs_received_;
      const std::uint64_t now_us = now_ms * 1000ULL;
      if (now_us >= msg->echo_timestamp_us) {
        const std::uint64_t rtt_ms = (now_us - msg->echo_timestamp_us) / 1000ULL;
        last_rtt_ms_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(rtt_ms, 0xFFFFFFFFULL));
      }
      return;
    }
    case MsgType::Disconnect: {
      const auto msg = Disconnect::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed Disconnect", now_ms);
        return;
      }
      if (resync_ != nullptr) {
        if (resync_->writer != nullptr) {
          resync_->writer->abort();
        }
        const std::uint64_t tid = resync_->transfer_id;
        resync_.reset();
        events_.emplace_back(ClientResyncFailed{.transfer_id = tid, .reason = msg->reason});
      } else if (resync_waiting_session_start_) {
        resync_waiting_session_start_ = false;
        events_.emplace_back(ClientResyncFailed{.transfer_id = completed_resync_transfer_id_,
                                                .reason = msg->reason});
      }
      transition_disconnected(msg->reason, msg->message, false, now_ms);
      return;
    }
    case MsgType::HelloReq:
    case MsgType::HelloReject:
    case MsgType::JoinReady:
    case MsgType::ModSyncStatus:
    case MsgType::LobbyReady:
    case MsgType::LobbySaveReq:
    case MsgType::CmdSubmit:
    case MsgType::TickDone:
    case MsgType::SimControlReq:
    case MsgType::StateSum:
    case MsgType::ResyncReady:
      fail_protocol("unexpected message from host", now_ms);
      return;
  }
}

void LockstepClient::handle_hello_accept(const HelloAccept& msg, TimeMs now_ms) {
  if (state_ != ClientState::HandshakeSent) {
    fail_protocol("unexpected HelloAccept", now_ms);
    return;
  }
  client_id_ = msg.client_id;
  assigned_company_id_ = msg.assigned_company_id;
  nonce_ = msg.world_session_nonce;
  lua_seed_ = msg.lua_seed;
  state_sum_interval_ticks_ = msg.state_sum_interval_ticks;
  input_delay_ticks_ = msg.input_delay_ticks;
  paused_ = msg.paused;
  sim_speed_ = msg.sim_speed;
  expected_save_sha256_ = msg.save_sha256;
  peers_ = msg.peers;
  barrier_.reset(nonce_, msg.start_tick);
  conn_.set_phase(Phase::Established);
  phase_entered_ms_ = now_ms;
  // A client that asked for the lobby waits for MOD_MANIFEST and LOBBY_START before it loads.
  state_ = (cfg_.client_caps & mf3::core::kCapModhubSync) != 0 ? ClientState::Lobby
                                                               : ClientState::LoadingSave;

  events_.emplace_back(ClientHandshakeAccepted{
      .client_id = client_id_,
      .company_id = assigned_company_id_,
      .world_session_nonce = nonce_,
      .lua_seed = lua_seed_,
      .start_tick = msg.start_tick,
      .expected_save_sha256 = expected_save_sha256_,
  });
}

void LockstepClient::handle_hello_reject(const FrameHeader& header, const HelloReject& msg,
                                         TimeMs now_ms) {
  if (state_ != ClientState::HandshakeSent) {
    fail_protocol("unexpected HelloReject", now_ms);
    return;
  }
  const RejectReason effective = mf3::core::effective_reject_reason(header, msg);
  state_ = ClientState::Rejected;
  events_.emplace_back(ClientHandshakeRejected{
      .reason = effective,
      .host_proto_ver = header.proto_ver,
      .message = msg.message,
  });
  conn_.close_immediately();
}

void LockstepClient::handle_mod_manifest(ModManifestMsg msg, TimeMs now_ms) {
  if (state_ != ClientState::Lobby) {
    fail_protocol("unexpected ModManifest", now_ms);
    return;
  }
  // A second manifest in the lobby: the host selected another save (D-131).
  const bool replaced = manifest_.has_value();
  manifest_ = std::move(msg.manifest);
  events_.emplace_back(ClientModManifest{.manifest = *manifest_, .replaced = replaced});
}

void LockstepClient::handle_lobby_start(TimeMs now_ms) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    fail_protocol("unexpected LobbyStart", now_ms);
    return;
  }
  // The host cancelled every lobby save transfer before LOBBY_START.
  fail_lobby_save(LobbySaveError::Cancelled, true, false);
  state_ = ClientState::LoadingSave;
  phase_entered_ms_ = now_ms;
  events_.emplace_back(ClientLobbyStarted{});
}

void LockstepClient::handle_session_start(const SessionStart& msg, TimeMs now_ms) {
  if (state_ != ClientState::WaitingStart) {
    fail_protocol("unexpected SessionStart", now_ms);
    return;
  }
  if (msg.world_session_nonce != nonce_) {
    fail_protocol("wrong nonce in SessionStart", now_ms);
    return;
  }
  const bool from_resync = resync_waiting_session_start_;
  if (from_resync && msg.start_tick != completed_resync_start_tick_) {
    // The tick the host starts at must match what ResyncStart announced.
    fail_protocol("SessionStart start_tick differs from ResyncStart", now_ms);
    return;
  }
  resync_waiting_session_start_ = false;
  previous_nonce_.reset();

  barrier_.reset(nonce_, msg.start_tick);
  paused_ = msg.paused;
  sim_speed_ = msg.sim_speed;
  phase_entered_ms_ = now_ms;
  last_activity_ms_ = now_ms;
  last_ping_sent_ms_ = now_ms;
  state_ = ClientState::Running;
  events_.emplace_back(ClientSessionStarted{
      .start_tick = msg.start_tick,
      .paused = paused_,
      .sim_speed = sim_speed_,
  });
  if (from_resync) {
    ClientResyncTimings timings = completed_resync_timings_;
    timings.wait_start_ms = elapsed_ms(completed_resync_ready_ms_, now_ms);
    timings.total_ms = elapsed_ms(resync_started_ms_, now_ms);
    events_.emplace_back(ClientResyncCompleted{
        .transfer_id = completed_resync_transfer_id_,
        .new_world_session_nonce = nonce_,
        .new_start_tick = msg.start_tick,
        .save_sha256 = expected_save_sha256_,
        .compressed_bytes = completed_resync_compressed_bytes_,
        .timings = timings,
    });
  }
}

void LockstepClient::handle_tick_bundle(TickBundle bundle, TimeMs now_ms) {
  if (state_ == ClientState::Desynced || state_ == ClientState::ResyncReceiving ||
      state_ == ClientState::ResyncLoading ||
      (state_ == ClientState::WaitingStart && resync_waiting_session_start_)) {
    // DesyncNotice/ResyncStart can arrive ahead of or interleaved with in-flight
    // bundles from the pre-resync session. Ignore stale bundles from the
    // previous session nonce instead of raising ProtoError.
    const WorldNonce stale_nonce = previous_nonce_.value_or(nonce_);
    if (bundle.world_session_nonce != stale_nonce) {
      fail_protocol("wrong nonce in TickBundle", now_ms);
    }
    return;
  }
  if (state_ != ClientState::Running) {
    fail_protocol("TickBundle outside Running state", now_ms);
    return;
  }
  if (!barrier_.on_bundle(std::move(bundle))) {
    fail_protocol("TickBarrier rejected TickBundle", now_ms);
  }
}

void LockstepClient::handle_resync_start(const ResyncStart& msg, TimeMs now_ms) {
  if (state_ != ClientState::Desynced && state_ != ClientState::Running) {
    fail_protocol("unexpected ResyncStart", now_ms);
    return;
  }
  if (msg.transfer_id == 0 || msg.new_world_session_nonce == 0 ||
      msg.new_world_session_nonce == nonce_) {
    fail_protocol("invalid ResyncStart metadata", now_ms);
    return;
  }
  if (save_provider_ == nullptr || sha256_ == nullptr) {
    abort_resync(msg.transfer_id, DisconnectReason::ResyncFailed, "resync provider not configured",
                 now_ms);
    return;
  }
  if (msg.uncompressed_bytes > cfg_.max_resync_save_bytes ||
      (msg.compressed_bytes != 0 && msg.compressed_bytes > cfg_.max_resync_compressed_bytes)) {
    abort_resync(msg.transfer_id, DisconnectReason::ResyncTooLarge, "resync save exceeds limit",
                 now_ms);
    return;
  }

  auto decompressor = ZstdStreamDecompressor::create(msg.uncompressed_bytes);
  auto sha_stream = sha256_->create_stream();
  const SaveMetadata expected_meta{
      .start_tick = msg.new_start_tick,
      .uncompressed_bytes = msg.uncompressed_bytes,
      .save_sha256 = msg.save_sha256,
  };
  auto writer =
      save_provider_->begin_receive(msg.transfer_id, expected_meta, msg.new_world_session_nonce);
  if (!decompressor || sha_stream == nullptr || !writer) {
    if (writer && *writer != nullptr) {
      (*writer)->abort();
    }
    abort_resync(msg.transfer_id, DisconnectReason::ResyncFailed,
                 "failed to initialize resync receiver", now_ms);
    return;
  }

  auto r = std::make_unique<ActiveClientResync>();
  r->transfer_id = msg.transfer_id;
  r->new_nonce = msg.new_world_session_nonce;
  r->new_start_tick = msg.new_start_tick;
  r->expected_compressed_bytes = msg.compressed_bytes;
  r->expected_uncompressed_bytes = msg.uncompressed_bytes;
  r->expected_sha256 = msg.save_sha256;
  r->started_ms = now_ms;
  r->last_progress_ms = now_ms;
  r->decompressor = std::move(*decompressor);
  r->sha256_stream = std::move(sha_stream);
  r->writer = std::move(*writer);

  previous_nonce_ = nonce_;
  resync_ = std::move(r);
  state_ = ClientState::ResyncReceiving;
  phase_entered_ms_ = now_ms;

  events_.emplace_back(ClientResyncStarted{
      .transfer_id = msg.transfer_id,
      .new_world_session_nonce = msg.new_world_session_nonce,
      .new_start_tick = msg.new_start_tick,
      .uncompressed_bytes = msg.uncompressed_bytes,
      .save_sha256 = msg.save_sha256,
  });
}

void LockstepClient::handle_resync_chunk(const ResyncChunk& msg, TimeMs now_ms) {
  if (state_ != ClientState::ResyncReceiving || resync_ == nullptr ||
      msg.transfer_id != resync_->transfer_id || msg.data.empty() ||
      msg.byte_offset != resync_->received_compressed_bytes) {
    fail_protocol("unexpected or out-of-order ResyncChunk", now_ms);
    return;
  }

  if (msg.data.size() > cfg_.max_resync_compressed_bytes - resync_->received_compressed_bytes ||
      (resync_->expected_compressed_bytes != 0 &&
       msg.data.size() > resync_->expected_compressed_bytes - resync_->received_compressed_bytes)) {
    abort_resync(resync_->transfer_id, DisconnectReason::ResyncTooLarge,
                 "resync compressed stream exceeds limit", now_ms);
    return;
  }

  if (resync_out_buf_.size() != kResyncDecompressBufSize) {
    resync_out_buf_.resize(kResyncDecompressBufSize);
  }
  std::vector<std::uint8_t>& out_buf = resync_out_buf_;
  std::size_t in_pos = 0;
  while (in_pos < msg.data.size() || !resync_->decompressor->frame_finished()) {
    const auto in_span = std::span<const std::uint8_t>(msg.data).subspan(in_pos);
    std::size_t consumed = 0;
    const auto step = [&] {
      const ScopedAccumulate timer(resync_->decompress_time);
      return resync_->decompressor->decompress(in_span, consumed, out_buf);
    }();
    if (!step) {
      const DisconnectReason reason = step.error() == Errc::TooLarge
                                          ? DisconnectReason::ResyncTooLarge
                                          : DisconnectReason::ResyncFailed;
      abort_resync(resync_->transfer_id, reason, "resync decompression failed", now_ms);
      return;
    }
    in_pos += consumed;
    if (step->bytes_written > 0) {
      const auto plain = std::span<const std::uint8_t>(out_buf).first(step->bytes_written);
      {
        const ScopedAccumulate timer(resync_->sha_time);
        resync_->sha256_stream->update(plain);
      }
      const auto wres = [&] {
        const ScopedAccumulate timer(resync_->write_time);
        return resync_->writer->write(plain);
      }();
      if (!wres) {
        abort_resync(resync_->transfer_id, DisconnectReason::ResyncFailed, "save writer failed",
                     now_ms);
        return;
      }
      resync_->decompressed_bytes += step->bytes_written;
    }
    if (step->frame_finished) {
      break;
    }
    if (in_pos >= msg.data.size() && step->bytes_written == 0) {
      break;
    }
  }

  resync_->received_compressed_bytes += msg.data.size();
  ++resync_->chunks_received;
  resync_->last_progress_ms = now_ms;
}

void LockstepClient::handle_resync_end(const ResyncEnd& msg, TimeMs now_ms) {
  if (state_ != ClientState::ResyncReceiving || resync_ == nullptr ||
      msg.transfer_id != resync_->transfer_id) {
    fail_protocol("unexpected ResyncEnd", now_ms);
    return;
  }

  if (msg.save_sha256 != resync_->expected_sha256) {
    abort_resync(resync_->transfer_id, DisconnectReason::ResyncHashMismatch,
                 "resync metadata sha256 mismatch", now_ms);
    return;
  }
  if (msg.compressed_bytes != resync_->received_compressed_bytes ||
      (resync_->expected_compressed_bytes != 0 &&
       msg.compressed_bytes != resync_->expected_compressed_bytes) ||
      !resync_->decompressor->frame_finished() ||
      resync_->decompressed_bytes != resync_->expected_uncompressed_bytes) {
    abort_resync(resync_->transfer_id, DisconnectReason::ResyncFailed, "resync stream incomplete",
                 now_ms);
    return;
  }

  const Hash256 computed = resync_->sha256_stream->finalize();
  if (computed != resync_->expected_sha256) {
    abort_resync(resync_->transfer_id, DisconnectReason::ResyncHashMismatch,
                 "resync save sha256 mismatch", now_ms);
    return;
  }

  const SaveMetadata meta{
      .start_tick = resync_->new_start_tick,
      .uncompressed_bytes = resync_->expected_uncompressed_bytes,
      .save_sha256 = computed,
  };
  if (const auto bres = resync_->writer->begin_load(meta, resync_->new_nonce); !bres) {
    abort_resync(resync_->transfer_id, DisconnectReason::ResyncFailed, "failed to begin save load",
                 now_ms);
    return;
  }

  resync_->end_received_ms = now_ms;
  state_ = ClientState::ResyncLoading;
  phase_entered_ms_ = now_ms;
  pump_resync_loading(now_ms);
}

void LockstepClient::pump_resync_loading(TimeMs now_ms) {
  if (state_ != ClientState::ResyncLoading || resync_ == nullptr) {
    return;
  }

  const auto poll_res = resync_->writer->poll_load();
  if (!poll_res) {
    abort_resync(resync_->transfer_id, DisconnectReason::ResyncFailed, "save load failed", now_ms);
    return;
  }
  const std::optional<Hash256>& loaded_opt = *poll_res;
  if (!loaded_opt.has_value()) {
    return;
  }

  const Hash256 loaded_hash = *loaded_opt;
  const bool ok = (loaded_hash == resync_->expected_sha256);

  ResyncReady ready;
  ready.transfer_id = resync_->transfer_id;
  ready.loaded_ok = ok;
  ready.loaded_save_sha256 = loaded_hash;
  (void)conn_.send_message(Priority::Control, ready);
  (void)conn_.flush(now_ms);

  if (!ok) {
    const std::uint64_t tid = resync_->transfer_id;
    resync_->writer->abort();
    resync_.reset();
    events_.emplace_back(
        ClientResyncFailed{.transfer_id = tid, .reason = DisconnectReason::ResyncHashMismatch});
    transition_disconnected(DisconnectReason::ResyncHashMismatch, "loaded save sha256 mismatch",
                            true, now_ms);
    return;
  }

  nonce_ = resync_->new_nonce;
  expected_save_sha256_ = resync_->expected_sha256;
  completed_resync_transfer_id_ = resync_->transfer_id;
  completed_resync_start_tick_ = resync_->new_start_tick;
  completed_resync_compressed_bytes_ = resync_->received_compressed_bytes;
  resync_started_ms_ = resync_->started_ms;
  completed_resync_ready_ms_ = now_ms;
  completed_resync_timings_ = ClientResyncTimings{
      .receive_ms = elapsed_ms(resync_->started_ms, resync_->end_received_ms),
      .load_ms = elapsed_ms(resync_->end_received_ms, now_ms),
      .decompress_ms = to_ms(resync_->decompress_time),
      .sha_ms = to_ms(resync_->sha_time),
      .write_ms = to_ms(resync_->write_time),
      .chunks_received = resync_->chunks_received,
  };
  resync_waiting_session_start_ = true;
  resync_.reset();

  state_ = ClientState::WaitingStart;
  phase_entered_ms_ = now_ms;
}

void LockstepClient::handle_resync_abort(const ResyncAbort& msg, TimeMs now_ms) {
  // Running is allowed: the host can start a resync manually (no DesyncNotice).
  if (state_ != ClientState::Running && state_ != ClientState::Desynced &&
      state_ != ClientState::ResyncReceiving && state_ != ClientState::ResyncLoading &&
      !(state_ == ClientState::WaitingStart && resync_waiting_session_start_)) {
    fail_protocol("unexpected ResyncAbort", now_ms);
    return;
  }
  if (resync_ != nullptr) {
    if (msg.transfer_id != resync_->transfer_id) {
      fail_protocol("mismatched transfer_id in ResyncAbort", now_ms);
      return;
    }
    if (resync_->writer != nullptr) {
      resync_->writer->abort();
    }
    resync_.reset();
  }
  resync_waiting_session_start_ = false;
  events_.emplace_back(ClientResyncFailed{.transfer_id = msg.transfer_id, .reason = msg.reason});
  transition_disconnected(msg.reason, "resync aborted by host", false, now_ms);
}

void LockstepClient::abort_resync(std::uint64_t transfer_id, DisconnectReason reason,
                                  std::string_view message, TimeMs now_ms) {
  if (resync_ != nullptr && resync_->writer != nullptr) {
    resync_->writer->abort();
  }
  resync_.reset();
  resync_waiting_session_start_ = false;

  ResyncAbort abort_msg;
  abort_msg.transfer_id = transfer_id;
  abort_msg.reason = reason;
  (void)conn_.send_message(Priority::Control, abort_msg);

  Disconnect disc;
  disc.reason = reason;
  disc.message = std::string(message);
  (void)conn_.send_message(Priority::Control, disc);

  events_.emplace_back(ClientResyncFailed{.transfer_id = transfer_id, .reason = reason});
  transition_disconnected(reason, message, true, now_ms);
}

Result<void> LockstepClient::send_mod_status(const ModSyncStatus& status) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    return fail(Errc::OutOfOrder);
  }
  if (const auto res = conn_.send_message(Priority::Control, ModSyncStatusMsg{.status = status});
      !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return {};
}

Result<void> LockstepClient::send_lobby_ready(bool ready) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    return fail(Errc::OutOfOrder);
  }
  if (const auto res = conn_.send_message(Priority::Control, LobbyReady{.ready = ready}); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return {};
}

namespace {
bool lobby_save_running(const LobbySaveProgress& p) noexcept {
  return p.state == LobbySaveProgress::State::Requested ||
         p.state == LobbySaveProgress::State::Receiving;
}
}  // namespace

Result<void> LockstepClient::request_lobby_save(TimeMs now_ms) {
  if (state_ != ClientState::Lobby || !manifest_.has_value() || !lobby_state_.has_value() ||
      is_zero_hash(lobby_state_->save_sha256) || lobby_save_running(lobby_save_progress_)) {
    return fail(Errc::OutOfOrder);
  }
  if (lobby_save_sink_ == nullptr || lobby_save_sha256_ == nullptr) {
    return fail(Errc::BadValue);
  }
  const Hash256 sha = lobby_state_->save_sha256;
  if (const auto res = conn_.send_message(Priority::Control, LobbySaveReq{.save_sha256 = sha});
      !res) {
    return fail(res.error());
  }
  (void)conn_.flush(now_ms);
  lobby_save_progress_ = LobbySaveProgress{};
  lobby_save_progress_.state = LobbySaveProgress::State::Requested;
  lobby_save_progress_.save_sha256 = sha;
  lobby_save_last_ms_ = now_ms;
  return {};
}

void LockstepClient::cancel_lobby_save(TimeMs now_ms) {
  if (!lobby_save_running(lobby_save_progress_)) {
    return;
  }
  fail_lobby_save(LobbySaveError::Cancelled, false, true);
  (void)conn_.flush(now_ms);
}

void LockstepClient::fail_lobby_save(LobbySaveError error, bool by_host, bool notify_host) {
  if (!lobby_save_running(lobby_save_progress_)) {
    return;
  }
  const std::uint64_t tid = lobby_save_progress_.transfer_id;
  lobby_save_rx_.reset();  // removes the partial file
  if (notify_host && conn_.is_open()) {
    (void)conn_.send_message(Priority::Control, LobbySaveAbort{.transfer_id = tid, .error = error});
  }
  lobby_save_progress_.state = LobbySaveProgress::State::Failed;
  lobby_save_progress_.error = error;
  events_.emplace_back(
      ClientLobbySaveFailed{.transfer_id = tid, .error = error, .by_host = by_host});
}

void LockstepClient::handle_lobby_save_start(const LobbySaveStart& msg, TimeMs now_ms) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    fail_protocol("unexpected LobbySaveStart", now_ms);
    return;
  }
  if (msg.transfer_id == 0) {
    fail_protocol("invalid LobbySaveStart", now_ms);
    return;
  }
  if (lobby_save_progress_.state != LobbySaveProgress::State::Requested ||
      msg.save_sha256 != lobby_save_progress_.save_sha256) {
    // Answers a request this client cancelled or replaced: refuse it, keep the connection.
    (void)conn_.send_message(Priority::Control, LobbySaveAbort{.transfer_id = msg.transfer_id,
                                                               .error = LobbySaveError::Cancelled});
    (void)conn_.flush(now_ms);
    return;
  }
  lobby_save_progress_.transfer_id = msg.transfer_id;
  lobby_save_progress_.total_bytes = msg.uncompressed_bytes;
  lobby_save_last_ms_ = now_ms;
  std::unique_ptr<detail::LobbySaveReceiver> rx;
  const auto error =
      lobby_save_sink_ == nullptr || lobby_save_sha256_ == nullptr
          ? std::optional<LobbySaveError>{LobbySaveError::WriteFailed}
          : detail::LobbySaveReceiver::create(msg, *lobby_save_sink_, *lobby_save_sha256_,
                                              lobby_save_limits(cfg_), rx);
  if (error) {
    fail_lobby_save(*error, false, true);
    (void)conn_.flush(now_ms);
    return;
  }
  lobby_save_rx_ = std::move(rx);
  lobby_save_progress_.state = LobbySaveProgress::State::Receiving;
}

void LockstepClient::handle_lobby_save_chunk(const LobbySaveChunk& msg, TimeMs now_ms) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    fail_protocol("unexpected LobbySaveChunk", now_ms);
    return;
  }
  if (lobby_save_progress_.state != LobbySaveProgress::State::Receiving ||
      lobby_save_rx_ == nullptr || msg.transfer_id != lobby_save_rx_->transfer_id()) {
    return;  // the rest of a transfer this client cancelled
  }
  if (const auto error = lobby_save_rx_->on_chunk(msg)) {
    fail_lobby_save(*error, false, true);
    (void)conn_.flush(now_ms);
    return;
  }
  lobby_save_progress_.received_bytes = lobby_save_rx_->received_bytes();
  lobby_save_last_ms_ = now_ms;
}

void LockstepClient::handle_lobby_save_end(const LobbySaveEnd& msg, TimeMs now_ms) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    fail_protocol("unexpected LobbySaveEnd", now_ms);
    return;
  }
  if (lobby_save_progress_.state != LobbySaveProgress::State::Receiving ||
      lobby_save_rx_ == nullptr || msg.transfer_id != lobby_save_rx_->transfer_id()) {
    return;
  }
  if (const auto error = lobby_save_rx_->on_end(msg)) {
    fail_lobby_save(*error, false, true);
    (void)conn_.flush(now_ms);
    return;
  }
  const std::uint64_t bytes = lobby_save_rx_->uncompressed_bytes();
  lobby_save_rx_.reset();
  lobby_save_progress_.state = LobbySaveProgress::State::Done;
  lobby_save_progress_.received_bytes = bytes;
  events_.emplace_back(ClientLobbySaveReceived{
      .transfer_id = msg.transfer_id, .save_sha256 = msg.save_sha256, .uncompressed_bytes = bytes});
}

void LockstepClient::handle_lobby_save_abort(const LobbySaveAbort& msg, TimeMs now_ms) {
  if (state_ != ClientState::Lobby || !manifest_.has_value()) {
    fail_protocol("unexpected LobbySaveAbort", now_ms);
    return;
  }
  const bool match =
      (lobby_save_progress_.state == LobbySaveProgress::State::Requested && msg.transfer_id == 0) ||
      (lobby_save_progress_.state == LobbySaveProgress::State::Receiving &&
       msg.transfer_id == lobby_save_progress_.transfer_id);
  if (!match) {
    return;  // stale
  }
  fail_lobby_save(msg.error, true, false);
}

void LockstepClient::pump_lobby_save(TimeMs now_ms) {
  if (!lobby_save_running(lobby_save_progress_) || cfg_.lobby_save_stall_timeout_ms == 0) {
    return;
  }
  if (now_ms >= lobby_save_last_ms_ &&
      now_ms - lobby_save_last_ms_ >= cfg_.lobby_save_stall_timeout_ms) {
    fail_lobby_save(LobbySaveError::Timeout, false, true);
    (void)conn_.flush(now_ms);
  }
}

Result<void> LockstepClient::notify_save_loaded(const mf3::core::Hash256& loaded_save_sha256,
                                                bool ok) {
  if (state_ != ClientState::LoadingSave) {
    return fail(Errc::OutOfOrder);
  }
  JoinReady ready;
  ready.world_session_nonce = nonce_;
  ready.loaded_save_sha256 = loaded_save_sha256;
  ready.ok = ok;
  if (const auto res = conn_.send_message(Priority::Control, ready); !res) {
    return fail(res.error());
  }
  if (!ok) {
    transition_disconnected(DisconnectReason::ResyncFailed, "local save load failed", true);
    return {};
  }
  (void)conn_.flush();
  state_ = ClientState::WaitingStart;
  return {};
}

Result<std::uint64_t> LockstepClient::submit_command(mf3::core::CompanyId acting_company_id,
                                                     OpaqueCommand command) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  if (command.payload.size() > std::min(cfg_.max_cmd_data_bytes, mf3::core::kMaxCmdData)) {
    return fail(Errc::TooLarge);
  }
  const std::uint64_t seq = next_client_seq_++;
  CmdSubmit msg;
  msg.world_session_nonce = nonce_;
  msg.client_seq = seq;
  msg.acting_company_id = acting_company_id;
  msg.cmd_kind = command.cmd_kind;
  msg.bbox = command.bbox;
  msg.cmd_data = std::move(command.payload);

  if (const auto res = conn_.send_message(Priority::Lockstep, msg); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return seq;
}

Result<std::uint64_t> LockstepClient::request_pause(bool paused) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  const std::uint64_t seq = next_client_seq_++;
  SimControlReq req;
  req.world_session_nonce = nonce_;
  req.client_seq = seq;
  req.action = SimControlAction::SetPause;
  req.value = paused ? 1 : 0;
  if (const auto res = conn_.send_message(Priority::Control, req); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return seq;
}

Result<std::uint64_t> LockstepClient::request_speed(std::uint8_t speed) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  if (!mf3::core::is_valid_sim_speed(speed)) {
    return fail(Errc::BadValue);
  }
  const std::uint64_t seq = next_client_seq_++;
  SimControlReq req;
  req.world_session_nonce = nonce_;
  req.client_seq = seq;
  req.action = SimControlAction::SetSpeed;
  req.value = speed;
  if (const auto res = conn_.send_message(Priority::Control, req); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return seq;
}

Result<TickBundle> LockstepClient::consume_next_tick() {
  if (!can_execute_next_tick()) {
    return fail(Errc::OutOfOrder);
  }

  TickBundle out;
  out.world_session_nonce = nonce_;
  out.target_tick = barrier_.next_tick();
  out.granted_tick = barrier_.next_tick();
  out.paused = barrier_.paused_for_next();
  out.sim_speed = barrier_.sim_speed_for_next();
  const auto cmds = barrier_.commands_for_next();
  out.cmds.assign(cmds.begin(), cmds.end());

  const auto done = barrier_.complete_tick();
  if (!done) {
    return fail(done.error());
  }
  paused_ = out.paused;
  sim_speed_ = out.sim_speed;

  if (const auto res = conn_.send_message(Priority::Lockstep, *done); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return out;
}

Result<void> LockstepClient::submit_state_sum(Tick tick, std::vector<mf3::core::SumEntry> sums) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  StateSum msg;
  msg.world_session_nonce = nonce_;
  msg.tick = tick;
  msg.sums = std::move(sums);
  if (const auto res = conn_.send_message(Priority::Lockstep, msg); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return {};
}

void LockstepClient::disconnect(DisconnectReason reason, std::string_view message) {
  if (state_ == ClientState::Idle || state_ == ClientState::Disconnected ||
      state_ == ClientState::Rejected) {
    return;
  }
  if (resync_ != nullptr && resync_->writer != nullptr) {
    resync_->writer->abort();
  }
  resync_.reset();
  resync_waiting_session_start_ = false;
  Disconnect disc;
  disc.reason = reason;
  disc.message = std::string(message);
  (void)conn_.send_message(Priority::Control, disc);
  transition_disconnected(reason, message, true);
}

std::vector<ClientEvent> LockstepClient::take_events() {
  std::vector<ClientEvent> out;
  out.swap(events_);
  return out;
}

void LockstepClient::fail_protocol(std::string_view message, std::optional<TimeMs> now_ms) {
  if (resync_ != nullptr) {
    if (resync_->writer != nullptr) {
      resync_->writer->abort();
    }
    const std::uint64_t tid = resync_->transfer_id;
    resync_.reset();
    events_.emplace_back(
        ClientResyncFailed{.transfer_id = tid, .reason = DisconnectReason::ProtoError});
  } else if (resync_waiting_session_start_) {
    resync_waiting_session_start_ = false;
    events_.emplace_back(ClientResyncFailed{.transfer_id = completed_resync_transfer_id_,
                                            .reason = DisconnectReason::ProtoError});
  }
  Disconnect disc;
  disc.reason = DisconnectReason::ProtoError;
  disc.message = std::string(message);
  (void)conn_.send_message(Priority::Control, disc);
  transition_disconnected(DisconnectReason::ProtoError, message, true, now_ms);
}

void LockstepClient::transition_disconnected(DisconnectReason reason, std::string_view message,
                                             bool graceful_close, std::optional<TimeMs> now_ms) {
  if (lobby_save_rx_ != nullptr) {
    lobby_save_rx_.reset();  // removes the partial file
  }
  if (lobby_save_progress_.state == LobbySaveProgress::State::Requested ||
      lobby_save_progress_.state == LobbySaveProgress::State::Receiving) {
    lobby_save_progress_.state = LobbySaveProgress::State::Failed;
    lobby_save_progress_.error = LobbySaveError::Cancelled;
  }
  state_ = ClientState::Disconnected;
  if (graceful_close) {
    conn_.close_gracefully(now_ms, cfg_.eof_drain_timeout_ms);
  } else {
    conn_.close_immediately();
  }
  events_.emplace_back(ClientDisconnected{.reason = reason, .message = std::string(message)});
}

}  // namespace mf3::net
