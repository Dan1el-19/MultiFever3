// End-to-end in-memory multi-peer lockstep loop tests:
// - Handshake validation (proto_ver, game_build, bridge_sha256, mod_set_sha256, save_sha256)
// - Two-peer lockstep with opaque command payloads, input delay, acks and simulated latency
// - Pause and speed control (including building commands while paused)
// - Periodic state checksum and desync detection
// - Hot-join with chunked save transfer, graceful disconnect and heartbeat timeout
// - Host pacing throttled by a slow client

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <vector>

#include "mf3/net/codec.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"

using namespace mf3::net;

namespace {

Hash256 make_hash(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 13U + i);
  }
  return h;
}

// Deterministic toy simulation used by host and clients in memory.
// Mirrors TF3's spike observation: when paused, lockstep ticks and build
// commands still execute, while `sim_steps` (like updateCount) stays frozen.
struct FakeWorld {
  std::uint64_t sim_steps = 0;
  std::uint64_t pause_ticks = 0;
  std::uint64_t balance = 100000;
  std::uint64_t entity_count = 10;
  std::uint64_t cmd_digest = 14695981039346656037ULL;

  struct AppliedRecord {
    Tick tick = 0;
    ClientId client_id = 0;
    std::uint64_t seq = 0;
    std::uint16_t tag = 0;
    Bytes payload;

    friend bool operator==(const AppliedRecord&, const AppliedRecord&) = default;
  };
  std::vector<AppliedRecord> applied;

  void apply_bundle(const TickBundle& bundle) {
    for (const ScheduledCommand& sc : bundle.cmds) {
      applied.push_back(AppliedRecord{
          .tick = bundle.target_tick,
          .client_id = sc.client_id,
          .seq = sc.client_seq,
          .tag = sc.command.cmd_type_tag,
          .payload = sc.command.payload,
      });

      // Interpret only our test-opaque payload bytes:
      // byte[0] == 1 -> build (-500 balance, +1 entity)
      // byte[0] == 2 -> demolish (+100 balance, -1 entity if > 0)
      if (!sc.command.payload.empty()) {
        if (sc.command.payload[0] == 1) {
          balance -= 500;
          ++entity_count;
        } else if (sc.command.payload[0] == 2 && entity_count > 0) {
          balance += 100;
          --entity_count;
        }
      }
      for (const std::uint8_t b : sc.command.payload) {
        cmd_digest ^= b;
        cmd_digest *= 1099511628211ULL;
      }
    }

    if (bundle.paused || bundle.sim_speed == 0) {
      ++pause_ticks;
    } else {
      sim_steps += bundle.sim_speed;
      balance += static_cast<std::uint64_t>(bundle.sim_speed) * 10;
    }
  }

  [[nodiscard]] std::vector<ChecksumComponent> checksum_components() const {
    return {
        {.component_id = 1, .value = sim_steps},
        {.component_id = 2, .value = balance},
        {.component_id = 3, .value = entity_count},
        {.component_id = 4, .value = cmd_digest},
    };
  }

  friend bool operator==(const FakeWorld& a, const FakeWorld& b) = default;
};

HostConfig make_default_host_config() {
  HostConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.bridge_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.world_session_nonce = 1001;
  cfg.lua_seed = 0x4D463321ULL;
  cfg.start_tick = 0;
  cfg.input_delay_ticks = 2;
  cfg.max_lead_ticks = 6;
  cfg.checksum_interval_ticks = 10;
  cfg.tick_rate_hz = 5;
  cfg.initial_sim_speed = 1;
  cfg.initial_paused = false;
  return cfg;
}

ClientConfig make_matching_client_config(std::string name, bool has_local_save = true) {
  ClientConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.bridge_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  if (has_local_save) {
    cfg.local_save_sha256 = make_hash(0xC3);
  }
  cfg.player_name = std::move(name);
  return cfg;
}

OpaqueCommand make_build_cmd(std::uint8_t variant) {
  return OpaqueCommand{.cmd_type_tag = 12, .payload = {1, variant, 0x10, 0x20}};
}

OpaqueCommand make_demolish_cmd(std::uint8_t variant) {
  return OpaqueCommand{.cmd_type_tag = 19, .payload = {2, variant}};
}

void pump(InMemoryNetwork& net, LockstepHost& host, std::vector<LockstepClient*>& clients,
          TimeMs step_ms = 10) {
  net.advance_by(step_ms);
  host.poll(net.now_ms());
  for (LockstepClient* c : clients) {
    c->poll(net.now_ms());
  }
}

void complete_local_save_handshake(InMemoryNetwork& net, LockstepHost& host, LockstepClient& client,
                                   const Hash256& save_hash) {
  std::vector<LockstepClient*> cs = {&client};
  for (int i = 0; i < 10 && client.state() != ClientState::LoadingSave; ++i) {
    pump(net, host, cs, 10);
  }
  REQUIRE(client.state() == ClientState::LoadingSave);
  REQUIRE(client.notify_save_loaded(save_hash, true).has_value());

  for (int i = 0; i < 10 && client.state() != ClientState::Running; ++i) {
    pump(net, host, cs, 10);
  }
  REQUIRE(client.state() == ClientState::Running);
}

}  // namespace

TEST_CASE("handshake rejects version, build, bridge hash, mod set, save and fail-closed mismatches",
          "[net][peer_loop]") {
  const auto run_rejection = [](HostConfig hcfg, ClientConfig ccfg) -> RejectReason {
    InMemoryNetwork net;
    auto h_ep = net.create_endpoint();
    auto c_ep = net.create_endpoint();
    LockstepHost host(*h_ep, hcfg);
    LockstepClient client(*c_ep, ccfg);

    const PeerId host_peer = net.connect(*c_ep, *h_ep, LinkConfig{.one_way_latency_ms = 5}).first;
    REQUIRE(client.connect(host_peer, net.now_ms()).has_value());

    std::vector<LockstepClient*> cs = {&client};
    for (int i = 0; i < 6 && client.state() != ClientState::Rejected; ++i) {
      pump(net, host, cs, 5);
    }
    REQUIRE(client.state() == ClientState::Rejected);
    const auto events = client.take_events();
    for (const auto& ev : events) {
      if (const auto* rej = std::get_if<ClientHandshakeRejected>(&ev)) {
        return rej->reason;
      }
    }
    FAIL("expected ClientHandshakeRejected event");
    return RejectReason::BadHandshake;
  };

  SECTION("game_build mismatch") {
    auto ccfg = make_matching_client_config("Bob");
    ccfg.game_build = 40445;
    REQUIRE(run_rejection(make_default_host_config(), ccfg) == RejectReason::BuildMismatch);
  }

  SECTION("mf3_bridge hash mismatch") {
    auto ccfg = make_matching_client_config("Bob");
    ccfg.bridge_sha256 = make_hash(0xEE);
    REQUIRE(run_rejection(make_default_host_config(), ccfg) == RejectReason::BridgeHashMismatch);
  }

  SECTION("mod set hash mismatch") {
    auto ccfg = make_matching_client_config("Bob");
    ccfg.mod_set_sha256 = make_hash(0xDD);
    REQUIRE(run_rejection(make_default_host_config(), ccfg) == RejectReason::ModMismatch);
  }

  SECTION("save hash mismatch when host requires pre-shared save") {
    auto hcfg = make_default_host_config();
    hcfg.require_matching_save = true;
    auto ccfg = make_matching_client_config("Bob");
    ccfg.local_save_sha256 = make_hash(0xFF);
    REQUIRE(run_rejection(hcfg, ccfg) == RejectReason::SaveMismatch);
  }

  SECTION("host fail-closed") {
    auto hcfg = make_default_host_config();
    hcfg.fail_closed = true;
    REQUIRE(run_rejection(hcfg, make_matching_client_config("Bob")) == RejectReason::FailClosed);
  }

  SECTION("foreign protocol version gets ProtoMismatch") {
    InMemoryNetwork net;
    auto h_ep = net.create_endpoint();
    auto raw_ep = net.create_endpoint();
    LockstepHost host(*h_ep, make_default_host_config());

    const PeerId host_peer = net.connect(*raw_ep, *h_ep).first;
    host.poll(net.now_ms());

    const auto foreign_hello = encode_packet(
        HelloReq{
            .game_build = 40444,
            .mf3_version = 0x00010000U,
            .bridge_sha256 = make_hash(0xA1),
            .mod_set_sha256 = make_hash(0xB2),
            .has_local_save = false,
            .save_sha256 = {},
            .player_name = "Future",
        },
        kPreHandshakeMaxPayload, /*proto_ver=*/99);
    REQUIRE(foreign_hello.has_value());
    REQUIRE(raw_ep->send(host_peer, Channel::Control, DeliveryMode::ReliableOrdered, *foreign_hello)
                .has_value());

    host.poll(net.now_ms());
    std::vector<TransportEvent> reply_ev;
    raw_ep->poll(reply_ev);

    bool saw_proto_reject = false;
    for (const auto& ev : reply_ev) {
      if (const auto* msg = std::get_if<MessageReceived>(&ev)) {
        const auto dec = decode_packet(msg->payload, /*enforce_version=*/false);
        REQUIRE(dec.has_value());
        const auto* rej = std::get_if<HelloReject>(&dec->message);
        REQUIRE(rej != nullptr);
        REQUIRE(rej->reason == RejectReason::ProtoMismatch);
        REQUIRE(rej->host_proto_ver == kProtocolVersion);
        saw_proto_reject = true;
      }
    }
    REQUIRE(saw_proto_reject);
  }
}

TEST_CASE("two-peer lockstep loop runs identically over latent in-memory link",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto h_ep = net.create_endpoint();
  auto c_ep = net.create_endpoint();

  const HostConfig hcfg = make_default_host_config();
  LockstepHost host(*h_ep, hcfg);
  LockstepClient client(*c_ep, make_matching_client_config("Bob"));

  const PeerId host_peer = net.connect(*c_ep, *h_ep, LinkConfig{.one_way_latency_ms = 20}).first;
  REQUIRE(client.connect(host_peer, net.now_ms()).has_value());
  complete_local_save_handshake(net, host, client, hcfg.save_sha256);

  FakeWorld host_world;
  FakeWorld client_world;
  std::vector<LockstepClient*> cs = {&client};

  int client_acks_received = 0;
  int checksums_checked = 0;

  for (int step = 0; step < 60; ++step) {
    // Both peers inject opaque commands at different ticks.
    if (step % 5 == 0) {
      const auto scheduled =
          host.submit_local_command(1, make_build_cmd(static_cast<std::uint8_t>(step)));
      REQUIRE(scheduled.has_value());
      REQUIRE(*scheduled == host.next_tick() + hcfg.input_delay_ticks);
    }
    if (step % 7 == 0) {
      const auto seq =
          client.submit_command(1, make_build_cmd(static_cast<std::uint8_t>(step + 100)));
      REQUIRE(seq.has_value());
    }
    if (step % 13 == 0) {
      const auto seq = client.submit_command(1, make_demolish_cmd(static_cast<std::uint8_t>(step)));
      REQUIRE(seq.has_value());
    }

    // Advance virtual network clock and pump both peers.
    for (int sub = 0; sub < 5; ++sub) {
      pump(net, host, cs, 10);
    }

    if (host.can_advance_tick()) {
      const auto bundle = host.advance_tick();
      REQUIRE(bundle.has_value());
      host_world.apply_bundle(*bundle);

      if (bundle->target_tick % hcfg.checksum_interval_ticks == 0) {
        const auto comps = host_world.checksum_components();
        REQUIRE(
            host.record_local_checksum(bundle->target_tick, compute_combined_checksum(comps), comps)
                .has_value());
      }
    }

    for (int sub = 0; sub < 5; ++sub) {
      pump(net, host, cs, 10);
    }

    while (client.can_execute_next_tick()) {
      const auto bundle = client.consume_next_tick();
      REQUIRE(bundle.has_value());
      client_world.apply_bundle(*bundle);

      if (bundle->target_tick % client.checksum_interval_ticks() == 0) {
        const auto comps = client_world.checksum_components();
        REQUIRE(client.submit_checksum(bundle->target_tick, compute_combined_checksum(comps), comps)
                    .has_value());
        ++checksums_checked;
      }
    }

    for (const auto& ev : client.take_events()) {
      if (const auto* ack = std::get_if<ClientCommandAcked>(&ev)) {
        REQUIRE(ack->accepted);
        ++client_acks_received;
      }
    }
  }

  // Drain any remaining in-flight bundles and checksums.
  for (int i = 0; i < 10; ++i) {
    pump(net, host, cs, 10);
    while (client.can_execute_next_tick()) {
      const auto bundle = client.consume_next_tick();
      REQUIRE(bundle.has_value());
      client_world.apply_bundle(*bundle);
      if (bundle->target_tick % client.checksum_interval_ticks() == 0) {
        const auto comps = client_world.checksum_components();
        REQUIRE(client.submit_checksum(bundle->target_tick, compute_combined_checksum(comps), comps)
                    .has_value());
        ++checksums_checked;
      }
    }
  }
  pump(net, host, cs, 50);

  REQUIRE_FALSE(host.desync_detected());
  REQUIRE(client.state() == ClientState::Running);
  REQUIRE(client_acks_received > 0);
  REQUIRE(checksums_checked >= 5);
  REQUIRE(host_world == client_world);
  REQUIRE_FALSE(host_world.applied.empty());
}

TEST_CASE("pause and speed control synchronize on exact ticks and allow building while paused",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto h_ep = net.create_endpoint();
  auto c_ep = net.create_endpoint();

  HostConfig hcfg = make_default_host_config();
  hcfg.sim_control_policy = SimControlPolicy::AnyCanPause;
  LockstepHost host(*h_ep, hcfg);
  LockstepClient client(*c_ep, make_matching_client_config("Bob"));

  const PeerId host_peer = net.connect(*c_ep, *h_ep, LinkConfig{.one_way_latency_ms = 5}).first;
  REQUIRE(client.connect(host_peer, net.now_ms()).has_value());
  complete_local_save_handshake(net, host, client, hcfg.save_sha256);

  FakeWorld host_world;
  FakeWorld client_world;
  std::vector<LockstepClient*> cs = {&client};

  // Client tries to change speed under AnyCanPause -> must be rejected with PermissionDenied.
  const auto speed_req_seq = client.request_speed(4);
  REQUIRE(speed_req_seq.has_value());
  pump(net, host, cs, 10);
  pump(net, host, cs, 10);
  bool saw_denied = false;
  for (const auto& ev : client.take_events()) {
    if (const auto* ack = std::get_if<ClientCommandAcked>(&ev)) {
      if (ack->client_seq == *speed_req_seq) {
        REQUIRE_FALSE(ack->accepted);
        REQUIRE(ack->reject_reason == CmdRejectReason::PermissionDenied);
        saw_denied = true;
      }
    }
  }
  REQUIRE(saw_denied);

  // Host sets speed to 4x (takes effect at tick 0 + input_delay = 2).
  const auto speed_tick = host.set_speed(4);
  REQUIRE(speed_tick.has_value());
  REQUIRE(*speed_tick == 2);

  // Run ticks 0..4 (speed becomes 4 at tick 2).
  for (int t = 0; t < 5; ++t) {
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    host_world.apply_bundle(*b);
    pump(net, host, cs, 10);
    while (client.can_execute_next_tick()) {
      const auto cb = client.consume_next_tick();
      REQUIRE(cb.has_value());
      client_world.apply_bundle(*cb);
    }
    pump(net, host, cs, 10);
  }
  REQUIRE(host.sim_speed() == 4);
  REQUIRE(client.sim_speed() == 4);
  REQUIRE(host_world.sim_steps == 1 + 1 + 4 + 4 + 4);
  REQUIRE(client_world == host_world);

  // Client pauses the game (allowed under AnyCanPause) and builds during pause.
  const auto pause_seq = client.request_pause(true);
  REQUIRE(pause_seq.has_value());
  pump(net, host, cs, 10);
  pump(net, host, cs, 10);

  const std::uint64_t sim_steps_before_pause = host_world.sim_steps;
  const std::uint64_t entities_before_pause = host_world.entity_count;

  REQUIRE(client.submit_command(1, make_build_cmd(7)).has_value());
  pump(net, host, cs, 10);

  for (int t = 0; t < 4; ++t) {
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    REQUIRE(b->paused);
    REQUIRE(b->sim_speed == 4);  // remembered speed preserved while paused
    host_world.apply_bundle(*b);
    pump(net, host, cs, 10);
    while (client.can_execute_next_tick()) {
      const auto cb = client.consume_next_tick();
      REQUIRE(cb.has_value());
      client_world.apply_bundle(*cb);
    }
    pump(net, host, cs, 10);
  }

  // World sim steps stood still during pause, yet the build command executed identically on both.
  REQUIRE(host_world.sim_steps == sim_steps_before_pause);
  REQUIRE(host_world.pause_ticks == 4);
  REQUIRE(host_world.entity_count == entities_before_pause + 1);
  REQUIRE(client_world == host_world);

  // Unpause resumes at remembered 4x speed.
  REQUIRE(host.set_pause(false).has_value());
  for (int t = 0; t < 3; ++t) {
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    host_world.apply_bundle(*b);
    pump(net, host, cs, 10);
    while (client.can_execute_next_tick()) {
      const auto cb = client.consume_next_tick();
      REQUIRE(cb.has_value());
      client_world.apply_bundle(*cb);
    }
    pump(net, host, cs, 10);
  }
  REQUIRE_FALSE(host.paused());
  REQUIRE_FALSE(client.paused());
  REQUIRE(host_world.sim_steps == sim_steps_before_pause + 4);
  REQUIRE(client_world == host_world);
}

TEST_CASE("periodic state checksum detects desync, notifies client and halts lockstep",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto h_ep = net.create_endpoint();
  auto c_ep = net.create_endpoint();

  HostConfig hcfg = make_default_host_config();
  hcfg.checksum_interval_ticks = 5;
  LockstepHost host(*h_ep, hcfg);
  LockstepClient client(*c_ep, make_matching_client_config("Bob"));

  const PeerId host_peer = net.connect(*c_ep, *h_ep, LinkConfig{.one_way_latency_ms = 5}).first;
  REQUIRE(client.connect(host_peer, net.now_ms()).has_value());
  complete_local_save_handshake(net, host, client, hcfg.save_sha256);

  FakeWorld host_world;
  FakeWorld client_world;
  std::vector<LockstepClient*> cs = {&client};

  for (Tick t = 0; t <= 5; ++t) {
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    host_world.apply_bundle(*b);
    if (b->target_tick % hcfg.checksum_interval_ticks == 0) {
      const auto comps = host_world.checksum_components();
      REQUIRE(host.record_local_checksum(b->target_tick, compute_combined_checksum(comps), comps)
                  .has_value());
    }

    pump(net, host, cs, 10);
    const auto cb = client.consume_next_tick();
    REQUIRE(cb.has_value());
    client_world.apply_bundle(*cb);

    // Inject state drift on the client at tick 5 (balance off by 1).
    if (cb->target_tick == 5) {
      client_world.balance -= 1;
    }
    if (cb->target_tick % client.checksum_interval_ticks() == 0) {
      const auto comps = client_world.checksum_components();
      REQUIRE(client.submit_checksum(cb->target_tick, compute_combined_checksum(comps), comps)
                  .has_value());
    }
    pump(net, host, cs, 10);
  }
  pump(net, host, cs, 10);

  REQUIRE(host.desync_detected());
  REQUIRE_FALSE(host.can_advance_tick());
  REQUIRE(client.state() == ClientState::Desynced);

  bool host_reported = false;
  for (const auto& ev : host.take_events()) {
    if (const auto* d = std::get_if<HostDesyncDetected>(&ev)) {
      REQUIRE(d->tick == 5);
      REQUIRE(d->client_id == client.client_id());
      REQUIRE(d->component_id == 2);  // balance component
      REQUIRE(d->host_value == host_world.balance);
      REQUIRE(d->client_value == client_world.balance);
      host_reported = true;
    }
  }
  REQUIRE(host_reported);

  bool client_notified = false;
  for (const auto& ev : client.take_events()) {
    if (const auto* d = std::get_if<ClientDesyncNoticed>(&ev)) {
      REQUIRE(d->tick == 5);
      REQUIRE(d->component_id == 2);
      client_notified = true;
    }
  }
  REQUIRE(client_notified);
}

TEST_CASE("hot-join with chunked save transfer, peer join/leave and timeout disconnect",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto h_ep = net.create_endpoint();
  auto a_ep = net.create_endpoint();
  auto b_ep = net.create_endpoint();

  HostConfig hcfg = make_default_host_config();
  hcfg.heartbeat_interval_ms = 500;
  hcfg.idle_timeout_ms = 2000;
  LockstepHost host(*h_ep, hcfg);

  // Client A joins with matching local save and runs 5 ticks.
  LockstepClient client_a(*a_ep, make_matching_client_config("Alice", /*has_local_save=*/true));
  const PeerId peer_h_a = net.connect(*a_ep, *h_ep, LinkConfig{.one_way_latency_ms = 5}).first;
  REQUIRE(client_a.connect(peer_h_a, net.now_ms()).has_value());
  complete_local_save_handshake(net, host, client_a, hcfg.save_sha256);

  std::vector<LockstepClient*> cs_a = {&client_a};
  for (int t = 0; t < 5; ++t) {
    REQUIRE(host.advance_tick().has_value());
    pump(net, host, cs_a, 10);
    REQUIRE(client_a.consume_next_tick().has_value());
    pump(net, host, cs_a, 10);
  }
  (void)host.take_events();
  (void)client_a.take_events();

  // Client B hot-joins WITHOUT a local save -> chunked save transfer over Channel::Bulk.
  LockstepClient client_b(*b_ep, make_matching_client_config("Bob", /*has_local_save=*/false));
  const PeerId peer_h_b = net.connect(*b_ep, *h_ep, LinkConfig{.one_way_latency_ms = 5}).first;
  REQUIRE(client_b.connect(peer_h_b, net.now_ms()).has_value());

  std::vector<LockstepClient*> cs_both = {&client_a, &client_b};
  for (int i = 0; i < 6 && client_b.state() != ClientState::AwaitingSaveTransfer; ++i) {
    pump(net, host, cs_both, 10);
  }
  REQUIRE(client_b.state() == ClientState::AwaitingSaveTransfer);
  REQUIRE(client_b.peers().size() == 1);
  REQUIRE(client_b.peers()[0].player_name == "Alice");

  // Host streams a 100-byte fake save in 32-byte chunks (4 chunks).
  Bytes fake_save(100);
  for (std::size_t i = 0; i < fake_save.size(); ++i) {
    fake_save[i] = static_cast<std::uint8_t>(i * 3U + 1U);
  }
  REQUIRE(host.send_save_data(client_b.client_id(), fake_save, hcfg.save_sha256, /*chunk_size=*/32)
              .has_value());

  for (int i = 0; i < 6 && client_b.state() != ClientState::LoadingSave; ++i) {
    pump(net, host, cs_both, 10);
  }
  REQUIRE(client_b.state() == ClientState::LoadingSave);

  bool got_save = false;
  for (const auto& ev : client_b.take_events()) {
    if (const auto* s = std::get_if<ClientSaveTransferComplete>(&ev)) {
      REQUIRE(s->data == fake_save);
      REQUIRE(s->expected_save_sha256 == hcfg.save_sha256);
      got_save = true;
    }
  }
  REQUIRE(got_save);

  REQUIRE(client_b.notify_save_loaded(hcfg.save_sha256, true).has_value());
  for (int i = 0; i < 6 && client_b.state() != ClientState::Running; ++i) {
    pump(net, host, cs_both, 10);
  }
  REQUIRE(client_b.state() == ClientState::Running);
  REQUIRE(client_b.next_tick() == 5);
  REQUIRE(host.active_client_count() == 2);

  // Alice receives PeerJoined for Bob.
  bool alice_saw_bob_join = false;
  for (const auto& ev : client_a.take_events()) {
    if (const auto* j = std::get_if<ClientPeerJoined>(&ev)) {
      REQUIRE(j->peer.player_name == "Bob");
      REQUIRE(j->join_tick == 5);
      alice_saw_bob_join = true;
    }
  }
  REQUIRE(alice_saw_bob_join);

  // Bob disconnects gracefully -> Alice receives PeerLeft and host continues unblocked.
  client_b.disconnect(DisconnectReason::Normal, "leaving");
  pump(net, host, cs_both, 10);
  pump(net, host, cs_both, 10);
  REQUIRE(host.active_client_count() == 1);

  bool alice_saw_bob_leave = false;
  for (const auto& ev : client_a.take_events()) {
    if (const auto* l = std::get_if<ClientPeerLeft>(&ev)) {
      REQUIRE(l->client_id == client_b.client_id());
      REQUIRE(l->reason == DisconnectReason::Normal);
      alice_saw_bob_leave = true;
    }
  }
  REQUIRE(alice_saw_bob_leave);

  // Alice stops polling (simulates dead network / frozen client) -> host times Alice out.
  (void)host.take_events();
  for (int i = 0; i < 5; ++i) {
    net.advance_by(500);
    host.poll(net.now_ms());
  }
  REQUIRE(host.active_client_count() == 0);
  bool saw_timeout = false;
  for (const auto& ev : host.take_events()) {
    if (const auto* d = std::get_if<HostClientDisconnected>(&ev)) {
      REQUIRE(d->client_id == client_a.client_id());
      REQUIRE(d->reason == DisconnectReason::Timeout);
      saw_timeout = true;
    }
  }
  REQUIRE(saw_timeout);
}

TEST_CASE("slow client throttles host at max_lead_ticks and unblocks after catching up",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto h_ep = net.create_endpoint();
  auto c_ep = net.create_endpoint();

  HostConfig hcfg = make_default_host_config();
  hcfg.max_lead_ticks = 4;
  LockstepHost host(*h_ep, hcfg);
  LockstepClient client(*c_ep, make_matching_client_config("SlowBob"));

  const PeerId host_peer = net.connect(*c_ep, *h_ep, LinkConfig{.one_way_latency_ms = 0}).first;
  REQUIRE(client.connect(host_peer, net.now_ms()).has_value());
  complete_local_save_handshake(net, host, client, hcfg.save_sha256);

  int emitted = 0;
  while (host.can_advance_tick()) {
    REQUIRE(host.advance_tick().has_value());
    ++emitted;
    REQUIRE(emitted <= 4);
  }
  REQUIRE(emitted == 4);
  REQUIRE_FALSE(host.can_advance_tick());

  // Client receives bundles and consumes one tick -> sends TickAck -> host can advance again.
  client.poll(net.now_ms());
  REQUIRE(client.consume_next_tick().has_value());
  host.poll(net.now_ms());
  REQUIRE(host.can_advance_tick());
}
