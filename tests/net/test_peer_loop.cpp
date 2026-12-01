// End-to-end in-memory multi-peer lockstep tests over mf3::core::ITransport:
// - Handshake validation (proto_ver, game_build, hook_set_sha256, mod_set_sha256, save_sha256)
// - AwaitingHello slot cap and graceful HelloReject drain
// - notify_save_loaded(false) closing transport + emitting ClientDisconnected
// - Loading phase timeout longer than running idle timeout
// - Two-peer lockstep with latency, large (>16 KiB) configurable opaque command payload,
//   acks, client_seq advancing only after validation, pause/speed SimControlReq
// - Desync detection via core::DesyncDetector + DesyncNotice vs in-flight TickBundle race
// - Graceful disconnect, heartbeat timeout and HostPacer throttling

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"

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
    CmdKind kind = CmdKind::Invalid;
    Bytes payload;

    friend bool operator==(const AppliedRecord&, const AppliedRecord&) = default;
  };
  std::vector<AppliedRecord> applied;

  void apply_bundle(const TickBundle& bundle) {
    for (const BundleCmd& bc : bundle.cmds) {
      applied.push_back(AppliedRecord{
          .tick = bundle.target_tick,
          .client_id = bc.client_id,
          .seq = bc.client_seq,
          .kind = bc.cmd_kind,
          .payload = bc.cmd_data,
      });

      if (!bc.cmd_data.empty()) {
        if (bc.cmd_data[0] == 1) {
          balance -= 500;
          ++entity_count;
        } else if (bc.cmd_data[0] == 2 && entity_count > 0) {
          balance += 100;
          --entity_count;
        }
      }
      for (const std::uint8_t b : bc.cmd_data) {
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

  [[nodiscard]] std::vector<SumEntry> state_sums() const {
    return {
        {.sum_id = 1, .value = sim_steps},
        {.sum_id = 2, .value = balance},
        {.sum_id = 3, .value = entity_count},
        {.sum_id = 4, .value = cmd_digest},
    };
  }

  friend bool operator==(const FakeWorld&, const FakeWorld&) = default;
};

HostConfig default_host_config() {
  HostConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.world_session_nonce = 1001;
  cfg.lua_seed = 0x4D463321ULL;
  cfg.start_tick = 0;
  cfg.input_delay_ticks = 2;
  cfg.max_lead_ticks = 6;
  cfg.state_sum_interval_ticks = 10;
  cfg.tick_rate_hz = 5;
  return cfg;
}

ClientConfig matching_client_config(std::string name) {
  ClientConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.player_name = std::move(name);
  return cfg;
}

OpaqueCommand make_build_cmd(std::uint8_t variant) {
  return OpaqueCommand{
      .cmd_kind = CmdKind::NativeCmd,
      .payload = {1, variant, 0x10, 0x20},
      .bbox = std::nullopt,
  };
}

OpaqueCommand make_demolish_cmd(std::uint8_t variant) {
  return OpaqueCommand{
      .cmd_kind = CmdKind::ApiCmd,
      .payload = {2, variant},
      .bbox = std::nullopt,
  };
}

void pump(InMemoryNetwork& net, LockstepHost& host, std::vector<LockstepClient*>& clients,
          TimeMs step_ms = 10) {
  net.advance_by(step_ms);
  host.poll(net.now_ms());
  for (LockstepClient* c : clients) {
    c->poll(net.now_ms());
  }
}

void complete_handshake(InMemoryNetwork& net, LockstepHost& host, LockstepClient& client,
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

TEST_CASE("handshake validates build, hook set, mod set, save hash, fail-closed and proto version",
          "[net][peer_loop]") {
  const auto run_rejection = [](HostConfig hcfg, ClientConfig ccfg) -> RejectReason {
    InMemoryNetwork net;
    auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    LockstepHost host(hcfg);
    LockstepClient client(std::move(c_stream), ccfg);

    REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
    REQUIRE(client.start(net.now_ms()).has_value());

    std::vector<LockstepClient*> cs = {&client};
    for (int i = 0; i < 10 && client.state() != ClientState::Rejected; ++i) {
      pump(net, host, cs, 5);
    }
    REQUIRE(client.state() == ClientState::Rejected);
    for (const auto& ev : client.take_events()) {
      if (const auto* rej = std::get_if<ClientHandshakeRejected>(&ev)) {
        return rej->reason;
      }
    }
    FAIL("expected ClientHandshakeRejected");
    return RejectReason::BadHandshake;
  };

  SECTION("game_build mismatch") {
    auto ccfg = matching_client_config("Bob");
    ccfg.game_build = 40445;
    REQUIRE(run_rejection(default_host_config(), ccfg) == RejectReason::BuildMismatch);
  }
  SECTION("hook_set_sha256 mismatch") {
    auto ccfg = matching_client_config("Bob");
    ccfg.hook_set_sha256 = make_hash(0xEE);
    REQUIRE(run_rejection(default_host_config(), ccfg) == RejectReason::HookHashMismatch);
  }
  SECTION("mod_set_sha256 mismatch") {
    auto ccfg = matching_client_config("Bob");
    ccfg.mod_set_sha256 = make_hash(0xDD);
    REQUIRE(run_rejection(default_host_config(), ccfg) == RejectReason::ModMismatch);
  }
  SECTION("save_sha256 mismatch") {
    auto ccfg = matching_client_config("Bob");
    ccfg.save_sha256 = make_hash(0xFF);
    REQUIRE(run_rejection(default_host_config(), ccfg) == RejectReason::SaveMismatch);
  }
  SECTION("host fail-closed") {
    auto hcfg = default_host_config();
    hcfg.fail_closed = true;
    REQUIRE(run_rejection(hcfg, matching_client_config("Bob")) == RejectReason::FailClosed);
  }
  SECTION("foreign protocol version receives HelloReject(ProtoMismatch)") {
    InMemoryNetwork net;
    auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    LockstepHost host(default_host_config());
    REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());

    FramedConnection raw(std::move(c_stream));
    HelloReq foreign;
    foreign.game_build = 40444;
    foreign.player_name = "Future";
    REQUIRE(
        raw.send_message(Priority::Control, foreign, FrameLimits{}.pre_handshake_max_payload, 99)
            .has_value());
    REQUIRE(raw.flush().has_value());

    net.advance_by(5);
    host.poll(net.now_ms());
    net.advance_by(5);
    (void)raw.pump_incoming();
    const auto fr = raw.poll_frame();
    REQUIRE(fr.has_value());
    REQUIRE(fr->has_value());
    REQUIRE((*fr)->header.msg_type == MsgType::HelloReject);
    REQUIRE((*fr)->header.proto_ver == kProtoVersion);
    const auto rej = HelloReject::decode((*fr)->payload);
    REQUIRE(rej.has_value());
    REQUIRE(rej->reason == RejectReason::ProtoMismatch);
  }
}

TEST_CASE("host caps AwaitingHello slots against connection floods", "[net][peer_loop]") {
  InMemoryNetwork net;
  HostConfig hcfg = default_host_config();
  hcfg.max_pending_handshakes = 2;
  LockstepHost host(hcfg);

  auto [c1, h1] = net.create_link();
  auto [c2, h2] = net.create_link();
  auto [c3, h3] = net.create_link();
  REQUIRE(host.accept_connection(std::move(h1), net.now_ms()).has_value());
  REQUIRE(host.accept_connection(std::move(h2), net.now_ms()).has_value());
  REQUIRE(host.pending_handshake_count() == 2);

  // Third unauthenticated connection must be rejected immediately and closed.
  const auto res = host.accept_connection(std::move(h3), net.now_ms());
  REQUIRE_FALSE(res.has_value());
  REQUIRE(res.error() == Errc::TooLarge);
  std::array<std::uint8_t, 8> buf{};
  REQUIRE(c3->receive(buf).error() == Errc::Closed);

  // Silence timeout clears AwaitingHello slots and re-opens capacity.
  net.advance_by(hcfg.handshake_timeout_ms);
  host.poll(net.now_ms());
  REQUIRE(host.pending_handshake_count() == 0);
}

TEST_CASE("notify_save_loaded(false) flushes JoinReady, closes transport and emits disconnect",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
  const HostConfig hcfg = default_host_config();
  LockstepHost host(hcfg);
  LockstepClient client(std::move(c_stream), matching_client_config("Bob"));

  REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
  REQUIRE(client.start(net.now_ms()).has_value());

  std::vector<LockstepClient*> cs = {&client};
  for (int i = 0; i < 6 && client.state() != ClientState::LoadingSave; ++i) {
    pump(net, host, cs, 5);
  }
  REQUIRE(client.state() == ClientState::LoadingSave);
  (void)client.take_events();
  (void)host.take_events();

  REQUIRE(client.notify_save_loaded(hcfg.save_sha256, false).has_value());
  REQUIRE(client.state() == ClientState::Disconnected);

  bool client_emitted_disconnect = false;
  for (const auto& ev : client.take_events()) {
    if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
      REQUIRE(d->reason == DisconnectReason::ResyncFailed);
      client_emitted_disconnect = true;
    }
  }
  REQUIRE(client_emitted_disconnect);

  // Host receives JoinReady(ok=false), disconnects the client with ResyncFailed,
  // and once peer EOF arrives the client finishes graceful close.
  pump(net, host, cs, 10);
  pump(net, host, cs, 10);
  REQUIRE_FALSE(client.transport_open());
  bool host_emitted_disconnect = false;
  for (const auto& ev : host.take_events()) {
    if (const auto* d = std::get_if<HostClientDisconnected>(&ev)) {
      REQUIRE(d->reason == DisconnectReason::ResyncFailed);
      host_emitted_disconnect = true;
    }
  }
  REQUIRE(host_emitted_disconnect);
}

TEST_CASE("loading phase tolerates long save load beyond running idle timeout",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
  HostConfig hcfg = default_host_config();
  hcfg.idle_timeout_ms = 5000;
  hcfg.loading_timeout_ms = 60000;
  ClientConfig ccfg = matching_client_config("SlowDisk");
  ccfg.idle_timeout_ms = 5000;
  ccfg.loading_timeout_ms = 60000;

  LockstepHost host(hcfg);
  LockstepClient client(std::move(c_stream), ccfg);
  REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
  REQUIRE(client.start(net.now_ms()).has_value());

  std::vector<LockstepClient*> cs = {&client};
  for (int i = 0; i < 6 && client.state() != ClientState::LoadingSave; ++i) {
    pump(net, host, cs, 5);
  }
  REQUIRE(client.state() == ClientState::LoadingSave);

  // Advance 20 seconds (> 5s running idle timeout, < 60s loading timeout).
  for (int i = 0; i < 20; ++i) {
    pump(net, host, cs, 1000);
  }
  REQUIRE(client.state() == ClientState::LoadingSave);

  REQUIRE(client.notify_save_loaded(hcfg.save_sha256, true).has_value());
  for (int i = 0; i < 6 && client.state() != ClientState::Running; ++i) {
    pump(net, host, cs, 5);
  }
  REQUIRE(client.state() == ClientState::Running);
}

TEST_CASE("two-peer lockstep runs identically with latency and >16 KiB configurable payload",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 20});

  HostConfig hcfg = default_host_config();
  hcfg.max_cmd_data_bytes = std::size_t{64} * 1024;  // supports large street proposals > 16 KiB
  ClientConfig ccfg = matching_client_config("Bob");
  ccfg.max_cmd_data_bytes = std::size_t{64} * 1024;

  LockstepHost host(hcfg);
  LockstepClient client(std::move(c_stream), ccfg);
  REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
  REQUIRE(client.start(net.now_ms()).has_value());
  complete_handshake(net, host, client, hcfg.save_sha256);

  FakeWorld host_world;
  FakeWorld client_world;
  std::vector<LockstepClient*> cs = {&client};

  // Submit a 24 KiB opaque command (> default 16 KiB) to verify configurable payload cap.
  Bytes big_proposal(std::size_t{24} * 1024, 0x3C);
  big_proposal[0] = 1;  // build tag in our toy world
  REQUIRE(
      client
          .submit_command(1, OpaqueCommand{.cmd_kind = CmdKind::NativeCmd, .payload = big_proposal})
          .has_value());

  int acks = 0;
  int sums_sent = 0;

  for (int step = 0; step < 50; ++step) {
    if (step % 5 == 0) {
      const auto scheduled =
          host.submit_local_command(1, make_build_cmd(static_cast<std::uint8_t>(step)));
      REQUIRE(scheduled.has_value());
      REQUIRE(*scheduled == host.next_tick() + hcfg.input_delay_ticks);
    }
    if (step % 7 == 0) {
      REQUIRE(
          client.submit_command(1, make_demolish_cmd(static_cast<std::uint8_t>(step))).has_value());
    }

    for (int s = 0; s < 5; ++s) {
      pump(net, host, cs, 10);
    }

    if (host.can_advance_tick()) {
      const auto bundle = host.advance_tick();
      REQUIRE(bundle.has_value());
      host_world.apply_bundle(*bundle);
      if (is_sum_tick(bundle->target_tick, hcfg.state_sum_interval_ticks)) {
        REQUIRE(
            host.record_local_state_sum(bundle->target_tick, host_world.state_sums()).has_value());
      }
    }

    for (int s = 0; s < 5; ++s) {
      pump(net, host, cs, 10);
    }

    while (client.can_execute_next_tick()) {
      const auto bundle = client.consume_next_tick();
      REQUIRE(bundle.has_value());
      client_world.apply_bundle(*bundle);
      if (is_sum_tick(bundle->target_tick, client.state_sum_interval_ticks())) {
        REQUIRE(
            client.submit_state_sum(bundle->target_tick, client_world.state_sums()).has_value());
        ++sums_sent;
      }
    }

    for (const auto& ev : client.take_events()) {
      if (const auto* ack = std::get_if<ClientCommandAcked>(&ev)) {
        REQUIRE(ack->accepted);
        ++acks;
      }
    }
  }

  for (int i = 0; i < 10; ++i) {
    pump(net, host, cs, 10);
    while (client.can_execute_next_tick()) {
      const auto bundle = client.consume_next_tick();
      REQUIRE(bundle.has_value());
      client_world.apply_bundle(*bundle);
      if (is_sum_tick(bundle->target_tick, client.state_sum_interval_ticks())) {
        REQUIRE(
            client.submit_state_sum(bundle->target_tick, client_world.state_sums()).has_value());
        ++sums_sent;
      }
    }
  }
  pump(net, host, cs, 50);

  REQUIRE_FALSE(host.desync_detected());
  REQUIRE(client.state() == ClientState::Running);
  REQUIRE(acks > 0);
  REQUIRE(sums_sent >= 4);
  REQUIRE(host_world == client_world);
  const bool saw_big_proposal =
      std::ranges::any_of(host_world.applied, [](const FakeWorld::AppliedRecord& rec) {
        return rec.payload.size() == std::size_t{24} * 1024;
      });
  REQUIRE(saw_big_proposal);
}

TEST_CASE("client_seq advances only after validation succeeds", "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link();

  HostConfig hcfg = default_host_config();
  hcfg.sim_control_policy = SimControlPolicy::HostOnly;
  LockstepHost host(hcfg);
  REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());

  FramedConnection raw(std::move(c_stream));
  HelloReq req;
  req.game_build = hcfg.game_build;
  req.mf3_version = hcfg.mf3_version;
  req.hook_set_sha256 = hcfg.hook_set_sha256;
  req.mod_set_sha256 = hcfg.mod_set_sha256;
  req.save_sha256 = hcfg.save_sha256;
  req.player_name = "Raw";
  REQUIRE(raw.send_message(Priority::Control, req, FrameLimits{}.pre_handshake_max_payload)
              .has_value());
  REQUIRE(raw.flush().has_value());
  host.poll(net.now_ms());
  REQUIRE(raw.pump_incoming().has_value());
  REQUIRE(raw.poll_frame().has_value());
  raw.set_phase(Phase::Established);

  REQUIRE(raw.send_message(Priority::Control,
                           JoinReady{hcfg.world_session_nonce, hcfg.save_sha256, true})
              .has_value());
  REQUIRE(raw.flush().has_value());
  host.poll(net.now_ms());
  REQUIRE(raw.pump_incoming().has_value());
  REQUIRE(raw.poll_frame().has_value());  // SessionStart

  // 1. Send SimControlReq with client_seq = 10 that is rejected (HostOnly -> PermissionDenied).
  REQUIRE(raw.send_message(Priority::Control, SimControlReq{hcfg.world_session_nonce, 10,
                                                            SimControlAction::SetSpeed, 4})
              .has_value());
  REQUIRE(raw.flush().has_value());
  host.poll(net.now_ms());
  REQUIRE(raw.pump_incoming().has_value());
  const auto f1 = raw.poll_frame();
  REQUIRE(f1.has_value());
  REQUIRE(f1->has_value());
  const auto ack1 = CmdAck::decode((*f1)->payload);
  REQUIRE(ack1.has_value());
  REQUIRE_FALSE(ack1->accepted);
  REQUIRE(ack1->reject_reason == CmdRejectReason::PermissionDenied);

  // 2. Reuse client_seq = 10 for a valid CmdSubmit -> must be accepted because rejected seq=10
  // did NOT advance last_client_seq.
  CmdSubmit valid;
  valid.world_session_nonce = hcfg.world_session_nonce;
  valid.client_seq = 10;
  valid.acting_company_id = 1;
  valid.cmd_kind = CmdKind::NativeCmd;
  valid.cmd_data = {1, 2};
  REQUIRE(raw.send_message(Priority::Lockstep, valid).has_value());
  REQUIRE(raw.flush().has_value());
  host.poll(net.now_ms());
  REQUIRE(raw.pump_incoming().has_value());
  const auto f2 = raw.poll_frame();
  REQUIRE(f2.has_value());
  REQUIRE(f2->has_value());
  const auto ack2 = CmdAck::decode((*f2)->payload);
  REQUIRE(ack2.has_value());
  REQUIRE(ack2->accepted);
}

TEST_CASE("pause and speed control synchronize on exact ticks via SimControlReq",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});

  HostConfig hcfg = default_host_config();
  hcfg.sim_control_policy = SimControlPolicy::AnyCanPause;
  LockstepHost host(hcfg);
  LockstepClient client(std::move(c_stream), matching_client_config("Bob"));
  REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
  REQUIRE(client.start(net.now_ms()).has_value());
  complete_handshake(net, host, client, hcfg.save_sha256);

  FakeWorld host_world;
  FakeWorld client_world;
  std::vector<LockstepClient*> cs = {&client};

  // Client speed change rejected under AnyCanPause.
  const auto speed_seq = client.request_speed(4);
  REQUIRE(speed_seq.has_value());
  pump(net, host, cs, 10);
  pump(net, host, cs, 10);
  bool saw_denied = false;
  for (const auto& ev : client.take_events()) {
    if (const auto* ack = std::get_if<ClientCommandAcked>(&ev)) {
      if (ack->client_seq == *speed_seq) {
        REQUIRE_FALSE(ack->accepted);
        REQUIRE(ack->reject_reason == CmdRejectReason::PermissionDenied);
        saw_denied = true;
      }
    }
  }
  REQUIRE(saw_denied);

  // Host sets speed 4x (applies on tick 2).
  const auto speed_tick = host.set_speed(4);
  REQUIRE(speed_tick.has_value());
  REQUIRE(*speed_tick == 2);
  for (int t = 0; t < 4; ++t) {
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
  REQUIRE(client_world == host_world);

  // Client pauses (allowed under AnyCanPause) and submits a command while paused.
  REQUIRE(client.request_pause(true).has_value());
  pump(net, host, cs, 10);
  pump(net, host, cs, 10);
  const std::uint64_t steps_before = host_world.sim_steps;
  REQUIRE(client.submit_command(1, make_build_cmd(7)).has_value());
  pump(net, host, cs, 10);

  for (int t = 0; t < 4; ++t) {
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    REQUIRE(b->paused);
    REQUIRE(b->sim_speed == 4);
    host_world.apply_bundle(*b);
    pump(net, host, cs, 10);
    while (client.can_execute_next_tick()) {
      const auto cb = client.consume_next_tick();
      REQUIRE(cb.has_value());
      client_world.apply_bundle(*cb);
    }
    pump(net, host, cs, 10);
  }
  REQUIRE(host_world.sim_steps == steps_before);
  REQUIRE(host_world.pause_ticks == 4);
  REQUIRE(client_world == host_world);
}

TEST_CASE("desync detection ignores in-flight TickBundle arriving after DesyncNotice",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});

  HostConfig hcfg = default_host_config();
  hcfg.state_sum_interval_ticks = 5;
  LockstepHost host(hcfg);
  LockstepClient client(std::move(c_stream), matching_client_config("Bob"));
  REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
  REQUIRE(client.start(net.now_ms()).has_value());
  complete_handshake(net, host, client, hcfg.save_sha256);

  FakeWorld host_world;
  FakeWorld client_world;
  std::vector<LockstepClient*> cs = {&client};

  for (Tick t = 0; t <= 5; ++t) {
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    host_world.apply_bundle(*b);
    if (is_sum_tick(b->target_tick, hcfg.state_sum_interval_ticks)) {
      REQUIRE(host.record_local_state_sum(b->target_tick, host_world.state_sums()).has_value());
    }
    pump(net, host, cs, 10);
    const auto cb = client.consume_next_tick();
    REQUIRE(cb.has_value());
    client_world.apply_bundle(*cb);
    if (cb->target_tick == 5) {
      client_world.balance -= 1;  // inject drift
    }
    if (is_sum_tick(cb->target_tick, client.state_sum_interval_ticks())) {
      REQUIRE(client.submit_state_sum(cb->target_tick, client_world.state_sums()).has_value());
    }
    pump(net, host, cs, 10);
  }
  pump(net, host, cs, 10);

  REQUIRE(host.desync_detected());
  REQUIRE_FALSE(host.can_advance_tick());
  REQUIRE(client.state() == ClientState::Desynced);
  REQUIRE(client.transport_open());

  // Now explicitly test the race on a direct stream: DesyncNotice followed by an
  // in-flight same-nonce TickBundle must be ignored without raising ProtoError.
  InMemoryNetwork race_net;
  auto [rc_stream, rh_stream] = race_net.create_link();
  FramedConnection fake_host(std::move(rh_stream));
  LockstepClient race_client(std::move(rc_stream), matching_client_config("RaceBob"));
  REQUIRE(race_client.start(0).has_value());

  REQUIRE(fake_host.pump_incoming().has_value());
  REQUIRE(fake_host.poll_frame().has_value());  // HelloReq
  fake_host.set_phase(Phase::Established);

  HelloAccept acc;
  acc.client_id = 1;
  acc.assigned_company_id = 1;
  acc.world_session_nonce = 77;
  acc.save_sha256 = make_hash(0xC3);
  REQUIRE(fake_host.send_message(Priority::Control, acc).has_value());
  REQUIRE(fake_host.flush().has_value());
  race_client.poll(10);
  REQUIRE(race_client.notify_save_loaded(acc.save_sha256, true).has_value());

  REQUIRE(fake_host.pump_incoming().has_value());
  REQUIRE(fake_host.poll_frame().has_value());  // JoinReady
  REQUIRE(fake_host.send_message(Priority::Control, SessionStart{77, 0, false, 1}).has_value());
  REQUIRE(fake_host.flush().has_value());
  race_client.poll(20);
  REQUIRE(race_client.state() == ClientState::Running);

  // Send DesyncNotice on Control and an in-flight TickBundle on Lockstep (same nonce 77).
  REQUIRE(fake_host.send_message(Priority::Control, DesyncNotice{77, 5, 2}).has_value());
  REQUIRE(
      fake_host.send_message(Priority::Lockstep, TickBundle{77, 0, 0, false, 1, {}}).has_value());
  REQUIRE(fake_host.flush().has_value());

  (void)race_client.take_events();
  race_client.poll(30);
  // Client stays Desynced with connection open — NO ProtoError disconnect.
  REQUIRE(race_client.state() == ClientState::Desynced);
  REQUIRE(race_client.transport_open());
  for (const auto& ev : race_client.take_events()) {
    REQUIRE_FALSE(std::holds_alternative<ClientDisconnected>(ev));
  }
}

TEST_CASE("peer disconnect, heartbeat timeout and host pacer throttling", "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [a_stream, ha_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
  auto [b_stream, hb_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});

  HostConfig hcfg = default_host_config();
  hcfg.max_lead_ticks = 3;
  hcfg.heartbeat_interval_ms = 500;
  hcfg.idle_timeout_ms = 2000;

  LockstepHost host(hcfg);
  LockstepClient alice(std::move(a_stream), matching_client_config("Alice"));
  LockstepClient bob(std::move(b_stream), matching_client_config("Bob"));

  REQUIRE(host.accept_connection(std::move(ha_stream), net.now_ms()).has_value());
  REQUIRE(alice.start(net.now_ms()).has_value());
  complete_handshake(net, host, alice, hcfg.save_sha256);

  REQUIRE(host.accept_connection(std::move(hb_stream), net.now_ms()).has_value());
  REQUIRE(bob.start(net.now_ms()).has_value());
  complete_handshake(net, host, bob, hcfg.save_sha256);
  REQUIRE(host.active_client_count() == 2);

  // Host emits up to max_lead_ticks = 3, then stops because neither client consumed yet.
  for (int i = 0; i < 3; ++i) {
    REQUIRE(host.can_advance_tick());
    REQUIRE(host.advance_tick().has_value());
  }
  REQUIRE_FALSE(host.can_advance_tick());

  // Bob disconnects gracefully -> Alice receives PeerLeft.
  (void)alice.take_events();
  bob.disconnect(DisconnectReason::Normal, "bye");
  std::vector<LockstepClient*> cs = {&alice, &bob};
  pump(net, host, cs, 10);
  pump(net, host, cs, 10);
  REQUIRE(host.active_client_count() == 1);

  bool saw_left = false;
  for (const auto& ev : alice.take_events()) {
    if (const auto* l = std::get_if<ClientPeerLeft>(&ev)) {
      REQUIRE(l->client_id == bob.client_id());
      saw_left = true;
    }
  }
  REQUIRE(saw_left);

  // Alice consumes one tick -> HostPacer unblocks host.
  REQUIRE(alice.consume_next_tick().has_value());
  pump(net, host, cs, 10);
  REQUIRE(host.can_advance_tick());

  // Alice stops polling -> host disconnects Alice after idle_timeout_ms.
  (void)host.take_events();
  for (int i = 0; i < 6; ++i) {
    net.advance_by(500);
    host.poll(net.now_ms());
  }
  REQUIRE(host.active_client_count() == 0);
  bool saw_timeout = false;
  for (const auto& ev : host.take_events()) {
    if (const auto* d = std::get_if<HostClientDisconnected>(&ev)) {
      REQUIRE(d->client_id == alice.client_id());
      REQUIRE(d->reason == DisconnectReason::Timeout);
      saw_timeout = true;
    }
  }
  REQUIRE(saw_timeout);
}

TEST_CASE("late join after session start is rejected with SessionInProgress (B1)",
          "[net][peer_loop]") {
  InMemoryNetwork net;
  auto [a_stream, ha_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});

  const HostConfig hcfg = default_host_config();
  LockstepHost host(hcfg);
  LockstepClient alice(std::move(a_stream), matching_client_config("Alice"));

  REQUIRE(host.accept_connection(std::move(ha_stream), net.now_ms()).has_value());
  REQUIRE(alice.start(net.now_ms()).has_value());
  complete_handshake(net, host, alice, hcfg.save_sha256);

  // Advance one tick so next_tick > start_tick (session is now in progress).
  REQUIRE(host.advance_tick().has_value());
  REQUIRE(host.next_tick() > hcfg.start_tick);

  // Late client attempts to join -> rejected with RejectReason::SessionInProgress.
  auto [b_stream, hb_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
  LockstepClient bob(std::move(b_stream), matching_client_config("LateBob"));
  REQUIRE(host.accept_connection(std::move(hb_stream), net.now_ms()).has_value());
  REQUIRE(bob.start(net.now_ms()).has_value());

  std::vector<LockstepClient*> cs = {&alice, &bob};
  for (int i = 0; i < 10 && bob.state() != ClientState::Rejected; ++i) {
    pump(net, host, cs, 5);
  }
  REQUIRE(bob.state() == ClientState::Rejected);

  bool saw_session_in_progress = false;
  for (const auto& ev : bob.take_events()) {
    if (const auto* rej = std::get_if<ClientHandshakeRejected>(&ev)) {
      REQUIRE(rej->reason == RejectReason::SessionInProgress);
      saw_session_in_progress = true;
    }
  }
  REQUIRE(saw_session_in_progress);
  REQUIRE(host.active_client_count() == 1);
  REQUIRE(alice.state() == ClientState::Running);
}

TEST_CASE("mismatched host/client cmd payload configs never trigger ProtoError (B2)",
          "[net][peer_loop]") {
  SECTION("client sends above host Sequencer policy -> PayloadTooLarge ack, connection stays up") {
    InMemoryNetwork net;
    auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});

    HostConfig hcfg = default_host_config();
    hcfg.max_cmd_data_bytes = std::size_t{16} * 1024;  // stricter host policy
    ClientConfig ccfg = matching_client_config("Bob");
    ccfg.max_cmd_data_bytes = std::size_t{64} * 1024;  // wider client config

    LockstepHost host(hcfg);
    LockstepClient client(std::move(c_stream), ccfg);
    REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
    REQUIRE(client.start(net.now_ms()).has_value());
    complete_handshake(net, host, client, hcfg.save_sha256);
    (void)client.take_events();

    // 24 KiB exceeds host policy (16 KiB) but is within protocol constant kMaxCmdData (512 KiB).
    const auto big_seq = client.submit_command(
        1, OpaqueCommand{CmdKind::NativeCmd, Bytes(std::size_t{24} * 1024, 0x5A), std::nullopt});
    REQUIRE(big_seq.has_value());

    std::vector<LockstepClient*> cs = {&client};
    for (int i = 0; i < 6; ++i) {
      pump(net, host, cs, 5);
    }

    // Host decoded CmdSubmit cleanly and rejected via PayloadTooLarge (not ProtoError / QueueFull).
    REQUIRE(client.state() == ClientState::Running);
    REQUIRE(host.active_client_count() == 1);
    bool saw_payload_too_large = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* ack = std::get_if<ClientCommandAcked>(&ev)) {
        if (ack->client_seq == *big_seq) {
          REQUIRE_FALSE(ack->accepted);
          REQUIRE(ack->reject_reason == CmdRejectReason::PayloadTooLarge);
          saw_payload_too_large = true;
        }
      }
    }
    REQUIRE(saw_payload_too_large);

    // Subsequent smaller command still succeeds on the same live session.
    const auto small_seq = client.submit_command(1, make_build_cmd(3));
    REQUIRE(small_seq.has_value());
    for (int i = 0; i < 6; ++i) {
      pump(net, host, cs, 5);
    }
    bool saw_small_accepted = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* ack = std::get_if<ClientCommandAcked>(&ev)) {
        if (ack->client_seq == *small_seq) {
          REQUIRE(ack->accepted);
          saw_small_accepted = true;
        }
      }
    }
    REQUIRE(saw_small_accepted);
  }

  SECTION("client with stricter local config decodes host TickBundle above its local cap") {
    InMemoryNetwork net;
    auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});

    HostConfig hcfg = default_host_config();
    hcfg.input_delay_ticks = 0;
    hcfg.max_cmd_data_bytes = std::size_t{64} * 1024;
    ClientConfig ccfg = matching_client_config("SmallClient");
    ccfg.max_cmd_data_bytes = std::size_t{16} * 1024;  // stricter client local submission cap

    LockstepHost host(hcfg);
    LockstepClient client(std::move(c_stream), ccfg);
    REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
    REQUIRE(client.start(net.now_ms()).has_value());
    complete_handshake(net, host, client, hcfg.save_sha256);

    const Bytes big_payload(std::size_t{24} * 1024, 0x77);
    REQUIRE(
        host.submit_local_command(1, OpaqueCommand{CmdKind::NativeCmd, big_payload, std::nullopt})
            .has_value());
    const auto hb = host.advance_tick();
    REQUIRE(hb.has_value());
    REQUIRE(hb->cmds.size() == 1);

    std::vector<LockstepClient*> cs = {&client};
    for (int i = 0; i < 6 && !client.can_execute_next_tick(); ++i) {
      pump(net, host, cs, 5);
    }
    REQUIRE(client.state() == ClientState::Running);
    REQUIRE(client.can_execute_next_tick());
    const auto cb = client.consume_next_tick();
    REQUIRE(cb.has_value());
    REQUIRE(cb->cmds.size() == 1);
    REQUIRE(cb->cmds[0].cmd_data == big_payload);
  }
}

TEST_CASE(
    "validate_host_config bounds max_clients for 4 KiB pre-handshake and kick uses now_ms (B7)",
    "[net][peer_loop]") {
  SECTION("max_clients validation against 4 KiB pre-handshake HELLO_ACCEPT budget") {
    HostConfig cfg = default_host_config();
    cfg.max_clients = static_cast<std::uint32_t>(kMaxPeersInHello);
    REQUIRE(validate_host_config(cfg).has_value());

    cfg.max_clients = static_cast<std::uint32_t>(kMaxPeersInHello) + 1U;
    REQUIRE(validate_host_config(cfg).error() == Errc::TooLarge);

    // Even if constructed directly without validate_host_config, LockstepHost clamps max_clients.
    LockstepHost host(cfg);
    REQUIRE(host.max_clients() == kMaxPeersInHello);
  }

  SECTION("kick after long idle period drains Disconnect using current time, not stale activity") {
    InMemoryNetwork net;
    auto [c_stream, h_stream] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    auto* h_stream_raw = h_stream.get();

    HostConfig hcfg = default_host_config();
    hcfg.idle_timeout_ms = 20000;
    hcfg.heartbeat_interval_ms = 0;  // keep client silent so last_activity_ms stays old
    hcfg.drain_timeout_ms = 500;
    ClientConfig ccfg = matching_client_config("QuietBob");
    ccfg.idle_timeout_ms = 20000;
    ccfg.heartbeat_interval_ms = 0;

    LockstepHost host(hcfg);
    LockstepClient client(std::move(c_stream), ccfg);
    REQUIRE(host.accept_connection(std::move(h_stream), net.now_ms()).has_value());
    REQUIRE(client.start(net.now_ms()).has_value());
    complete_handshake(net, host, client, hcfg.save_sha256);
    const ClientId cid = client.client_id();
    (void)client.take_events();

    // Advance well past drain_timeout_ms (500 ms) with no traffic from client.
    net.advance_by(5000);
    host.poll(net.now_ms());
    client.poll(net.now_ms());
    REQUIRE(client.state() == ClientState::Running);

    // Throttle writes to 4 bytes/call so Disconnect requires multiple poll ticks to drain.
    net.set_link_config(*h_stream_raw, LinkConfig{.one_way_latency_ms = 5, .max_send_bytes = 4});
    REQUIRE(host.kick(cid, DisconnectReason::Kicked, "kicked after idle").has_value());
    REQUIRE(host.draining_connection_count() == 1);

    // First poll at now_ms must NOT immediately expire the drain slot due to stale
    // last_activity_ms.
    std::vector<LockstepClient*> cs = {&client};
    for (int i = 0; i < 20 && client.state() != ClientState::Disconnected; ++i) {
      pump(net, host, cs, 10);
    }
    REQUIRE(client.state() == ClientState::Disconnected);
    bool saw_kicked = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
        REQUIRE(d->reason == DisconnectReason::Kicked);
        REQUIRE(d->message == "kicked after idle");
        saw_kicked = true;
      }
    }
    REQUIRE(saw_kicked);
  }
}
