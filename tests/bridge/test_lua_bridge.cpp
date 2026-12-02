// Portable tests for LuaIpcDispatcher, LuaBridge, NativeCommandEncoder staging, and
// 2-peer SyncRuntime delivering a golden mf3_codec ApiCmd from Host GUI to Join Lua replay.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "fake_add.hpp"
#include "mf3/bridge/lua_bridge.hpp"
#include "mf3/bridge/lua_ipc.hpp"
#include "mf3/bridge/sync_runtime.hpp"
#include "mf3/core/cmd/api_cmd.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/sync/command_gate.hpp"

using namespace mf3::bridge;
using namespace mf3::bridge::test;
using mf3::core::Bytes;
using mf3::core::Errc;
using mf3::core::hex_decode;
using mf3::core::hex_encode;
using mf3::net::InMemoryNetwork;
using mf3::net::LinkConfig;
using mf3::sync::ReplayScope;
using mf3::sync::Verdict;

namespace {

constexpr const char* kEntitySetNameHex = "010a000500000002000000616201";
constexpr const char* kSchemaFp = "0123456789abcdef";

std::uint32_t g_thread_id = 42;
std::uint32_t test_current_thread() noexcept { return g_thread_id; }

struct TestEnv final : ISyncEnv {
  std::optional<std::int64_t> counter = 100;
  std::vector<std::string> lines;
  std::optional<std::int64_t> update_count() noexcept override { return counter; }
  void log(std::string_view line) noexcept override { lines.emplace_back(line); }
};

struct PeerInstance {
  TestEnv env;
  FakeOriginal original;
  LuaBridge bridge;
  LuaIpcDispatcher ipc;
  std::unique_ptr<SyncRuntime> runtime;
  std::vector<std::unique_ptr<FakeCall>> calls;

  explicit PeerInstance(SyncOptions options) {
    ipc.register_handler("cmd.", [this](std::string_view body, std::uint32_t tid) {
      return bridge.handle_ipc(body, tid);
    });
    options.lua_bridge = &bridge;
    runtime = std::make_unique<SyncRuntime>(std::move(options), env, original, real_read,
                                            real_write, test_current_thread);
    runtime->set_ui_thread(42);
  }

  FakeCall& make_add(std::uint8_t type, std::uint64_t functor = 0xAA) {
    calls.push_back(std::make_unique<FakeCall>(type, 1, true, functor));
    return *calls.back();
  }
};

}  // namespace

TEST_CASE("LuaIpcDispatcher passes normal getenv through and validates framed bounds",
          "[bridge][lua_ipc]") {
  LuaIpcDispatcher disp;
  disp.register_handler("cmd.", [](std::string_view body, std::uint32_t tid) {
    return "OK:" + std::to_string(tid) + ":" + std::string(body);
  });

  CHECK_FALSE(disp.dispatch("PATH").has_value());
  CHECK_FALSE(disp.dispatch("USERNAME").has_value());
  CHECK_FALSE(disp.dispatch("").has_value());
  CHECK_FALSE(disp.dispatch("__MF3_OTHER").has_value());

  CHECK(disp.dispatch(wrap_lua_ipc_request("ping")) == "OK:ipc_v1");
  CHECK(disp.dispatch(wrap_lua_ipc_request("cmd.status"), 77) == "OK:77:cmd.status");
  CHECK(disp.dispatch(wrap_lua_ipc_request("other.op"), 77) == "ERR:unknown_route");

  CHECK(parse_lua_ipc_header("__MF3_IPC_v1__:9999999:").error() == Errc::TooLarge);
  CHECK(parse_lua_ipc_header("__MF3_IPC_v1__:xyz:").error() == Errc::BadValue);
  CHECK(unwrap_lua_ipc_request("__MF3_IPC_v1__:5:hi").error() == Errc::Truncated);
  CHECK(unwrap_lua_ipc_request("__MF3_IPC_v1__:2:hello").error() == Errc::TrailingBytes);
  const auto bad = disp.dispatch("__MF3_IPC_v1__:5:hi");
  REQUIRE(bad.has_value());
  CHECK(bad->starts_with("ERR:frame:"));
}

TEST_CASE("LuaBridge IPC handles ping, staging, pause-gated gui poll, ack, and ReplayScope",
          "[bridge][lua_bridge]") {
  LuaBridge bridge;

  // Handshake & schema fingerprint lock.
  CHECK(bridge.handle_ipc("cmd.ping:1:" + std::string(kSchemaFp), 10) == "OK:bridge_v1:0");
  CHECK(bridge.schema_fingerprint() == kSchemaFp);
  CHECK(bridge.handle_ipc("cmd.ping:1:" + std::string(kSchemaFp), 11) == "OK:bridge_v1:0");
  CHECK(bridge.handle_ipc("cmd.ping:1:deadbeef", 11) == "ERR:schema_mismatch");
  CHECK(bridge.handle_ipc("cmd.ping:2:" + std::string(kSchemaFp), 11) == "ERR:codec_version");

  // Stage valid EntitySetName on thread 10; reject mismatched type_id or wrong thread.
  CHECK(bridge.handle_ipc("cmd.stage:10:" + std::string(kEntitySetNameHex), 10) == "OK");
  CHECK(bridge.handle_ipc("cmd.stage:24:" + std::string(kEntitySetNameHex), 10) ==
        "ERR:stage:bad value");
  CHECK_FALSE(bridge.take_staged_cmd(11, 10).has_value());
  const auto taken = bridge.take_staged_cmd(10, 10);
  REQUIRE(taken.has_value());
  CHECK(hex_encode(*taken) == kEntitySetNameHex);
  // Single-use slot cleared after consume.
  CHECK_FALSE(bridge.take_staged_cmd(10, 10).has_value());

  // Mismatched expected type clears stale stage and increments mismatch counter.
  CHECK(bridge.handle_ipc("cmd.stage:10:" + std::string(kEntitySetNameHex), 10) == "OK");
  CHECK_FALSE(bridge.take_staged_cmd(10, 26).has_value());
  CHECK(bridge.stats().stage_mismatches == 1);

  // Inbound replay queue: "gui" gets NONE while unpaused, "sim" gets the job.
  mf3::sync::ReplayJob job;
  job.tick = 12;
  job.client_id = 0;
  job.client_seq = 3;
  job.acting_company_id = 1;
  job.cmd_data = *taken;
  const auto jid = bridge.enqueue_replay(job);
  REQUIRE(jid.has_value());

  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "NONE");
  const std::string sim_reply = bridge.handle_ipc("cmd.poll:sim", 12);
  CHECK(sim_reply == "JOB:1:12:0:3:1:10:" + std::string(kEntitySetNameHex));
  CHECK(bridge.handle_ipc("cmd.poll:sim", 12) == "NONE");
  CHECK(bridge.handle_ipc("cmd.ack:1:ok", 12) == "OK");
  CHECK(bridge.handle_ipc("cmd.ack:1:ok", 12) == "ERR:not_found");

  // When paused, "gui" IS allowed to poll and can enter/exit ReplayScope on its thread.
  bridge.set_paused(true);
  REQUIRE(bridge.enqueue_replay(job).has_value());
  const std::string gui_reply = bridge.handle_ipc("cmd.poll:gui", 10);
  CHECK(gui_reply == "JOB:2:12:0:3:1:10:" + std::string(kEntitySetNameHex));
  CHECK_FALSE(ReplayScope::active());
  CHECK(bridge.handle_ipc("cmd.replay_scope:begin", 10) == "OK");
  CHECK(ReplayScope::active());
  CHECK(bridge.handle_ipc("cmd.replay_scope:end", 10) == "OK");
  CHECK_FALSE(ReplayScope::active());
  CHECK(bridge.handle_ipc("cmd.replay_scope:end", 10) == "ERR:unbalanced");
  CHECK(bridge.handle_ipc("cmd.ack:2:err:missing_enum", 10) == "OK");

  const auto outcomes = bridge.take_outcomes();
  REQUIRE(outcomes.size() == 2);
  CHECK(outcomes[0].ok);
  CHECK_FALSE(outcomes[1].ok);
  CHECK(outcomes[1].detail == "missing_enum");
  CHECK(bridge.stats().replayed_ok == 1);
  CHECK(bridge.stats().replayed_fail == 1);
}

TEST_CASE("2-peer SyncRuntime delivers staged ApiCmd from Host to Join Lua replay queue",
          "[bridge][lua_bridge][runtime]") {
  InMemoryNetwork net;
  auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 10});

  SyncOptions h_opt;
  h_opt.mode = SyncMode::Host;
  h_opt.intercept = true;
  h_opt.sum_interval_ticks = 5;
  h_opt.prepared_stream = std::move(hs);

  SyncOptions c_opt;
  c_opt.mode = SyncMode::Join;
  c_opt.intercept = true;
  c_opt.sum_interval_ticks = 5;
  c_opt.prepared_stream = std::move(cs);

  PeerInstance host(std::move(h_opt));
  PeerInstance join(std::move(c_opt));

  // Pump until both peers reach Running.
  for (int i = 0; i < 60 && (host.runtime->status().state != RuntimeState::Running ||
                             join.runtime->status().state != RuntimeState::Running);
       ++i) {
    net.advance_by(20);
    const auto now = net.now_ms();
    host.runtime->pump(now);
    join.runtime->pump(now);
  }
  REQUIRE(host.runtime->status().state == RuntimeState::Running);
  REQUIRE(join.runtime->status().state == RuntimeState::Running);

  // Host UI Lua wraps makeEntitySetNameCmd + sendCommand: stages ApiCmd before CommandList::Add.
  g_thread_id = 42;
  const auto staged_reply = host.ipc.dispatch(
      wrap_lua_ipc_request("cmd.stage:10:" + std::string(kEntitySetNameHex)), g_thread_id);
  REQUIRE(staged_reply == "OK");

  FakeCall& rename_call = host.make_add(10, 0xCAFE);
  CHECK(host.runtime->on_add(rename_call.call()) == Verdict::Suppress);
  CHECK(host.original.calls.empty());  // deferred until bundle tick
  CHECK(host.bridge.stats().stage_consumed == 1);

  // Unstaged native command (e.g. road build type 52) is still suppressed fail-closed
  // (EncodeFailed).
  FakeCall& road_call = host.make_add(52, 0xBEEF);
  CHECK(host.runtime->on_add(road_call.call()) == Verdict::Suppress);

  // Pump session ticks until Host executes locally and Join enqueues the remote ApiCmd.
  for (int i = 0; i < 60; ++i) {
    net.advance_by(25);
    const auto now = net.now_ms();
    *host.env.counter += 1;
    *join.env.counter += 1;
    host.runtime->pump(now);
    join.runtime->pump(now);
  }

  // Host released its own deferred native Command (preserving UI callback 0xCAFE).
  REQUIRE(host.original.calls.size() == 1);
  CHECK(FakeCall::get(host.original.calls[0].function.data()) == 0xCAFE);
  CHECK(host.runtime->hybrid_executor().local_executed() == 1);

  // Join receives the exact EntitySetName ApiCmd over IPC for Lua replay!
  CHECK(join.runtime->hybrid_executor().remote_enqueued() == 1);
  CHECK(join.runtime->hybrid_executor().remote_refused() == 0);
  const auto polled = join.ipc.dispatch(wrap_lua_ipc_request("cmd.poll:sim"), 99);
  REQUIRE(polled.has_value());
  CHECK(polled->find(":10:" + std::string(kEntitySetNameHex)) != std::string::npos);

  // Join Lua acknowledges successful codec.replay.
  const auto acked = join.ipc.dispatch(wrap_lua_ipc_request("cmd.ack:1:ok"), 99);
  CHECK(acked == "OK");
  CHECK(join.bridge.stats().replayed_ok == 1);
  CHECK(host.runtime->status().state == RuntimeState::Running);
  CHECK(join.runtime->status().state == RuntimeState::Running);
}
