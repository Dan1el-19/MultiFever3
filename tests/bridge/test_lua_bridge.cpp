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

constexpr const char* kEntitySetNameHex = "040a000500000002000000616201";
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

namespace {
std::vector<std::string>& auto_log_lines() {
  static std::vector<std::string> lines;
  return lines;
}
void collect_auto_log(const char* line) noexcept {
  try {
    auto_log_lines().emplace_back(line);
  } catch (...) {  // NOLINT: test sink
  }
}
}  // namespace

TEST_CASE("auto.log goes to the sink with the thread id, sanitised and cut", "[bridge][lua_ipc]") {
  LuaIpcDispatcher disp;
  auto_log_lines().clear();

  CHECK(disp.dispatch(wrap_lua_ipc_request("auto.log:hello"), 5) == "ERR:no_sink");
  CHECK(disp.route_count() == 0);

  disp.set_auto_log_sink(&collect_auto_log);
  CHECK(disp.dispatch(wrap_lua_ipc_request("auto.log:MF3AUTO run=x slot=2 ev=START"), 5) == "OK");
  CHECK(disp.dispatch(wrap_lua_ipc_request(std::string("auto.log:a\nb\xC3\xA9")), 6) == "OK");
  CHECK(disp.dispatch(wrap_lua_ipc_request("auto.log:" + std::string(1000, 'x')), 7) == "OK");
  CHECK(disp.route_count() == 0);  // not a registered route: it must not keep the hooks alive

  REQUIRE(auto_log_lines().size() == 3);
  CHECK(auto_log_lines()[0] == "auto tid=5: MF3AUTO run=x slot=2 ev=START");
  CHECK(auto_log_lines()[1] == "auto tid=6: a?b??");
  CHECK(auto_log_lines()[2] == "auto tid=7: " + std::string(kMaxAutoLogBytes, 'x'));
}

TEST_CASE("LuaBridge IPC handles ping, staging, pause-gated gui poll, ack, and ReplayScope",
          "[bridge][lua_bridge]") {
  LuaBridge bridge;

  // Handshake & schema fingerprint lock.
  const std::string ver_str = std::to_string(mf3::core::kApiCmdCodecVersion);
  const std::string bad_ver_str = std::to_string(mf3::core::kApiCmdCodecVersion + 1);
  CHECK(bridge.handle_ipc("cmd.ping:" + ver_str + ":" + std::string(kSchemaFp), 10) ==
        "OK:bridge_v1:0");
  CHECK(bridge.schema_fingerprint() == kSchemaFp);
  CHECK(bridge.handle_ipc("cmd.ping:" + ver_str + ":" + std::string(kSchemaFp), 11) ==
        "OK:bridge_v1:0");
  CHECK(bridge.handle_ipc("cmd.ping:" + ver_str + ":deadbeef", 11) == "ERR:schema_mismatch");
  CHECK(bridge.handle_ipc("cmd.ping:" + bad_ver_str + ":" + std::string(kSchemaFp), 11) ==
        "ERR:codec_version");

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

namespace {

// Type 52 (WorldBuildProposal) header (codec version 4, type 52) plus one dummy body byte.
constexpr const char* kBuildHexA = "04340001";
constexpr const char* kBuildHexB = "04340002";

}  // namespace

TEST_CASE("stage_match=thread (default): a stage made on another thread is never found",
          "[bridge][lua_bridge][stage]") {
  LuaBridge bridge;  // StageMatch::Thread
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 10) == "OK");
  CHECK_FALSE(bridge.take_staged_cmd(11, 52).has_value());
  const auto st = bridge.stats();
  CHECK(st.stage_misses == 1);
  CHECK(st.last_miss_thread == 11);
  CHECK(st.stage_cross_thread == 0);
  // The stage of thread 10 is untouched and still usable on thread 10.
  const auto taken = bridge.take_staged_cmd(10, 52);
  REQUIRE(taken.has_value());
  CHECK(hex_encode(*taken) == kBuildHexA);
}

TEST_CASE("stage_match=latest: another thread takes the newest stage of the type, once",
          "[bridge][lua_bridge][stage]") {
  std::uint64_t now = 1000;
  LuaBridgeConfig cfg;
  cfg.stage_match = StageMatch::Latest;
  cfg.stage_ttl_ms = 5000;
  LuaBridge bridge(cfg, [&now] { return now; });

  // Two previews from two threads; the newer one wins (a preview replaces the older one).
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 10) == "OK");
  now += 10;
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexB), 12) == "OK");
  const auto staged_fp = bridge.stats().last_staged_fingerprint;
  CHECK(bridge.stats().last_staged_thread == 12);

  const auto taken = bridge.take_staged_cmd(99, 52);
  REQUIRE(taken.has_value());
  CHECK(hex_encode(*taken) == kBuildHexB);
  auto st = bridge.stats();
  CHECK(st.stage_cross_thread == 1);
  CHECK(st.stage_consumed == 1);
  CHECK(st.last_taken_thread == 99);
  CHECK(st.last_taken_from_thread == 12);
  CHECK(st.last_taken_fingerprint == staged_fp);  // same payload: same fingerprint
  CHECK(st.last_taken_fingerprint != 0);

  // Single use, and the older preview (thread 10) was superseded by the one that was taken.
  CHECK_FALSE(bridge.take_staged_cmd(99, 52).has_value());
  CHECK_FALSE(bridge.take_staged_cmd(10, 52).has_value());
  CHECK(bridge.stats().stage_misses == 2);
}

TEST_CASE("stage_match=latest: own thread first, type must match, old stages expire",
          "[bridge][lua_bridge][stage]") {
  std::uint64_t now = 0;
  LuaBridgeConfig cfg;
  cfg.stage_match = StageMatch::Latest;
  cfg.stage_ttl_ms = 1000;
  LuaBridge bridge(cfg, [&now] { return now; });

  // Own thread wins over a newer stage of another thread.
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 10) == "OK");
  now += 5;
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexB), 12) == "OK");
  const auto own = bridge.take_staged_cmd(10, 52);
  REQUIRE(own.has_value());
  CHECK(hex_encode(*own) == kBuildHexA);
  CHECK(bridge.stats().stage_cross_thread == 0);

  // A stage of another type is never taken for type 52.
  CHECK(bridge.handle_ipc("cmd.stage:10:" + std::string(kEntitySetNameHex), 13) == "OK");
  CHECK_FALSE(bridge.take_staged_cmd(99, 24).has_value());  // nothing of type 24
  const auto build = bridge.take_staged_cmd(99, 52);        // thread 12's stage of type 52
  REQUIRE(build.has_value());
  CHECK(hex_encode(*build) == kBuildHexB);

  // Another thread's stage older than the TTL is dropped, never used.
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 14) == "OK");
  now += 1001;
  CHECK_FALSE(bridge.take_staged_cmd(99, 52).has_value());
  CHECK(bridge.stats().stage_expired >= 1);

  // The calling thread's own stage does not expire: a preview can be held for a long time.
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexB), 15) == "OK");
  now += 600'000;
  const auto held = bridge.take_staged_cmd(15, 52);
  REQUIRE(held.has_value());
  CHECK(hex_encode(*held) == kBuildHexB);
}

TEST_CASE("stage_match=latest: stages of dead threads do not fill the table",
          "[bridge][lua_bridge][stage]") {
  std::uint64_t now = 0;
  LuaBridgeConfig cfg;
  cfg.stage_match = StageMatch::Latest;
  cfg.stage_ttl_ms = 100;
  cfg.max_staged_threads = 2;
  LuaBridge bridge(cfg, [&now] { return now; });
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 1) == "OK");
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 2) == "OK");
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 3) == "ERR:stage:too large");
  now += 101;
  CHECK(bridge.handle_ipc("cmd.stage:52:" + std::string(kBuildHexA), 3) == "OK");
}

TEST_CASE("lua_bridge_config_from carries stage_match and stage_ttl_ms",
          "[bridge][lua_bridge][stage]") {
  BridgeConfig cfg;
  CHECK(lua_bridge_config_from(cfg).stage_match == StageMatch::Thread);
  cfg.stage_match = StageMatch::Latest;
  cfg.stage_ttl_ms = 1234;
  const LuaBridgeConfig out = lua_bridge_config_from(cfg);
  CHECK(out.stage_match == StageMatch::Latest);
  CHECK(out.stage_ttl_ms == 1234);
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

  // Initial tick 0 syncs {paused=false, speed=1} as a gui-allowed GameSetSpeed job when
  // intercept=true; drain and ack it first before polling EntitySetName on "sim".
  const auto init_polled = join.ipc.dispatch(wrap_lua_ipc_request("cmd.poll:gui"), 99);
  REQUIRE(init_polled.has_value());
  CHECK(init_polled->find(":17:") != std::string::npos);
  CHECK(join.ipc.dispatch(wrap_lua_ipc_request("cmd.ack:1:ok"), 99) == "OK");

  // Join receives the exact EntitySetName ApiCmd over IPC for Lua replay!
  CHECK(join.runtime->hybrid_executor().remote_enqueued() == 1);
  CHECK(join.runtime->hybrid_executor().remote_refused() == 0);
  const auto polled = join.ipc.dispatch(wrap_lua_ipc_request("cmd.poll:sim"), 99);
  REQUIRE(polled.has_value());
  CHECK(polled->find(":10:" + std::string(kEntitySetNameHex)) != std::string::npos);

  // Join Lua acknowledges successful codec.replay.
  const auto acked = join.ipc.dispatch(wrap_lua_ipc_request("cmd.ack:2:ok"), 99);
  CHECK(acked == "OK");
  CHECK(join.bridge.stats().replayed_ok == 2);
  CHECK(host.runtime->status().state == RuntimeState::Running);
  CHECK(join.runtime->status().state == RuntimeState::Running);

  // The sync session publishes its gate to the Lua side (cmd.refuse); the switch is off by default.
  CHECK(host.ipc.dispatch(wrap_lua_ipc_request("cmd.refuse"), 1) == "OK:0:intercept");
  CHECK(join.ipc.dispatch(wrap_lua_ipc_request("cmd.refuse"), 1) == "OK:0:intercept");
  host.runtime->stop("test");
  CHECK(host.ipc.dispatch(wrap_lua_ipc_request("cmd.refuse"), 1) == "OK:0:inactive");
}

TEST_CASE("cmd.refuse reports the config switch and the session gate (build_preview_refuse)",
          "[bridge][lua_bridge][refuse]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.refuse", 1) == "OK:0:inactive");

  BridgeConfig cfg;
  CHECK_FALSE(lua_bridge_config_from(cfg).build_preview_refuse);
  cfg.build_preview_refuse = true;
  LuaBridge on(lua_bridge_config_from(cfg));
  CHECK(on.session_gate() == SessionGate::Inactive);
  CHECK(on.handle_ipc("cmd.refuse", 1) == "OK:1:inactive");
  on.set_session_gate(SessionGate::Intercept);
  CHECK(on.handle_ipc("cmd.refuse", 1) == "OK:1:intercept");
  on.set_session_gate(SessionGate::Resync);
  CHECK(on.handle_ipc("cmd.refuse", 1) == "OK:1:resync");
  // The status line is unchanged (a parser of it must not meet a new field).
  CHECK(on.handle_ipc("cmd.status", 1).find("refuse") == std::string::npos);
}

TEST_CASE("cmd.build_wire reports the config switch (build_wire, D-113)",
          "[bridge][lua_bridge][wire]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.build_wire", 1) == "OK:0");
  BridgeConfig cfg;
  CHECK_FALSE(lua_bridge_config_from(cfg).build_wire);
  cfg.build_wire = true;
  LuaBridge on(lua_bridge_config_from(cfg));
  CHECK(on.handle_ipc("cmd.build_wire", 1) == "OK:1");
  // The refuse reply and the status line are unchanged (their parsers must not meet a new field).
  CHECK(on.handle_ipc("cmd.refuse", 1) == "OK:0:inactive");
  CHECK(on.handle_ipc("cmd.status", 1).find("wire") == std::string::npos);
}

TEST_CASE("cmd.build_costs reports the config switch (build_costs, D-123)",
          "[bridge][lua_bridge][wire]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.build_costs", 1) == "OK:0");
  BridgeConfig cfg;
  CHECK_FALSE(lua_bridge_config_from(cfg).build_costs);
  cfg.build_costs = true;
  LuaBridge on(lua_bridge_config_from(cfg));
  CHECK(on.handle_ipc("cmd.build_costs", 1) == "OK:1");
  CHECK(on.handle_ipc("cmd.build_wire", 1) == "OK:0");
  CHECK(on.handle_ipc("cmd.refuse", 1) == "OK:0:inactive");
}

TEST_CASE("cmd.build_native_forms reports the config switch (build_native_forms, D-166)",
          "[bridge][lua]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.build_native_forms", 1) == "OK:0");
  BridgeConfig cfg;
  CHECK_FALSE(lua_bridge_config_from(cfg).build_native_forms);
  cfg.build_native_forms = true;
  LuaBridge on(lua_bridge_config_from(cfg));
  CHECK(on.handle_ipc("cmd.build_native_forms", 1) == "OK:1");
  CHECK(on.handle_ipc("cmd.build_costs", 1) == "OK:0");
  CHECK(on.handle_ipc("cmd.build_wire", 1) == "OK:0");
  CHECK(on.handle_ipc("cmd.refuse", 1) == "OK:0:inactive");
}

TEST_CASE("cmd.auto_* carries jobs and results between the Lua states (auto_jobs, D-122)",
          "[bridge][lua_bridge][auto]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.auto_enabled", 1) == "OK:0");
  CHECK(off.handle_ipc("cmd.auto_put_job:road id=a", 1) == "ERR:off_or_full");
  CHECK(off.handle_ipc("cmd.auto_take_job", 2) == "EMPTY");

  BridgeConfig cfg;
  cfg.auto_jobs = true;
  LuaBridge on(lua_bridge_config_from(cfg));
  CHECK(on.handle_ipc("cmd.auto_enabled", 1) == "OK:1");
  CHECK(on.handle_ipc("cmd.auto_take_job", 2) == "EMPTY");
  CHECK(on.handle_ipc("cmd.auto_put_job:road id=a from=1,2", 1) == "OK");
  CHECK(on.handle_ipc("cmd.auto_put_res:r id=a ok=1", 2) == "OK");
  CHECK(on.handle_ipc("cmd.auto_take_job", 2) == "JOB:road id=a from=1,2");
  CHECK(on.handle_ipc("cmd.auto_take_job", 2) == "EMPTY");
  CHECK(on.handle_ipc("cmd.auto_take_res", 1) == "RES:r id=a ok=1");
  CHECK(on.handle_ipc("cmd.auto_take_res", 1) == "EMPTY");
  // The status line is unchanged (a parser of it must not meet a new field).
  CHECK(on.handle_ipc("cmd.status", 1).find("auto") == std::string::npos);
}

TEST_CASE(
    "cmd.auto_set and cmd.auto_get keep the agent's plan across a reload of the GUI state (D-133)",
    "[bridge][lua_bridge][auto]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.auto_set:plan:R1", 1) == "ERR:off_or_full");
  CHECK(off.handle_ipc("cmd.auto_get:plan", 1) == "EMPTY");

  BridgeConfig cfg;
  cfg.auto_jobs = true;
  LuaBridge on(lua_bridge_config_from(cfg));
  CHECK(on.handle_ipc("cmd.auto_get:plan", 1) == "EMPTY");
  CHECK(on.handle_ipc("cmd.auto_set:plan:R1|road|1,2,3|4,5,6|profile", 1) == "OK");
  CHECK(on.handle_ipc("cmd.auto_get:plan", 2) == "STATE:R1|road|1,2,3|4,5,6|profile");
  CHECK(on.handle_ipc("cmd.auto_set:plan:", 1) == "OK");
  CHECK(on.handle_ipc("cmd.auto_get:plan", 2) == "EMPTY");
  CHECK(on.handle_ipc("cmd.auto_set:plan", 1) == "ERR:bad_args");
  CHECK(on.handle_ipc("cmd.auto_set:Bad Name:x", 1) == "ERR:off_or_full");
}

TEST_CASE("LuaIpcDispatcher supports concurrent cmd. and resync. routes with route_count",
          "[bridge][lua_ipc]") {
  LuaIpcDispatcher disp;
  CHECK(disp.route_count() == 0);
  disp.register_handler(
      "cmd.", [](std::string_view body, std::uint32_t) { return "CMD:" + std::string(body); });
  disp.register_handler("resync.", [](std::string_view body, std::uint32_t) {
    return "RESYNC:" + std::string(body);
  });
  CHECK(disp.route_count() == 2);
  CHECK(disp.dispatch(wrap_lua_ipc_request("cmd.status")) == "CMD:cmd.status");
  CHECK(disp.dispatch(wrap_lua_ipc_request("resync.hello")) == "RESYNC:resync.hello");

  disp.unregister_handler("cmd.");
  CHECK(disp.route_count() == 1);
  CHECK(disp.dispatch(wrap_lua_ipc_request("cmd.status")) == "ERR:unknown_route");
  CHECK(disp.dispatch(wrap_lua_ipc_request("resync.hello")) == "RESYNC:resync.hello");

  disp.unregister_handler("resync.");
  CHECK(disp.route_count() == 0);
}

TEST_CASE("LuaBridge reaps timed-out in_flight_ jobs so lost acks never stall after 64 jobs",
          "[bridge][lua_bridge][timeout]") {
  std::uint64_t fake_now = 1000;
  LuaBridgeConfig cfg;
  cfg.max_in_flight = 64;
  cfg.in_flight_timeout_ms = 500;
  LuaBridge bridge(cfg, [&fake_now]() { return fake_now; });

  const auto payload = hex_decode(kEntitySetNameHex, mf3::core::kMaxCmdData);
  REQUIRE(payload.has_value());

  // Enqueue 65 jobs.
  for (std::uint32_t i = 0; i < 65; ++i) {
    mf3::sync::ReplayJob job;
    job.tick = 10 + i;
    job.client_id = 0;
    job.client_seq = i + 1;
    job.acting_company_id = 1;
    job.cmd_data = *payload;
    REQUIRE(bridge.enqueue_replay(std::move(job)).has_value());
  }

  // Dispatch 64 jobs and drop ALL 64 acks.
  for (std::size_t i = 0; i < 64; ++i) {
    const auto polled = bridge.poll_replay("sim");
    REQUIRE(polled.has_value());
    CHECK(polled->job_id == i + 1);
  }
  CHECK(bridge.stats().in_flight == 64);
  CHECK(bridge.stats().pending == 1);

  // Before timeout expires, queue is full (65th job waits).
  fake_now = 1499;
  CHECK_FALSE(bridge.poll_replay("sim").has_value());
  CHECK(bridge.reap_timed_out_in_flight() == 0);
  CHECK(bridge.stats().in_flight == 64);

  // Once timeout expires, poll_replay reaps all 64 stalled slots and dispatches job #65.
  fake_now = 1500;
  const auto job65 = bridge.poll_replay("sim");
  REQUIRE(job65.has_value());
  CHECK(job65->job_id == 65);

  const auto st = bridge.stats();
  CHECK(st.replayed_timeout == 64);
  CHECK(st.replayed_fail == 64);
  CHECK(st.in_flight == 1);
  CHECK(st.pending == 0);

  const auto outcomes = bridge.take_outcomes();
  REQUIRE(outcomes.size() == 64);
  for (std::size_t i = 0; i < outcomes.size(); ++i) {
    CHECK(outcomes[i].job_id == i + 1);
    CHECK_FALSE(outcomes[i].ok);
    CHECK(outcomes[i].detail == "ack_timeout");
  }

  // Late ack for a timed-out job returns ERR:timed_out (distinct from ERR:not_found).
  CHECK(bridge.handle_ipc("cmd.ack:1:ok", 10) == "ERR:timed_out");
  CHECK(bridge.stats().late_acks == 1);
  // Second late ack for the same job is now unknown.
  CHECK(bridge.handle_ipc("cmd.ack:1:ok", 10) == "ERR:not_found");
  CHECK(bridge.handle_ipc("cmd.ack:999:ok", 10) == "ERR:not_found");

  // Job #65 completes normally and cmd.status reports timeout & late_ack counters.
  CHECK(bridge.handle_ipc("cmd.ack:65:ok", 10) == "OK");
  const std::string status = bridge.handle_ipc("cmd.status", 10);
  CHECK(status.find(":timeout=64:") != std::string::npos);
  CHECK(status.find(":late_ack=1:") != std::string::npos);
}

TEST_CASE("LuaBridge cmd.replay_scope:reset force-closes nested ReplayScopes fail-closed",
          "[bridge][lua_bridge][replay_scope]") {
  LuaBridge bridge;
  CHECK(LuaBridge::reset_replay_scope_current_thread() == 0);
  CHECK_FALSE(ReplayScope::active());

  CHECK(bridge.handle_ipc("cmd.replay_scope:begin", 10) == "OK");
  CHECK(bridge.handle_ipc("cmd.replay_scope:begin", 10) == "OK");
  CHECK(ReplayScope::active());
  CHECK(LuaBridge::replay_scope_depth_current_thread() == 2);

  CHECK(bridge.handle_ipc("cmd.replay_scope:reset", 10) == "OK:2");
  CHECK_FALSE(ReplayScope::active());
  CHECK(LuaBridge::replay_scope_depth_current_thread() == 0);
  CHECK(bridge.handle_ipc("cmd.replay_scope:reset", 10) == "OK:0");
}

TEST_CASE("LuaBridge enqueue_sim_control lets gui unpause even when paused_ just became false",
          "[bridge][lua_bridge][sim_control]") {
  LuaBridge bridge;
  const auto payload = hex_decode(kEntitySetNameHex, mf3::core::kMaxCmdData);
  REQUIRE(payload.has_value());

  // A normal command sits at front of pending_, while paused_ is already false (just unpaused).
  mf3::sync::ReplayJob normal;
  normal.tick = 4;
  normal.client_id = 0;
  normal.client_seq = 1;
  normal.acting_company_id = 1;
  normal.cmd_data = *payload;
  REQUIRE(bridge.enqueue_replay(normal).has_value());

  bridge.set_paused(false);
  REQUIRE(bridge.enqueue_sim_control(5, /*paused=*/false, /*speed=*/4));

  // gui poll skips normal jobs and pulls allow_gui_anytime GameSetSpeed(4) right away!
  const std::string gui_job = bridge.handle_ipc("cmd.poll:gui", 10);
  CHECK(gui_job == "JOB:2:5:0:0:0:17:0411000400000000000000");
  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "NONE");
  CHECK(bridge.handle_ipc("cmd.ack:2:ok", 10) == "OK");

  // Normal job still waits cleanly for sim role once simulation resumes.
  const std::string sim_job = bridge.handle_ipc("cmd.poll:sim", 12);
  CHECK(sim_job == "JOB:1:4:0:1:1:10:" + std::string(kEntitySetNameHex));
}

TEST_CASE("LuaBridge tracks cmd.poll:gui heartbeats and cmd.world_exit IPC",
          "[bridge][lua_bridge]") {
  LuaBridge bridge;
  CHECK(bridge.gui_heartbeats() == 0);
  CHECK_FALSE(bridge.consume_world_exit_request());

  CHECK(bridge.handle_ipc("cmd.poll:sim", 10) == "NONE");
  CHECK(bridge.gui_heartbeats() == 0);

  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "NONE");
  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "NONE");
  CHECK(bridge.gui_heartbeats() == 2);

  CHECK(bridge.handle_ipc("cmd.world_exit", 10) == "OK");
  CHECK(bridge.consume_world_exit_request());
  CHECK_FALSE(bridge.consume_world_exit_request());
}

TEST_CASE(
    "LuaBridge routes WorldBuildProposal (type 52) exclusively to gui role even while unpaused",
    "[bridge][lua]") {
  LuaBridge bridge;
  bridge.set_paused(false);

  const mf3::core::Bytes build_bytes{mf3::core::kApiCmdCodecVersion,
                                     mf3::core::kWorldBuildProposalCmdTypeId, 0, 1};
  const mf3::core::Bytes sim_bytes{mf3::core::kApiCmdCodecVersion, 10, 0, 5};

  mf3::sync::ReplayJob build_job;
  build_job.tick = 20;
  build_job.client_id = 0;
  build_job.client_seq = 1;
  build_job.acting_company_id = 1;
  build_job.cmd_data = build_bytes;

  mf3::sync::ReplayJob sim_job;
  sim_job.tick = 20;
  sim_job.client_id = 0;
  sim_job.client_seq = 2;
  sim_job.acting_company_id = 1;
  sim_job.cmd_data = sim_bytes;

  // Type 52 at front holds subsequent sim job in strict FIFO order and never dispatches to "sim".
  REQUIRE(bridge.enqueue_replay(build_job).has_value());
  REQUIRE(bridge.enqueue_replay(sim_job).has_value());
  CHECK(bridge.handle_ipc("cmd.poll:sim", 12) == "NONE");
  CHECK_FALSE(bridge.poll_replay("sim").has_value());

  // Unpaused "gui" (Main Thread guiUpdate) pulls type 52 right away, then "sim" pulls type 10.
  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "JOB:1:20:0:1:1:52:04340001");
  CHECK(bridge.handle_ipc("cmd.ack:1:ok", 10) == "OK");
  CHECK(bridge.handle_ipc("cmd.poll:sim", 12) == "JOB:2:20:0:2:1:10:040a0005");
  CHECK(bridge.handle_ipc("cmd.ack:2:ok", 12) == "OK");

  // Even when a normal sim command sits ahead of type 52, unpaused "gui" picks type 52 directly.
  REQUIRE(bridge.enqueue_replay(sim_job).has_value());
  REQUIRE(bridge.enqueue_replay(build_job).has_value());
  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "JOB:4:20:0:1:1:52:04340001");
  CHECK(bridge.handle_ipc("cmd.ack:4:ok", 10) == "OK");
  CHECK(bridge.handle_ipc("cmd.poll:gui", 10) == "NONE");
  CHECK(bridge.handle_ipc("cmd.poll:sim", 12) == "JOB:3:20:0:2:1:10:040a0005");
  CHECK(bridge.handle_ipc("cmd.ack:3:ok", 12) == "OK");
}

TEST_CASE("LuaBridge stage_preview keeps staged count equal to applied builds",
          "[bridge][lua][preview]") {
  LuaBridge bridge;
  const std::string build_hex = "04340001";  // codec v4, WorldBuildProposal (type 52)
  const std::string build_hex_2 = "04340002";

  // Ten hover/drag previews on thread 10 must not increment `staged`.
  for (int i = 0; i < 10; ++i) {
    CHECK(bridge.handle_ipc("cmd.stage_preview:52:" + build_hex, 10) == "OK");
  }
  CHECK(bridge.stats().staged == 0);
  CHECK(bridge.stats().stage_previews == 10);
  CHECK(bridge.stats().stage_consumed == 0);

  // Clearing without clicking leaves staged == 0.
  CHECK(bridge.handle_ipc("cmd.clear", 10) == "OK");
  CHECK_FALSE(bridge.take_staged_cmd(10, 52).has_value());
  CHECK(bridge.stats().staged == 0);
  CHECK(bridge.stats().stage_consumed == 0);

  // One road: 9 previews + click (take_staged_cmd) + 1 post-click preview + proposalApply clear
  // yields staged == 1, consumed == 1.
  for (int i = 0; i < 9; ++i) {
    CHECK(bridge.handle_ipc("cmd.stage_preview:52:" + build_hex, 10) == "OK");
  }
  const auto taken = bridge.take_staged_cmd(10, 52);
  REQUIRE(taken.has_value());
  CHECK(taken->size() == 4);
  CHECK(bridge.handle_ipc("cmd.stage_preview:52:" + build_hex_2, 10) == "OK");
  CHECK(bridge.handle_ipc("cmd.clear", 10) == "OK");
  CHECK(bridge.stats().staged == 1);
  CHECK(bridge.stats().stage_consumed == 1);

  // Committed stage_cmd (e.g., proposalPrepareForApply) takes precedence over a preview and clears
  // the stale preview on consumption.
  CHECK(bridge.handle_ipc("cmd.stage_preview:52:" + build_hex, 10) == "OK");
  CHECK(bridge.handle_ipc("cmd.stage:52:" + build_hex_2, 10) == "OK");
  const auto committed = bridge.take_staged_cmd(10, 52);
  REQUIRE(committed.has_value());
  CHECK((*committed)[3] == 2);
  CHECK_FALSE(bridge.take_staged_cmd(10, 52).has_value());
  CHECK(bridge.stats().staged == 2);
  CHECK(bridge.stats().stage_consumed == 2);
}

namespace {

std::string state_report_request(const std::string& epoch, const std::string& tail = ":5:7:9") {
  return "cmd.state_report:" + epoch + ":00000000000000aa:00000000000000bb:00000000000000cc" + tail;
}

}  // namespace

TEST_CASE("cmd.state_want and cmd.state_report are off unless world_sums is on",
          "[bridge][lua_bridge][world_sums]") {
  LuaBridge off;
  CHECK(off.handle_ipc("cmd.state_want", 1) == "OFF");
  CHECK(off.handle_ipc(state_report_request("1"), 1) == "OFF");
  CHECK(off.world_report_source() == nullptr);
  CHECK_FALSE(lua_bridge_config_from(BridgeConfig{}).world_sums);
}

TEST_CASE("the world clock lane needs both world_sums and world_sums_guard (D-157)",
          "[bridge][lua_bridge][world_sums]") {
  BridgeConfig cfg;
  cfg.world_sums_guard = true;
  CHECK_FALSE(LuaBridge(lua_bridge_config_from(cfg)).world_sums_guard_enabled());
  cfg.world_sums = true;
  CHECK(lua_bridge_config_from(cfg).world_sums_guard);
  CHECK(LuaBridge(lua_bridge_config_from(cfg)).world_sums_guard_enabled());
  cfg.world_sums_guard = false;
  CHECK_FALSE(LuaBridge(lua_bridge_config_from(cfg)).world_sums_guard_enabled());
}

TEST_CASE("the Lua side is asked to read the world only when paused, idle and quiet",
          "[bridge][lua_bridge][world_sums]") {
  std::uint64_t now = 10'000;
  BridgeConfig cfg;
  cfg.world_sums = true;
  LuaBridge bridge(lua_bridge_config_from(cfg), [&now]() { return now; });
  REQUIRE(bridge.world_report_source() != nullptr);

  // Not paused: nothing to read.
  CHECK(bridge.handle_ipc("cmd.state_want", 1) == "NONE");
  bridge.set_paused(true);
  // Paused, but a job is queued (the game is about to change): nothing to read.
  mf3::sync::ReplayJob job;
  job.tick = 3;
  job.cmd_data = *hex_decode(kEntitySetNameHex, 4096);
  const auto id = bridge.enqueue_replay(job);
  REQUIRE(id.has_value());
  now += 5000;
  CHECK(bridge.handle_ipc("cmd.state_want", 1) == "NONE");
  const auto polled = bridge.poll_replay("gui");
  REQUIRE(polled.has_value());
  CHECK(bridge.handle_ipc("cmd.state_want", 1) == "NONE");  // in flight
  CHECK(bridge.ack_replay(polled->job_id, true));
  CHECK(bridge.handle_ipc("cmd.state_want", 1) == "NONE");  // the ack just happened: not quiet
  now += 999;
  CHECK(bridge.handle_ipc("cmd.state_want", 1) == "NONE");
  now += 1;
  const std::string want = bridge.handle_ipc("cmd.state_want", 1);
  REQUIRE(want.starts_with("WANT:"));
  const std::string epoch = want.substr(5);

  // The same state is asked for once.
  CHECK(bridge.handle_ipc("cmd.state_want", 1) == "NONE");

  // A report is taken for the epoch it was asked for and nothing else.
  CHECK(bridge.handle_ipc(state_report_request("0"), 1) == "ERR:stale");
  CHECK(bridge.handle_ipc(state_report_request(epoch, ":5:7"), 1) == "ERR:bad_report");
  CHECK(bridge.handle_ipc(state_report_request(epoch, ":5:7:9:1"), 1) == "ERR:bad_report");
  CHECK(bridge.handle_ipc("cmd.state_report:" + epoch + ":zz:1:2:3:4:5", 1) == "ERR:bad_report");
  CHECK_FALSE(bridge.world_report_source()->settled_report().has_value());
  CHECK(bridge.handle_ipc(state_report_request(epoch), 1) == "OK");

  const auto report = bridge.world_report_source()->settled_report();
  REQUIRE(report.has_value());
  CHECK(report->money == 0xaa);
  CHECK(report->edges == 0xbb);
  CHECK(report->nodes == 0xcc);
  CHECK(report->accounts == 5);
  CHECK(report->edge_count == 7);
  CHECK(report->node_count == 9);

  // A command that runs (or any new replay job) makes the report stale; a clear forgets it.
  bridge.note_world_activity();
  CHECK_FALSE(bridge.world_report_source()->settled_report().has_value());
  now += 1000;
  const std::string again = bridge.handle_ipc("cmd.state_want", 1);
  REQUIRE(again.starts_with("WANT:"));
  CHECK(bridge.handle_ipc(state_report_request(again.substr(5)), 1) == "OK");
  REQUIRE(bridge.world_report_source()->settled_report().has_value());
  bridge.clear_pending();
  CHECK_FALSE(bridge.world_report_source()->settled_report().has_value());

  // The pause ending makes it stale as well.
  now += 1000;
  const std::string third = bridge.handle_ipc("cmd.state_want", 1);
  REQUIRE(third.starts_with("WANT:"));
  CHECK(bridge.handle_ipc(state_report_request(third.substr(5)), 1) == "OK");
  bridge.set_paused(false);
  CHECK_FALSE(bridge.world_report_source()->settled_report().has_value());
}
