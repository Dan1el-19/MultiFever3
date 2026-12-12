// Tests for HybridCommandExecutor + IRemoteCommandQueue inside SyncDriver:
//  - 2-peer lockstep (Host + Client) exchanging a golden mf3_codec ApiCmd payload
//  - fail-closed rejection on NativeCmd / invalid ApiCmd header / full queue -> ExecFailed + desync
//  - ReplayPort replaying recorded ApiCmd entries through IRemoteCommandQueue

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <vector>

#include "fakes.hpp"
#include "mf3/core/cmd/api_cmd.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "mf3/sync/command_gate.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/lua_replay.hpp"
#include "mf3/sync/peer_ports.hpp"
#include "mf3/sync/sync_driver.hpp"

using namespace mf3::sync;
using namespace mf3::sync::test;
using namespace mf3::net;
using mf3::core::Bytes;
using mf3::core::CmdKind;
using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;
using mf3::core::hex_decode;
using mf3::core::Result;

namespace {

Hash256 hash_of(std::uint8_t tag) {
  Hash256 h{};
  h.fill(tag);
  return h;
}

class RecordingRemoteQueue final : public IRemoteCommandQueue {
 public:
  bool full = false;
  std::uint64_t next_id = 1;
  std::vector<ReplayJob> jobs;

  Result<std::uint64_t> enqueue_replay(ReplayJob job) override {
    if (full) {
      return fail(Errc::TooLarge);
    }
    job.job_id = next_id++;
    jobs.push_back(std::move(job));
    return jobs.back().job_id;
  }
};

// Local executor that only accepts local deferred commands (like DeferredExecutor in game_bridge).
class LocalOnlyExecutor final : public ICommandExecutor {
 public:
  std::vector<std::uint64_t> released_tokens;

  Result<void> execute(const mf3::core::BundleCmd& /*cmd*/, const ExecContext& ctx) override {
    if (!ctx.local || ctx.local_token == 0) {
      return fail(Errc::BadValue);
    }
    released_tokens.push_back(ctx.local_token);
    return {};
  }
};

Bytes golden_entity_set_name() {
  const auto bytes = hex_decode("040a000500000002000000616201");
  REQUIRE(bytes.has_value());
  return *bytes;
}

}  // namespace

TEST_CASE("HybridCommandExecutor routes local tokens locally and remote ApiCmd to Lua queue",
          "[sync][lua_replay]") {
  InMemoryNetwork net;

  HostConfig hc;
  hc.game_build = 40444;
  hc.mf3_version = 0x00010000U;
  hc.hook_set_sha256 = hash_of(1);
  hc.mod_set_sha256 = hash_of(2);
  hc.save_sha256 = hash_of(3);
  hc.world_session_nonce = 99;
  hc.input_delay_ticks = 2;
  hc.max_lead_ticks = 6;
  hc.state_sum_interval_ticks = 5;
  hc.tick_rate_hz = 5;

  ClientConfig cc;
  cc.game_build = 40444;
  cc.mf3_version = 0x00010000U;
  cc.hook_set_sha256 = hash_of(1);
  cc.mod_set_sha256 = hash_of(2);
  cc.save_sha256 = hash_of(3);
  cc.player_name = "Alice";

  LockstepHost host(hc);
  auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 10});
  LockstepClient client(std::move(cs), cc);
  REQUIRE(host.accept_connection(std::move(hs), net.now_ms()).has_value());
  REQUIRE(client.start(net.now_ms()).has_value());

  for (int i = 0; i < 40 && client.state() != ClientState::LoadingSave; ++i) {
    net.advance_by(10);
    host.poll(net.now_ms());
    client.poll(net.now_ms());
  }
  REQUIRE(client.state() == ClientState::LoadingSave);
  REQUIRE(client.notify_save_loaded(hc.save_sha256, true).has_value());
  for (int i = 0; i < 40 && client.state() != ClientState::Running; ++i) {
    net.advance_by(10);
    host.poll(net.now_ms());
    client.poll(net.now_ms());
  }
  REQUIRE(client.state() == ClientState::Running);

  FakeGame h_game;
  FakeEncoder h_enc;
  CommandGate h_gate(h_enc, nullptr);
  LocalOnlyExecutor h_local;
  RecordingRemoteQueue h_queue;
  HybridCommandExecutor h_exec(h_local, &h_queue);
  FlightRecorder h_rec(hc.world_session_nonce, 0);

  FakeGame c_game;
  FakeEncoder c_enc;
  CommandGate c_gate(c_enc, nullptr);
  LocalOnlyExecutor c_local;
  RecordingRemoteQueue c_queue;
  HybridCommandExecutor c_exec(c_local, &c_queue);

  SyncDriver h_driver(std::make_unique<HostPort>(host, hc.default_company_id, hc.tick_rate_hz,
                                                 hc.state_sum_interval_ticks),
                      h_gate, h_exec, h_game, h_game, &h_rec);
  SyncDriver c_driver(std::make_unique<ClientPort>(client), c_gate, c_exec, c_game, c_game);
  h_driver.begin();
  c_driver.begin();

  // Host submits a golden EntitySetName ApiCmd (type 10).
  const Bytes payload = golden_entity_set_name();
  constexpr std::uint64_t kAddr = 0x50000;
  put_command(kAddr, 10);
  h_enc.prepared[kAddr] =
      EncodedCommand{.kind = CmdKind::ApiCmd, .data = payload, .bbox = {}, .local_token = 777};
  REQUIRE(h_gate.on_add(mf3::bridge::AddCall{.command = kAddr}, fake_read) == Verdict::Suppress);

  for (int i = 0; i < 120; ++i) {
    net.advance_by(20);
    const auto now = net.now_ms();
    h_driver.pump(now);
    for (const auto& ev : host.take_events()) h_driver.observe(ev);
    c_driver.pump(now);
    for (const auto& ev : client.take_events()) c_driver.observe(ev);
  }

  CHECK(h_driver.state() == SyncState::Running);
  CHECK(c_driver.state() == SyncState::Running);

  // Host executed locally via its deferred handle (D-42); did not enqueue for Lua replay.
  CHECK(h_exec.local_executed() == 1);
  CHECK(h_exec.remote_enqueued() == 0);
  CHECK(h_exec.remote_refused() == 0);
  REQUIRE(h_local.released_tokens.size() == 1);
  CHECK(h_local.released_tokens[0] == 777);
  CHECK(h_queue.jobs.empty());

  // Client validated the ApiCmd header and queued exact ReplayJob for Lua codec replay.
  CHECK(c_exec.local_executed() == 0);
  CHECK(c_exec.remote_enqueued() == 1);
  CHECK(c_exec.remote_refused() == 0);
  REQUIRE(c_queue.jobs.size() == 1);
  CHECK(c_queue.jobs[0].cmd_type_id == 10);
  CHECK(c_queue.jobs[0].acting_company_id == hc.default_company_id);
  CHECK(c_queue.jobs[0].cmd_data == payload);
  CHECK(c_queue.jobs[0].client_id == 0);

  // Flight-log replay: ReplayPort replays the host's recorded bundle with local_token == 0,
  // so HybridCommandExecutor sends it through IRemoteCommandQueue as well.
  FakeGame r_game;
  FakeEncoder r_enc;
  CommandGate r_gate(r_enc, nullptr);
  LocalOnlyExecutor r_local;
  RecordingRemoteQueue r_queue;
  HybridCommandExecutor r_exec(r_local, &r_queue);
  SyncDriver r_driver(std::make_unique<ReplayPort>(h_rec), r_gate, r_exec, r_game, r_game);
  r_driver.begin();
  for (int i = 0; i < 40; ++i) {
    r_driver.pump(static_cast<TimeMs>(i) * 20);
  }
  REQUIRE(r_queue.jobs.size() == 1);
  CHECK(r_queue.jobs[0].cmd_type_id == 10);
  CHECK(r_queue.jobs[0].cmd_data == payload);
}

TEST_CASE("HybridCommandExecutor fails closed on NativeCmd, bad header, missing or full queue",
          "[sync][lua_replay]") {
  LocalOnlyExecutor local;
  RecordingRemoteQueue queue;
  HybridCommandExecutor exec(local, &queue);

  mf3::core::BundleCmd cmd;
  cmd.client_id = 1;
  cmd.client_seq = 1;
  cmd.acting_company_id = 1;
  ExecContext remote_ctx{.tick = 5, .local = false, .local_token = 0};

  // NativeCmd cannot go through Lua codec -> refused.
  cmd.cmd_kind = CmdKind::NativeCmd;
  cmd.cmd_data = golden_entity_set_name();
  CHECK(exec.execute(cmd, remote_ctx).error() == Errc::BadValue);

  // ApiCmd with bad codec version -> BadVersion.
  cmd.cmd_kind = CmdKind::ApiCmd;
  cmd.cmd_data = Bytes{static_cast<std::uint8_t>(mf3::core::kApiCmdCodecVersion + 1), 10, 0};
  CHECK(exec.execute(cmd, remote_ctx).error() == Errc::BadVersion);

  // ApiCmd with unknown type_id -> BadValue.
  cmd.cmd_data = Bytes{mf3::core::kApiCmdCodecVersion, 99, 0};
  CHECK(exec.execute(cmd, remote_ctx).error() == Errc::BadValue);

  // Valid ApiCmd when queue is full -> TooLarge.
  queue.full = true;
  cmd.cmd_data = golden_entity_set_name();
  CHECK(exec.execute(cmd, remote_ctx).error() == Errc::TooLarge);
  CHECK(exec.remote_refused() == 4);
  CHECK(exec.remote_enqueued() == 0);

  // Null remote queue -> BadValue.
  HybridCommandExecutor no_queue(local, nullptr);
  CHECK(no_queue.execute(cmd, remote_ctx).error() == Errc::BadValue);
  CHECK(no_queue.remote_refused() == 1);
}
