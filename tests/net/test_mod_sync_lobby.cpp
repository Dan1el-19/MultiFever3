// Lobby phase of mod synchronization (docs/MOD_SYNC.md, docs/PROTOCOL.md §3.1): a client that sets
// kCapModhubSync is accepted before any world exists, receives MOD_MANIFEST, reports
// MOD_SYNC_STATUS, and the host starts the session (LOBBY_START, then JOIN_READY / SESSION_START)
// only once every lobby client reported Ready. Everything runs on the in-memory transport.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "mf3/core/modset/mod_sync_codec.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "sha256_portable.hpp"

using namespace mf3::core;
using namespace mf3::net;

namespace {

Hash256 make_hash(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 13U + i);
  }
  return h;
}

ModSyncManifest make_manifest() {
  ModSyncManifest m;
  m.mp_version = "0.1.0";
  m.mp_digest = make_hash(0x5A);
  m.dlcs = {SyncDlc{"dlc_a", 1}};
  m.mods = {SyncMod{.id = "mf3_bridge_1",
                    .kind = ModKind::MpSelf,
                    .revision = 1,
                    .total_size = 300,
                    .file_count = 2,
                    .content_hash = make_hash(1)},
            SyncMod{.id = "alpha_1",
                    .kind = ModKind::ModHub,
                    .modhub_mod_id = 6422905,
                    .revision = 4,
                    .total_size = 1234,
                    .file_count = 2,
                    .content_hash = make_hash(2)}};
  m.mod_params = {SyncModParams{"alpha_1", {{"speed", 2}}}};
  return m;
}

HostConfig lobby_host_config() {
  HostConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.world_session_nonce = 1001;
  cfg.max_lead_ticks = 6;
  cfg.state_sum_interval_ticks = 10;
  return cfg;
}

// A lobby-aware joiner that does not have the host's mods and has not loaded the save yet.
ClientConfig lobby_client_config(std::string name) {
  ClientConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xDD);  // differs from the host
  cfg.save_sha256 = Hash256{};           // nothing loaded yet
  cfg.player_name = std::move(name);
  cfg.client_caps = kCapModhubSync;
  return cfg;
}

ClientConfig legacy_client_config(std::string name) {
  ClientConfig cfg = lobby_client_config(std::move(name));
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.client_caps = 0;
  return cfg;
}

ModSyncStatus status(SyncState state, std::uint32_t done = 0, std::uint32_t total = 0) {
  ModSyncStatus s;
  s.state = state;
  s.completed = done;
  s.total = total;
  return s;
}

struct Rig {
  InMemoryNetwork net;
  std::unique_ptr<LockstepHost> host;
  std::vector<std::unique_ptr<LockstepClient>> clients;

  explicit Rig(HostConfig cfg = lobby_host_config(), bool with_manifest = true) {
    host = std::make_unique<LockstepHost>(std::move(cfg));
    if (with_manifest) {
      REQUIRE(host->set_mod_manifest(make_manifest()).has_value());
    }
  }

  LockstepClient& add_client(ClientConfig cfg) {
    auto [c, h] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(host->accept_connection(std::move(h), net.now_ms()).has_value());
    clients.push_back(std::make_unique<LockstepClient>(std::move(c), std::move(cfg)));
    REQUIRE(clients.back()->start(net.now_ms()).has_value());
    return *clients.back();
  }

  void pump(TimeMs step_ms = 10) {
    net.advance_by(step_ms);
    host->poll(net.now_ms());
    for (auto& c : clients) {
      c->poll(net.now_ms());
    }
  }

  void pump_for(TimeMs total_ms, TimeMs step_ms = 10) {
    for (TimeMs t = 0; t < total_ms; t += step_ms) {
      pump(step_ms);
    }
  }

  template <class Pred>
  bool pump_until(Pred pred, int max_steps = 100) {
    for (int i = 0; i < max_steps; ++i) {
      if (pred()) {
        return true;
      }
      pump();
    }
    return pred();
  }

  void report(LockstepClient& c, const ModSyncStatus& s) {
    REQUIRE(c.send_mod_status(s).has_value());
    pump_for(40);
  }
};

template <class Ev, class Events>
const Ev* find_event(const Events& events) {
  for (const auto& e : events) {
    if (const auto* p = std::get_if<Ev>(&e)) {
      return p;
    }
  }
  return nullptr;
}

// Speaks the protocol by hand: either side of a link without a LockstepHost/Client behind it.
struct RawPeer {
  FramedConnection conn;
  explicit RawPeer(std::unique_ptr<InMemoryStream> stream) : conn(std::move(stream)) {}

  template <class T>
  void send(const T& msg, std::uint32_t max_payload = FrameLimits{}.established_max_payload) {
    REQUIRE(conn.send_message(Priority::Control, msg, max_payload).has_value());
    (void)conn.flush();
  }

  void send_raw(MsgType type, const Bytes& payload) {
    const auto frame = encode_frame(type, payload);
    REQUIRE(frame.has_value());
    REQUIRE(conn.enqueue_frame(Priority::Control, *frame).has_value());
    (void)conn.flush();
  }

  std::vector<Frame> drain() {
    std::vector<Frame> out;
    (void)conn.pump_incoming();
    while (auto fr = conn.poll_frame()) {
      if (fr->has_value()) {
        out.push_back(**fr);
      }
    }
    return out;
  }
};

HelloReq raw_lobby_hello() {
  HelloReq hello;
  hello.game_build = 40444;
  hello.mf3_version = 0x00010000U;
  hello.hook_set_sha256 = make_hash(0xA1);
  hello.mod_set_sha256 = make_hash(0xDD);
  hello.player_name = "Raw";
  hello.client_caps = kCapModhubSync;
  return hello;
}

// Connects a RawPeer to `rig.host` as a lobby client and returns it after HELLO_ACCEPT and
// MOD_MANIFEST arrived.
std::unique_ptr<RawPeer> raw_lobby_join(Rig& rig) {
  auto [c, h] = rig.net.create_link(LinkConfig{.one_way_latency_ms = 5});
  REQUIRE(rig.host->accept_connection(std::move(h), rig.net.now_ms()).has_value());
  auto peer = std::make_unique<RawPeer>(std::move(c));
  peer->send(raw_lobby_hello(), FrameLimits{}.pre_handshake_max_payload);
  rig.pump_for(40);
  peer->conn.set_phase(Phase::Established);
  const auto frames = peer->drain();
  REQUIRE(frames.size() >= 2);
  REQUIRE(frames[0].header.msg_type == MsgType::HelloAccept);
  REQUIRE(frames[1].header.msg_type == MsgType::ModManifest);
  return peer;
}

std::optional<DisconnectReason> disconnect_reason_in(const std::vector<Frame>& frames) {
  for (const Frame& f : frames) {
    if (f.header.msg_type == MsgType::Disconnect) {
      const auto d = Disconnect::decode(f.payload);
      if (d) {
        return d->reason;
      }
    }
  }
  return std::nullopt;
}

}  // namespace

TEST_CASE("a client with the capability and another mod set is accepted into the lobby",
          "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));

  CHECK(c.state() == ClientState::Lobby);
  CHECK(rig.host->active_client_count() == 0);  // not a session peer yet
  CHECK(rig.host->lobby_client_count() == 1);

  const auto host_bytes = encode_manifest(make_manifest());
  const auto client_bytes = encode_manifest(*c.mod_manifest());
  REQUIRE(host_bytes.has_value());
  REQUIRE(client_bytes.has_value());
  CHECK(*client_bytes == *host_bytes);

  const auto client_events = c.take_events();
  CHECK(find_event<ClientHandshakeAccepted>(client_events) != nullptr);
  const auto* manifest_event = find_event<ClientModManifest>(client_events);
  REQUIRE(manifest_event != nullptr);
  const auto event_bytes = encode_manifest(manifest_event->manifest);
  REQUIRE(event_bytes.has_value());
  CHECK(*event_bytes == *host_bytes);

  const auto host_events = rig.host->take_events();
  const auto* accepted = find_event<HostClientAccepted>(host_events);
  REQUIRE(accepted != nullptr);
  CHECK(accepted->lobby);
}

TEST_CASE("a client with the capability and an equal mod set also enters the lobby",
          "[net][lobby]") {
  Rig rig;
  ClientConfig cfg = lobby_client_config("Bob");
  cfg.mod_set_sha256 = make_hash(0xB2);
  LockstepClient& c = rig.add_client(cfg);
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  CHECK(c.state() == ClientState::Lobby);
}

TEST_CASE("without the capability a mod mismatch is still a hard reject", "[net][lobby]") {
  Rig rig;
  ClientConfig cfg = legacy_client_config("Bob");
  cfg.mod_set_sha256 = make_hash(0xDD);
  LockstepClient& c = rig.add_client(cfg);
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Rejected; }));
  const auto events = c.take_events();
  const auto* rej = find_event<ClientHandshakeRejected>(events);
  REQUIRE(rej != nullptr);
  CHECK(rej->reason == RejectReason::ModMismatch);
}

TEST_CASE("a client without the capability keeps the old flow even when the host has a manifest",
          "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(legacy_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::LoadingSave; }));
  CHECK(c.mod_manifest() == nullptr);
  CHECK(rig.host->lobby_client_count() == 0);
  REQUIRE(c.notify_save_loaded(make_hash(0xC3), true).has_value());
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Running; }));
}

TEST_CASE("a capability client is rejected when the host has no manifest", "[net][lobby]") {
  Rig rig(lobby_host_config(), /*with_manifest=*/false);
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Rejected; }));
  const auto events = c.take_events();
  const auto* rej = find_event<ClientHandshakeRejected>(events);
  REQUIRE(rej != nullptr);
  CHECK(rej->reason == RejectReason::FailClosed);
}

TEST_CASE("game build and hook set mismatches stay hard rejects for lobby clients",
          "[net][lobby]") {
  const auto rejection = [](ClientConfig cfg) {
    Rig rig;
    LockstepClient& c = rig.add_client(std::move(cfg));
    REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Rejected; }));
    const auto events = c.take_events();
    const auto* rej = find_event<ClientHandshakeRejected>(events);
    REQUIRE(rej != nullptr);
    return rej->reason;
  };
  ClientConfig build = lobby_client_config("Bob");
  build.game_build = 40445;
  CHECK(rejection(build) == RejectReason::BuildMismatch);
  ClientConfig hook = lobby_client_config("Bob");
  hook.hook_set_sha256 = make_hash(0xEE);
  CHECK(rejection(hook) == RejectReason::HookHashMismatch);
}

TEST_CASE("the save hash of a lobby client is not checked at HELLO_REQ", "[net][lobby]") {
  // The joiner may not have the save yet; JOIN_READY still verifies the loaded hash.
  Rig rig;
  ClientConfig cfg = lobby_client_config("Bob");
  cfg.save_sha256 = make_hash(0x77);
  LockstepClient& c = rig.add_client(cfg);
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Lobby; }));
}

TEST_CASE("status messages are delivered to the host and exposed as events", "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  (void)rig.host->take_events();

  ModSyncStatus s = status(SyncState::Downloading, 1, 3);
  s.active_mod = "alpha_1";
  rig.report(c, s);

  const auto events = rig.host->take_events();
  const auto* ev = find_event<HostClientSyncStatus>(events);
  REQUIRE(ev != nullptr);
  CHECK(ev->client_id == c.client_id());
  CHECK(ev->status == s);
  const auto stored = rig.host->lobby_status(c.client_id());
  REQUIRE(stored.has_value());
  CHECK(*stored == s);
}

TEST_CASE("the lobby start is refused until every client is Ready", "[net][lobby]") {
  Rig rig;
  LockstepClient& a = rig.add_client(lobby_client_config("Ann"));
  LockstepClient& b = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return a.mod_manifest() && b.mod_manifest(); }));

  // No status yet: the state of a new lobby client is Checking.
  CHECK_FALSE(rig.host->lobby_ready());
  CHECK_FALSE(rig.host->lobby_start(rig.net.now_ms()).has_value());

  rig.report(a, status(SyncState::Ready));
  CHECK_FALSE(rig.host->lobby_ready());
  CHECK_FALSE(rig.host->lobby_start(rig.net.now_ms()).has_value());

  rig.report(b, status(SyncState::Downloading, 1, 2));
  CHECK_FALSE(rig.host->lobby_start(rig.net.now_ms()).has_value());
  rig.report(b, status(SyncState::Verifying));
  CHECK_FALSE(rig.host->lobby_start(rig.net.now_ms()).has_value());

  ModSyncStatus failed = status(SyncState::Failed);
  failed.issues = {SyncIssue{SyncError::ModhubUnavailable, "alpha_1", 0}};
  rig.report(b, failed);
  CHECK_FALSE(rig.host->lobby_start(rig.net.now_ms()).has_value());

  // A failed client stays connected and may recover.
  CHECK(b.state() == ClientState::Lobby);
  CHECK(rig.host->lobby_client_count() == 2);
  rig.report(b, status(SyncState::Ready));
  CHECK(rig.host->lobby_ready());
  CHECK(rig.host->lobby_start(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] {
    return a.state() == ClientState::LoadingSave && b.state() == ClientState::LoadingSave;
  }));
}

TEST_CASE("after LOBBY_START the clients load, answer JOIN_READY and the session starts",
          "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  rig.report(c, status(SyncState::Ready));
  (void)c.take_events();

  // Loading the save before the host started the lobby is not allowed.
  CHECK_FALSE(c.notify_save_loaded(make_hash(0xC3), true).has_value());

  REQUIRE(rig.host->lobby_start(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::LoadingSave; }));
  CHECK(find_event<ClientLobbyStarted>(c.take_events()) != nullptr);

  REQUIRE(c.notify_save_loaded(make_hash(0xC3), true).has_value());
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Running; }));
  CHECK(rig.host->active_client_count() == 1);
  CHECK(rig.host->lobby_client_count() == 0);

  const auto host_events = rig.host->take_events();
  CHECK(find_event<HostClientReady>(host_events) != nullptr);
}

TEST_CASE("a wrong save hash in JOIN_READY of a lobby client is still refused", "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  rig.report(c, status(SyncState::Ready));
  REQUIRE(rig.host->lobby_start(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::LoadingSave; }));
  REQUIRE(c.notify_save_loaded(make_hash(0x99), true).has_value());
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Disconnected; }));
  CHECK(rig.host->active_client_count() == 0);
}

TEST_CASE("lobby start with no lobby clients is a no-op, and later lobby joins are refused",
          "[net][lobby]") {
  Rig rig;
  CHECK(rig.host->lobby_ready());
  REQUIRE(rig.host->lobby_start(rig.net.now_ms()).has_value());
  LockstepClient& late = rig.add_client(lobby_client_config("Late"));
  REQUIRE(rig.pump_until([&] { return late.state() == ClientState::Rejected; }));
  const auto events = late.take_events();
  const auto* rej = find_event<ClientHandshakeRejected>(events);
  REQUIRE(rej != nullptr);
  CHECK(rej->reason == RejectReason::SessionInProgress);
}

TEST_CASE("MOD_SYNC_STATUS and JOIN_READY out of place are protocol errors", "[net][lobby]") {
  SECTION("JOIN_READY while still in the lobby") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    JoinReady ready;
    ready.world_session_nonce = 1001;
    ready.loaded_save_sha256 = make_hash(0xC3);
    ready.ok = true;
    peer->send(ready);
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
    CHECK(rig.host->lobby_client_count() == 0);
  }
  SECTION("an undecodable status payload") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    peer->send_raw(MsgType::ModSyncStatus, Bytes{0xFF, 0x01});
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
    CHECK(rig.host->lobby_client_count() == 0);
  }
  SECTION("a status with an unknown state value") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    auto bytes = encode_status(status(SyncState::Ready));
    REQUIRE(bytes.has_value());
    (*bytes)[0] = 0x7F;
    peer->send_raw(MsgType::ModSyncStatus, *bytes);
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
  }
  SECTION("a status from a peer that is not in the lobby") {
    Rig rig;
    auto [c, h] = rig.net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(rig.host->accept_connection(std::move(h), rig.net.now_ms()).has_value());
    RawPeer peer(std::move(c));
    HelloReq hello = raw_lobby_hello();
    hello.mod_set_sha256 = make_hash(0xB2);
    hello.save_sha256 = make_hash(0xC3);
    hello.client_caps = 0;
    peer.send(hello, FrameLimits{}.pre_handshake_max_payload);
    rig.pump_for(40);
    peer.conn.set_phase(Phase::Established);
    REQUIRE(peer.drain().size() == 1);  // HELLO_ACCEPT only: no manifest for a legacy client
    peer.send(ModSyncStatusMsg{status(SyncState::Ready)});
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer.drain()) == DisconnectReason::ProtoError);
  }
  SECTION("a MOD_MANIFEST from a client") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    ModManifestMsg m;
    m.manifest = make_manifest();
    peer->send(m);
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
  }
}

TEST_CASE("a status flood is a protocol error", "[net][lobby]") {
  Rig rig;
  auto peer = raw_lobby_join(rig);
  ModSyncStatusMsg msg;
  msg.status = status(SyncState::Downloading, 1, 100);
  for (int i = 0; i < 400; ++i) {
    peer->send(msg);
  }
  rig.pump_for(100);
  CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
  CHECK(rig.host->lobby_client_count() == 0);
}

TEST_CASE("a steady progress rate below the limit is accepted", "[net][lobby]") {
  Rig rig;
  auto peer = raw_lobby_join(rig);
  ModSyncStatusMsg msg;
  msg.status = status(SyncState::Downloading, 1, 100);
  // 20 Hz for 10 s: the rate of a bridge that reports every 50 ms.
  for (int i = 0; i < 200; ++i) {
    peer->send(msg);
    rig.pump(50);
  }
  CHECK(rig.host->lobby_client_count() == 1);
}

TEST_CASE("the client rejects bad lobby messages from the host", "[net][lobby]") {
  const auto fake_host = [](Rig& rig, ClientConfig cfg) {
    auto [c, h] = rig.net.create_link(LinkConfig{.one_way_latency_ms = 5});
    auto raw = std::make_unique<RawPeer>(std::move(h));
    rig.clients.push_back(std::make_unique<LockstepClient>(std::move(c), std::move(cfg)));
    REQUIRE(rig.clients.back()->start(rig.net.now_ms()).has_value());
    rig.pump_for(30);
    (void)raw->drain();  // HELLO_REQ
    raw->conn.set_phase(Phase::Established);
    HelloAccept accept;
    accept.client_id = 1;
    accept.assigned_company_id = 1;
    accept.world_session_nonce = 1001;
    accept.save_sha256 = make_hash(0xC3);
    raw->send(accept, FrameLimits{}.pre_handshake_max_payload);
    rig.pump_for(30);
    return raw;
  };

  SECTION("a manifest that does not decode") {
    Rig rig;
    auto raw = fake_host(rig, lobby_client_config("Bob"));
    raw->send_raw(MsgType::ModManifest, Bytes{1, 2, 3});
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Disconnected);
    const auto events = rig.clients.back()->take_events();
    const auto* d = find_event<ClientDisconnected>(events);
    REQUIRE(d != nullptr);
    CHECK(d->reason == DisconnectReason::ProtoError);
  }
  SECTION("a second manifest in the lobby replaces the first (D-131)") {
    Rig rig;
    auto raw = fake_host(rig, lobby_client_config("Bob"));
    ModManifestMsg m;
    m.manifest = make_manifest();
    raw->send(m);
    rig.pump_for(40);
    REQUIRE(rig.clients.back()->mod_manifest() != nullptr);
    (void)rig.clients.back()->take_events();
    raw->send(m);
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Lobby);
    const auto events = rig.clients.back()->take_events();
    const auto* again = find_event<ClientModManifest>(events);
    REQUIRE(again != nullptr);
    CHECK(again->replaced);
  }
  SECTION("a manifest after LOBBY_START") {
    Rig rig;
    auto raw = fake_host(rig, lobby_client_config("Bob"));
    ModManifestMsg m;
    m.manifest = make_manifest();
    raw->send(m);
    rig.pump_for(40);
    raw->send(LobbyStart{});
    rig.pump_for(40);
    REQUIRE(rig.clients.back()->state() == ClientState::LoadingSave);
    raw->send(m);
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Disconnected);
  }
  SECTION("LOBBY_START before the manifest") {
    Rig rig;
    auto raw = fake_host(rig, lobby_client_config("Bob"));
    raw->send(LobbyStart{});
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Disconnected);
  }
  SECTION("a manifest sent to a client without the capability") {
    Rig rig;
    auto raw = fake_host(rig, legacy_client_config("Bob"));
    ModManifestMsg m;
    m.manifest = make_manifest();
    raw->send(m);
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Disconnected);
  }
}

TEST_CASE("the client API refuses a status outside the lobby", "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  // Before the manifest arrived.
  CHECK_FALSE(c.send_mod_status(status(SyncState::Checking)).has_value());

  LockstepClient& old = rig.add_client(legacy_client_config("Old"));
  REQUIRE(rig.pump_until([&] { return old.state() == ClientState::LoadingSave; }));
  CHECK_FALSE(old.send_mod_status(status(SyncState::Ready)).has_value());
}

TEST_CASE("a lobby that lasts ten minutes survives on heartbeats alone", "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  rig.pump_for(10 * 60 * 1000, 100);
  CHECK(c.state() == ClientState::Lobby);
  CHECK(rig.host->lobby_client_count() == 1);
  CHECK(c.heartbeat_pongs_received() > 0);
  CHECK(rig.host->heartbeat_pongs_received() > 0);
}

TEST_CASE("a lobby client that goes silent times out", "[net][lobby]") {
  HostConfig cfg = lobby_host_config();
  cfg.lobby_idle_timeout_ms = 20000;
  Rig rig(cfg);
  auto peer = raw_lobby_join(rig);
  (void)rig.host->take_events();
  // The raw peer never answers a ping and never speaks again.
  rig.pump_for(19000, 100);
  CHECK(rig.host->lobby_client_count() == 1);
  rig.pump_for(2000, 100);
  CHECK(rig.host->lobby_client_count() == 0);
  const auto events = rig.host->take_events();
  const auto* gone = find_event<HostClientDisconnected>(events);
  REQUIRE(gone != nullptr);
  CHECK(gone->reason == DisconnectReason::Timeout);
}

TEST_CASE("status messages alone keep a lobby client alive", "[net][lobby]") {
  HostConfig cfg = lobby_host_config();
  cfg.lobby_idle_timeout_ms = 20000;
  Rig rig(cfg);
  auto peer = raw_lobby_join(rig);
  ModSyncStatusMsg msg;
  msg.status = status(SyncState::Downloading, 1, 100);
  for (int i = 0; i < 15; ++i) {  // 5 minutes, one status every 20 s, never a pong
    peer->send(msg);
    rig.pump_for(20000 - 100, 100);
  }
  CHECK(rig.host->lobby_client_count() == 1);
}

TEST_CASE("a client times out when the host goes silent in the lobby", "[net][lobby]") {
  ClientConfig cfg = lobby_client_config("Bob");
  cfg.lobby_idle_timeout_ms = 20000;
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
  RawPeer fake_host(std::move(h_stream));
  LockstepClient client(std::move(c_stream), cfg);
  REQUIRE(client.start(net.now_ms()).has_value());
  net.advance_by(20);
  client.poll(net.now_ms());
  (void)fake_host.drain();
  fake_host.conn.set_phase(Phase::Established);
  HelloAccept accept;
  accept.client_id = 1;
  accept.assigned_company_id = 1;
  accept.world_session_nonce = 1001;
  accept.save_sha256 = make_hash(0xC3);
  fake_host.send(accept, FrameLimits{}.pre_handshake_max_payload);
  ModManifestMsg m;
  m.manifest = make_manifest();
  fake_host.send(m);
  for (int i = 0; i < 10; ++i) {
    net.advance_by(10);
    client.poll(net.now_ms());
  }
  REQUIRE(client.state() == ClientState::Lobby);
  for (TimeMs t = 0; t < 19000; t += 100) {
    net.advance_by(100);
    client.poll(net.now_ms());
  }
  CHECK(client.state() == ClientState::Lobby);
  for (TimeMs t = 0; t < 2000; t += 100) {
    net.advance_by(100);
    client.poll(net.now_ms());
  }
  CHECK(client.state() == ClientState::Disconnected);
}

TEST_CASE("a lobby client disconnecting leaves no trace in the session", "[net][lobby]") {
  Rig rig;
  LockstepClient& a = rig.add_client(lobby_client_config("Ann"));
  LockstepClient& b = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return a.mod_manifest() && b.mod_manifest(); }));
  rig.report(a, status(SyncState::Ready));
  rig.report(b, status(SyncState::Failed));
  b.disconnect(DisconnectReason::Normal, "left");
  rig.pump_for(100);
  CHECK(rig.host->lobby_client_count() == 1);
  CHECK(rig.host->lobby_ready());  // the remaining client is Ready
  CHECK(rig.host->lobby_start(rig.net.now_ms()).has_value());
  CHECK(rig.pump_until([&] { return a.state() == ClientState::LoadingSave; }));
}

TEST_CASE("the host shutting down ends the lobby with a reason", "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  rig.host->shutdown("host left", rig.net.now_ms());
  REQUIRE(rig.pump_until([&] { return c.state() == ClientState::Disconnected; }));
  const auto events = c.take_events();
  const auto* d = find_event<ClientDisconnected>(events);
  REQUIRE(d != nullptr);
  CHECK(d->reason == DisconnectReason::HostShutdown);
}

TEST_CASE("an oversized manifest cannot be set on the host", "[net][lobby]") {
  LockstepHost host(lobby_host_config());
  ModSyncManifest big = make_manifest();
  big.mods.clear();
  for (std::size_t i = 0; i < kMaxManifestMods + 1; ++i) {
    big.mods.push_back(SyncMod{.id = "m" + std::to_string(1000 + i),
                               .kind = ModKind::ModHub,
                               .modhub_mod_id = i + 1,
                               .content_hash = make_hash(1)});
  }
  CHECK_FALSE(host.set_mod_manifest(big).has_value());
  ModSyncManifest unsorted = make_manifest();
  unsorted.dlcs = {SyncDlc{"b", 1}, SyncDlc{"a", 1}};
  CHECK_FALSE(host.set_mod_manifest(unsorted).has_value());
}

namespace {

// A snapshot source that is just enough for the host to start streaming to its peers.
class TinyReader final : public ISaveReader {
 public:
  Result<std::size_t> read(std::span<std::uint8_t> dst) override {
    const std::size_t take = std::min<std::size_t>(dst.size(), left_);
    for (std::size_t i = 0; i < take; ++i) {
      dst[i] = static_cast<std::uint8_t>(i);
    }
    left_ -= take;
    return take;
  }

 private:
  std::size_t left_ = 256;
};

class TinyWriter final : public ISaveWriter {
 public:
  explicit TinyWriter(Hash256 h) : hash_(h) {}
  Result<void> write(std::span<const std::uint8_t>) override { return {}; }
  Result<void> begin_load(const SaveMetadata&, WorldNonce) override { return {}; }
  Result<std::optional<Hash256>> poll_load() override { return std::optional<Hash256>(hash_); }
  void abort() noexcept override {}

 private:
  Hash256 hash_;
};

class TinyProvider final : public ISaveProvider {
 public:
  Result<void> begin_capture(std::uint64_t, Tick tick, WorldNonce) override {
    meta.start_tick = tick;
    meta.uncompressed_bytes = 256;
    Bytes data(256);
    for (std::size_t i = 0; i < data.size(); ++i) {
      data[i] = static_cast<std::uint8_t>(i);
    }
    meta.save_sha256 = sha.compute(data);
    return {};
  }
  Result<std::optional<SaveMetadata>> poll_capture(std::uint64_t) override {
    return std::optional<SaveMetadata>(meta);
  }
  Result<std::unique_ptr<ISaveReader>> open_reader(std::uint64_t) override {
    return std::unique_ptr<ISaveReader>(std::make_unique<TinyReader>());
  }
  Result<std::unique_ptr<ISaveWriter>> begin_receive(std::uint64_t, const SaveMetadata& m,
                                                     WorldNonce) override {
    return std::unique_ptr<ISaveWriter>(std::make_unique<TinyWriter>(m.save_sha256));
  }
  mf3::test::PortableSha256 sha;
  SaveMetadata meta{};
};

}  // namespace

TEST_CASE("a resync takes in only running clients, never a lobby client", "[net][lobby]") {
  TinyProvider provider;
  Rig rig;
  rig.host->set_save_provider(&provider);
  rig.host->set_sha256(&provider.sha);

  LockstepClient& running = rig.add_client(legacy_client_config("Old"));
  running.set_resync_handlers(provider, provider.sha);
  REQUIRE(rig.pump_until([&] { return running.state() == ClientState::LoadingSave; }));
  REQUIRE(running.notify_save_loaded(make_hash(0xC3), true).has_value());
  REQUIRE(rig.pump_until([&] { return running.state() == ClientState::Running; }));

  LockstepClient& lobby = rig.add_client(lobby_client_config("New"));
  lobby.set_resync_handlers(provider, provider.sha);
  REQUIRE(rig.pump_until([&] { return lobby.mod_manifest() != nullptr; }));
  rig.report(lobby, status(SyncState::Failed));
  (void)rig.host->take_events();
  (void)lobby.take_events();

  REQUIRE(rig.host->start_resync(rig.net.now_ms()).has_value());
  rig.pump_for(500);

  std::size_t started_peers = 0;
  for (const auto& ev : rig.host->take_events()) {
    if (const auto* s = std::get_if<HostResyncStarted>(&ev)) {
      started_peers = s->peer_count;
    }
  }
  CHECK(started_peers == 1);
  CHECK(find_event<ClientResyncStarted>(lobby.take_events()) == nullptr);
  CHECK(lobby.state() == ClientState::Lobby);
  CHECK(rig.host->lobby_client_count() == 1);
}

// ---- LOBBY_STATE / LOBBY_READY (docs/PROTOCOL.md §3.1) ----------------------------------------

namespace {

const LobbyPlayer* player_named(const LobbyStateMsg& s, const std::string& name) {
  for (const LobbyPlayer& p : s.players) {
    if (p.player_name == name) {
      return &p;
    }
  }
  return nullptr;
}

std::size_t count_frames(const std::vector<Frame>& frames, MsgType type) {
  std::size_t n = 0;
  for (const Frame& f : frames) {
    n += f.header.msg_type == type ? 1U : 0U;
  }
  return n;
}

}  // namespace

TEST_CASE("a lobby client receives the lobby state right after the manifest", "[net][lobby]") {
  Rig rig;
  rig.host->set_lobby_details({.host_name = "Ann", .save_name = "Lakeside", .host_ready = false});
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  REQUIRE(rig.pump_until([&] { return c.lobby_state() != nullptr; }));

  const LobbyStateMsg& s = *c.lobby_state();
  CHECK(s.save_name == "Lakeside");
  CHECK(s.save_sha256 == make_hash(0xC3));
  REQUIRE(s.players.size() == 2);
  CHECK(s.players[0].client_id == 0);
  CHECK(s.players[0].player_name == "Ann");
  CHECK(s.players[0].status.state == SyncState::Ready);
  CHECK_FALSE(s.players[0].ready);
  CHECK(s.players[1].player_name == "Bob");
  CHECK_FALSE(s.players[1].ready);
  CHECK(c.lobby_state_revision() >= 1);
}

TEST_CASE("ready marks, statuses and the host details reach every lobby client", "[net][lobby]") {
  Rig rig;
  rig.host->set_lobby_details({.host_name = "Ann", .save_name = "Lakeside"});
  LockstepClient& bob = rig.add_client(lobby_client_config("Bob"));
  LockstepClient& cid = rig.add_client(lobby_client_config("Cid"));
  REQUIRE(rig.pump_until([&] { return bob.lobby_state() && cid.lobby_state(); }));

  rig.report(bob, status(SyncState::Downloading, 1, 3));
  REQUIRE(bob.send_lobby_ready(true).has_value());
  rig.host->set_lobby_details({.host_name = "Ann", .save_name = "Lakeside", .host_ready = true});
  rig.pump_for(400);

  CHECK(rig.host->lobby_ready_mark(bob.client_id()) == std::optional<bool>{true});

  for (LockstepClient* c : {&bob, &cid}) {
    REQUIRE(c->lobby_state() != nullptr);
    const LobbyStateMsg& s = *c->lobby_state();
    REQUIRE(s.players.size() == 3);
    CHECK(s.players[0].ready);  // the host
    const LobbyPlayer* b = player_named(s, "Bob");
    REQUIRE(b != nullptr);
    CHECK(b->ready);
    CHECK(b->status.state == SyncState::Downloading);
    CHECK(b->status.completed == 1);
    CHECK(b->status.total == 3);
    const LobbyPlayer* other = player_named(s, "Cid");
    REQUIRE(other != nullptr);
    CHECK_FALSE(other->ready);
  }
}

TEST_CASE("a departing lobby client disappears from the lobby state", "[net][lobby]") {
  Rig rig;
  LockstepClient& bob = rig.add_client(lobby_client_config("Bob"));
  LockstepClient& cid = rig.add_client(lobby_client_config("Cid"));
  REQUIRE(rig.pump_until([&] {
    return bob.lobby_state() && cid.lobby_state() && cid.lobby_state()->players.size() == 3;
  }));
  bob.disconnect();
  rig.pump_for(400);
  REQUIRE(cid.lobby_state() != nullptr);
  CHECK(cid.lobby_state()->players.size() == 2);
  CHECK(player_named(*cid.lobby_state(), "Bob") == nullptr);
}

TEST_CASE("lobby state broadcasts are throttled and only sent on change", "[net][lobby]") {
  Rig rig;
  auto peer = raw_lobby_join(rig);
  rig.pump_for(400);
  (void)peer->drain();

  // Nothing changes: no further LOBBY_STATE, only heartbeats.
  rig.pump_for(1000);
  CHECK(count_frames(peer->drain(), MsgType::LobbyState) == 0);

  // A burst of status changes within 200 ms yields at most two broadcasts.
  for (std::uint32_t i = 1; i <= 8; ++i) {
    peer->send(ModSyncStatusMsg{status(SyncState::Downloading, i, 10)});
    rig.pump(20);
  }
  rig.pump_for(400);
  const auto frames = peer->drain();
  const std::size_t n = count_frames(frames, MsgType::LobbyState);
  CHECK(n >= 1);
  CHECK(n <= 2);
  // The last one carries the newest status.
  std::optional<LobbyStateMsg> last;
  for (const Frame& f : frames) {
    if (f.header.msg_type == MsgType::LobbyState) {
      const auto s = LobbyStateMsg::decode(f.payload);
      REQUIRE(s.has_value());
      last = *s;
    }
  }
  REQUIRE(last.has_value());
  const LobbyPlayer* raw = player_named(*last, "Raw");
  REQUIRE(raw != nullptr);
  CHECK(raw->status.completed == 8);
}

TEST_CASE("LOBBY_READY and LOBBY_STATE out of place are protocol errors", "[net][lobby]") {
  SECTION("LOBBY_READY from a peer that is not in the lobby") {
    Rig rig;
    auto [c, h] = rig.net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(rig.host->accept_connection(std::move(h), rig.net.now_ms()).has_value());
    RawPeer peer(std::move(c));
    HelloReq hello = raw_lobby_hello();
    hello.mod_set_sha256 = make_hash(0xB2);
    hello.save_sha256 = make_hash(0xC3);
    hello.client_caps = 0;
    peer.send(hello, FrameLimits{}.pre_handshake_max_payload);
    rig.pump_for(40);
    peer.conn.set_phase(Phase::Established);
    (void)peer.drain();
    peer.send(LobbyReady{.ready = true});
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer.drain()) == DisconnectReason::ProtoError);
  }
  SECTION("an undecodable LOBBY_READY") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    peer->send_raw(MsgType::LobbyReady, Bytes{7});
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
    CHECK(rig.host->lobby_client_count() == 0);
  }
  SECTION("a LOBBY_STATE from a client") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    peer->send(LobbyStateMsg{});
    rig.pump_for(40);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
  }
  SECTION("a flood of ready toggles") {
    Rig rig;
    auto peer = raw_lobby_join(rig);
    for (int i = 0; i < 400; ++i) {
      peer->send(LobbyReady{.ready = (i % 2) == 0});
    }
    rig.pump_for(100);
    CHECK(disconnect_reason_in(peer->drain()) == DisconnectReason::ProtoError);
  }
}

TEST_CASE("the client checks where LOBBY_STATE and LOBBY_READY may appear", "[net][lobby]") {
  const auto fake_host = [](Rig& rig) {
    auto [c, h] = rig.net.create_link(LinkConfig{.one_way_latency_ms = 5});
    auto raw = std::make_unique<RawPeer>(std::move(h));
    rig.clients.push_back(
        std::make_unique<LockstepClient>(std::move(c), lobby_client_config("Bob")));
    REQUIRE(rig.clients.back()->start(rig.net.now_ms()).has_value());
    rig.pump_for(30);
    (void)raw->drain();
    raw->conn.set_phase(Phase::Established);
    HelloAccept accept;
    accept.client_id = 1;
    accept.assigned_company_id = 1;
    accept.world_session_nonce = 1001;
    accept.save_sha256 = make_hash(0xC3);
    raw->send(accept, FrameLimits{}.pre_handshake_max_payload);
    rig.pump_for(30);
    return raw;
  };

  SECTION("LOBBY_STATE before the manifest") {
    Rig rig;
    auto raw = fake_host(rig);
    raw->send(LobbyStateMsg{});
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Disconnected);
  }
  SECTION("LOBBY_READY from the host") {
    Rig rig;
    auto raw = fake_host(rig);
    ModManifestMsg m;
    m.manifest = make_manifest();
    raw->send(m);
    rig.pump_for(40);
    REQUIRE(rig.clients.back()->state() == ClientState::Lobby);
    raw->send(LobbyReady{.ready = true});
    rig.pump_for(40);
    CHECK(rig.clients.back()->state() == ClientState::Disconnected);
  }
  SECTION("a valid LOBBY_STATE after the manifest is taken") {
    Rig rig;
    auto raw = fake_host(rig);
    ModManifestMsg m;
    m.manifest = make_manifest();
    raw->send(m);
    LobbyStateMsg s;
    s.save_name = "Lakeside";
    raw->send(s);
    rig.pump_for(40);
    REQUIRE(rig.clients.back()->lobby_state() != nullptr);
    CHECK(rig.clients.back()->lobby_state()->save_name == "Lakeside");
  }
}

TEST_CASE("the client API refuses a ready mark outside the lobby", "[net][lobby]") {
  Rig rig;
  LockstepClient& c = rig.add_client(lobby_client_config("Bob"));
  CHECK_FALSE(c.send_lobby_ready(true).has_value());
  REQUIRE(rig.pump_until([&] { return c.mod_manifest() != nullptr; }));
  CHECK(c.send_lobby_ready(true).has_value());
}
