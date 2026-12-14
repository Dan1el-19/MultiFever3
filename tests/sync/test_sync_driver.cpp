// End-to-end tests of SyncDriver: two peers (host + client) over the in-memory
// network, each with its own fake game; a single host with record / replay.

#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <memory>

#include "fakes.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "mf3/sync/command_gate.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/peer_ports.hpp"
#include "mf3/sync/sync_driver.hpp"
#include "mf3/sync/world_sums.hpp"

using namespace mf3::sync;
using namespace mf3::sync::test;
using namespace mf3::net;
using mf3::core::BundleCmd;
using mf3::core::CmdKind;
using mf3::core::CmdRejectReason;
using mf3::core::Errc;
using mf3::core::Hash256;
using mf3::core::Tick;

namespace {

Hash256 hash_of(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 13U + i);
  }
  return h;
}

HostConfig host_cfg() {
  HostConfig c;
  c.game_build = 40444;
  c.mf3_version = 0x00010000U;
  c.hook_set_sha256 = hash_of(1);
  c.mod_set_sha256 = hash_of(2);
  c.save_sha256 = hash_of(3);
  c.world_session_nonce = 77;
  c.input_delay_ticks = 2;
  c.max_lead_ticks = 6;
  c.state_sum_interval_ticks = 5;
  c.tick_rate_hz = 5;
  return c;
}

ClientConfig client_cfg() {
  ClientConfig c;
  c.game_build = 40444;
  c.mf3_version = 0x00010000U;
  c.hook_set_sha256 = hash_of(1);
  c.mod_set_sha256 = hash_of(2);
  c.save_sha256 = hash_of(3);
  c.player_name = "Bob";
  return c;
}

// One peer's game side: fake game, encoder, gate, recorder and driver.
struct Side {
  FakeGame game;
  FakeEncoder encoder;
  CommandGate gate{encoder, nullptr};
  FlightRecorder recorder{77, 0};
  ICommandExecutor* executor = nullptr;  // default: `game`
  IStateSampler* sampler = nullptr;      // default: `game`
  SyncConfig config;                     // default: SyncConfig{}
  std::unique_ptr<SyncDriver> driver;
  std::vector<SyncEvent> events;
  std::uint64_t next_addr = 0x10000;

  // The player does something in the game: the hook sees it.
  Verdict player_action(std::uint8_t type, Encoded encoded) {
    const std::uint64_t addr = next_addr;
    next_addr += 0x1000;
    put_command(addr, type);
    encoder.prepared.erase(addr);
    encoder.prepared.emplace(addr, std::move(encoded));
    return gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read);
  }
  Verdict build(std::uint8_t variant, std::uint64_t token = 0) {
    return player_action(
        24, EncodedCommand{
                .kind = CmdKind::ApiCmd, .data = {1, variant}, .bbox = {}, .local_token = token});
  }
  Verdict speed(std::int64_t speedup, std::uint64_t token = 0) {
    return player_action(17, EncodedSpeed{.speedup = speedup, .local_token = token});
  }

  void collect() {
    for (auto& e : driver->take_events()) {
      events.push_back(std::move(e));
    }
  }
  template <class T>
  [[nodiscard]] const T* find() const {
    for (const auto& e : events) {
      if (const auto* p = std::get_if<T>(&e)) {
        return p;
      }
    }
    return nullptr;
  }
  template <class T>
  [[nodiscard]] std::size_t count() const {
    std::size_t n = 0;
    for (const auto& e : events) {
      n += std::holds_alternative<T>(e) ? 1 : 0;
    }
    return n;
  }
};

struct Rig {
  InMemoryNetwork net;
  std::unique_ptr<LockstepHost> host;
  std::unique_ptr<LockstepClient> client;
  Side h;
  Side c;
  bool with_client;

  explicit Rig(HostConfig hc = host_cfg(), bool with_client_ = true,
               const std::function<void(Side&, Side&)>& configure = {})
      : with_client(with_client_) {
    if (configure) {
      configure(h, c);
    }
    host = std::make_unique<LockstepHost>(hc);
    h.driver = std::make_unique<SyncDriver>(
        std::make_unique<HostPort>(*host, hc.default_company_id, hc.tick_rate_hz,
                                   hc.state_sum_interval_ticks),
        h.gate, h.executor != nullptr ? *h.executor : h.game, h.game,
        h.sampler != nullptr ? *h.sampler : h.game, &h.recorder, h.config);
    if (with_client) {
      auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 20});
      client = std::make_unique<LockstepClient>(std::move(cs), client_cfg());
      REQUIRE(host->accept_connection(std::move(hs), net.now_ms()).has_value());
      REQUIRE(client->start(net.now_ms()).has_value());
      c.driver = std::make_unique<SyncDriver>(std::make_unique<ClientPort>(*client), c.gate,
                                              c.executor != nullptr ? *c.executor : c.game, c.game,
                                              c.sampler != nullptr ? *c.sampler : c.game,
                                              &c.recorder, c.config);
      for (int i = 0; i < 50 && client->state() != ClientState::LoadingSave; ++i) {
        step(10, false);
      }
      REQUIRE(client->state() == ClientState::LoadingSave);
      REQUIRE(client->notify_save_loaded(hc.save_sha256, true).has_value());
      for (int i = 0; i < 50 && client->state() != ClientState::Running; ++i) {
        step(10, false);
      }
      REQUIRE(client->state() == ClientState::Running);
      c.driver->begin();
    }
    h.driver->begin();
  }

  // Advances virtual time by `ms` and pumps both sides (drivers only when asked).
  void step(mf3::net::TimeMs ms, bool drivers = true) {
    net.advance_by(ms);
    const auto now = net.now_ms();
    if (drivers) {
      h.driver->pump(now);
    } else {
      host->poll(now);
    }
    for (auto& ev : host->take_events()) {
      h.driver->observe(ev);
    }
    if (with_client) {
      if (drivers) {
        c.driver->pump(now);
      } else {
        client->poll(now);
      }
      for (auto& ev : client->take_events()) {
        c.driver->observe(ev);
      }
    }
    h.collect();
    if (with_client) {
      c.collect();
    }
  }

  void run(int steps, mf3::net::TimeMs ms = 10) {
    for (int i = 0; i < steps; ++i) {
      step(ms);
    }
  }
};

}  // namespace

TEST_CASE("both peers execute the same commands on the same ticks", "[sync][driver]") {
  Rig rig;
  rig.h.game.polls_per_step = 1;  // stepping takes a moment on the host
  rig.c.game.polls_per_step = 2;

  // Players act in the game; the hook suppresses, nothing happens before the bundle.
  CHECK(rig.h.build(1, 100) == Verdict::Suppress);
  CHECK(rig.c.build(2, 200) == Verdict::Suppress);
  CHECK(rig.c.game.entities == 10);
  CHECK(rig.h.game.entities == 10);

  rig.run(900);

  REQUIRE(rig.h.driver->last_completed_tick().has_value());
  REQUIRE(rig.c.driver->last_completed_tick().has_value());
  CHECK(*rig.h.driver->last_completed_tick() > 30);
  CHECK(rig.h.game.entities == 12);
  CHECK(rig.h.game.same_world_as(rig.c.game) ==
        (*rig.h.driver->last_completed_tick() == *rig.c.driver->last_completed_tick()));
  // Same commands at the same ticks everywhere.
  CHECK(rig.h.game.exec_ticks == rig.c.game.exec_ticks);
  CHECK(rig.h.game.exec_ticks.size() == 2);
  // The originators got their tokens back; the other side saw it as foreign.
  CHECK(rig.h.game.local_tokens_seen == std::vector<std::uint64_t>{100});
  CHECK(rig.c.game.local_tokens_seen == std::vector<std::uint64_t>{200});
  CHECK(rig.h.driver->state() == SyncState::Running);
  CHECK(rig.c.driver->state() == SyncState::Running);
  CHECK(rig.h.game.frozen);
  CHECK(rig.c.game.frozen);
}

TEST_CASE("report_executed names each command on both peers and the sender's wait (D-159)",
          "[sync][driver][timing]") {
  Rig rig(host_cfg(), true, [](Side& h, Side& c) {
    h.config.report_executed = true;
    c.config.report_executed = true;
  });
  CHECK(rig.c.build(2, 200) == Verdict::Suppress);
  rig.run(300);
  CHECK(rig.h.build(1, 100) == Verdict::Suppress);
  rig.run(300);

  const auto executed = [](const Side& side) {
    std::vector<CommandExecuted> out;
    for (const auto& e : side.events) {
      if (const auto* p = std::get_if<CommandExecuted>(&e)) {
        out.push_back(*p);
      }
    }
    return out;
  };
  const auto on_host = executed(rig.h);
  const auto on_client = executed(rig.c);
  REQUIRE(on_host.size() == 2);
  REQUIRE(on_client.size() == 2);
  for (std::size_t i = 0; i < 2; ++i) {
    // The same command on the same tick on both peers: the pairing key of the report.
    CHECK(on_host[i].tick == on_client[i].tick);
    CHECK(on_host[i].client_id == on_client[i].client_id);
    CHECK(on_host[i].client_seq == on_client[i].client_seq);
    CHECK(on_host[i].kind == CmdKind::ApiCmd);
    CHECK(on_host[i].ok);
    CHECK(on_client[i].ok);
    CHECK(on_host[i].local != on_client[i].local);
    // Only the sender knows how long it waited; it waited at least the input delay.
    const CommandExecuted& sender = on_host[i].local ? on_host[i] : on_client[i];
    const CommandExecuted& other = on_host[i].local ? on_client[i] : on_host[i];
    REQUIRE(sender.wait_ms.has_value());
    CHECK(*sender.wait_ms >= 2 * 200);  // input_delay_ticks = 2 at 5 Hz
    CHECK(*sender.wait_ms < 3000);
    CHECK_FALSE(other.wait_ms.has_value());
  }
  CHECK_FALSE(on_client[0].client_id == mf3::core::kHostClientId);
  CHECK(on_host[1].client_id == mf3::core::kHostClientId);
}

TEST_CASE("without report_executed no CommandExecuted is emitted", "[sync][driver][timing]") {
  Rig rig;
  CHECK(rig.h.build(1, 100) == Verdict::Suppress);
  rig.run(300);
  CHECK(rig.h.game.exec_ticks.size() == 1);
  CHECK(rig.h.count<CommandExecuted>() == 0);
  CHECK(rig.c.count<CommandExecuted>() == 0);
}

TEST_CASE("commands before begin() are refused with feedback", "[sync][driver]") {
  Rig rig(host_cfg(), false);
  // Lobby: a fresh driver that has not begun.
  Side lobby;
  HostConfig hc = host_cfg();
  LockstepHost host(hc);
  SyncDriver driver(std::make_unique<HostPort>(host, 1, 5, 5), lobby.gate, lobby.game, lobby.game,
                    lobby.game);
  lobby.gate.set_mode(GateMode::Intercept);
  CHECK(lobby.build(1, 9) == Verdict::Suppress);
  driver.pump(0);
  const auto events = driver.take_events();
  REQUIRE(events.size() == 1);
  const auto* rej = std::get_if<CommandRejected>(&events[0]);
  REQUIRE(rej != nullptr);
  CHECK(rej->local_token == 9);
  CHECK_FALSE(rej->by_host);
  CHECK(rej->local_error == Errc::OutOfOrder);
  CHECK(lobby.game.entities == 10);
  CHECK(driver.state() == SyncState::Lobby);
}

TEST_CASE("pause: ticks go on, the game does not step; unpause resumes", "[sync][driver]") {
  Rig rig;
  rig.run(60);
  const auto steps_before = rig.h.game.sim_steps;
  CHECK(steps_before > 0);

  CHECK(rig.h.speed(0) == Verdict::Suppress);  // the host player presses pause
  rig.run(100);
  const auto paused_steps = rig.h.game.sim_steps;
  rig.run(100);
  CHECK(rig.h.game.sim_steps == paused_steps);  // frozen while paused
  CHECK(rig.h.driver->last_completed_tick().value() > 0);

  // A command given in the pause still executes (on a paused tick).
  CHECK(rig.c.build(3) == Verdict::Suppress);
  rig.run(100);
  CHECK(rig.h.game.entities == 11);
  CHECK(rig.c.game.entities == 11);
  CHECK(rig.h.game.sim_steps == paused_steps);

  CHECK(rig.h.speed(2) == Verdict::Suppress);  // unpause at 2x
  rig.run(100);
  CHECK(rig.h.game.sim_steps > paused_steps);
  CHECK(rig.h.game.shown.front() == std::pair(false, std::uint8_t{1}));
  CHECK(rig.h.game.shown.back() == std::pair(false, std::uint8_t{2}));
  CHECK(rig.c.game.shown.back() == std::pair(false, std::uint8_t{2}));
  CHECK(rig.h.game.same_world_as(rig.c.game) ==
        (*rig.h.driver->last_completed_tick() == *rig.c.driver->last_completed_tick()));
}

TEST_CASE("pause with per-tick stepping: every paused tick runs one pause step, in order",
          "[sync][driver][tick_stepper]") {
  // D-161: a game that steps per tick (steps_idle_ticks) gets every paused tick as
  // begin_steps_at(tick, 0) and the driver waits for its pause step like for any other step.
  Rig rig(host_cfg(), true, [](Side& h, Side& c) {
    h.game.idle_ticks = true;
    c.game.idle_ticks = true;
    h.game.polls_per_step = 2;
    c.game.polls_per_step = 1;
  });
  rig.run(60);
  CHECK(rig.h.game.pause_steps == 0);  // running ticks have steps
  CHECK(rig.h.speed(0) == Verdict::Suppress);
  rig.run(200);
  const auto paused_steps = rig.h.game.sim_steps;
  CHECK(rig.h.game.pause_steps > 0);
  CHECK(rig.c.game.pause_steps > 0);
  CHECK(rig.h.game.pause_steps == rig.h.game.idle_at.size());
  for (std::size_t i = 1; i < rig.h.game.idle_at.size(); ++i) {
    CHECK(rig.h.game.idle_at[i] == rig.h.game.idle_at[i - 1] + 1);  // one per tick, no gaps
  }
  CHECK(rig.c.build(3) == Verdict::Suppress);  // commands still execute in the pause
  rig.run(100);
  CHECK(rig.h.game.entities == 11);
  CHECK(rig.c.game.entities == 11);
  CHECK(rig.h.game.sim_steps == paused_steps);
  CHECK(rig.h.speed(1) == Verdict::Suppress);
  rig.run(100);
  CHECK(rig.h.game.sim_steps > paused_steps);
}

TEST_CASE("the host's refusal reaches the UI of the client", "[sync][driver]") {
  auto hc = host_cfg();
  hc.sim_control_policy = SimControlPolicy::HostOnly;
  Rig rig(hc);
  rig.run(30);
  CHECK(rig.c.speed(4, 55) == Verdict::Suppress);
  rig.run(60);
  const auto* rej = rig.c.find<CommandRejected>();
  REQUIRE(rej != nullptr);
  CHECK(rej->local_token == 55);
  CHECK(rej->by_host);
  CHECK(rej->host_reason == CmdRejectReason::PermissionDenied);
  CHECK(rig.h.game.shown.back().second == 1);
}

TEST_CASE("a speed without protocol mapping is dropped with a diagnostic", "[sync][driver]") {
  Rig rig;
  rig.run(20);
  CHECK(rig.c.speed(8) == Verdict::Suppress);
  rig.run(20);
  const auto* dropped = rig.c.find<CommandDropped>();
  REQUIRE(dropped != nullptr);
  CHECK(dropped->drop.reason == DropReason::UnsupportedSpeed);
}

TEST_CASE("an executor failure on one peer only is caught as a desync", "[sync][driver]") {
  Rig rig;
  rig.run(20);
  // The client's executor cannot replay this one ("factory missing"), the host's can.
  struct Flaky final : ICommandExecutor {
    FakeGame& game;
    explicit Flaky(FakeGame& g) : game(g) {}
    mf3::core::Result<void> execute(const BundleCmd& cmd, const ExecContext& ctx) override {
      if (!cmd.cmd_data.empty() && cmd.cmd_data[0] == 3 && cmd.cmd_data[1] == 5) {
        return mf3::core::fail(Errc::NotFound);
      }
      return game.execute(cmd, ctx);
    }
  };
  Flaky flaky(rig.c.game);
  rig.c.driver = std::make_unique<SyncDriver>(std::make_unique<ClientPort>(*rig.client), rig.c.gate,
                                              flaky, rig.c.game, rig.c.game, &rig.c.recorder);
  rig.c.driver->begin();

  // Variant 3 changes nothing in the fake world: only the exec digest can notice.
  CHECK(rig.h.player_action(24, EncodedCommand{.kind = CmdKind::ApiCmd,
                                               .data = {3, 5},
                                               .bbox = {},
                                               .local_token = 0}) == Verdict::Suppress);
  rig.run(600);

  CHECK(rig.c.count<ExecFailed>() == 1);
  const auto* h = rig.h.find<Halted>();
  REQUIRE(h != nullptr);
  CHECK(h->reason == HaltReason::Desync);
  CHECK(h->lane == kLaneExecDigest);
  CHECK(rig.h.driver->state() == SyncState::Halted);
  // The black box names the tick and the lane.
  REQUIRE(rig.h.recorder.desync().has_value());
  CHECK(rig.h.recorder.format_text().find("DESYNC at tick") != std::string::npos);
}

TEST_CASE("a divergent game state is caught by the lane sums", "[sync][driver]") {
  Rig rig;
  rig.run(20);
  rig.c.game.skew = 123;  // one-off skew of the client's balance at its first command
  CHECK(rig.h.build(1) == Verdict::Suppress);
  rig.run(600);
  const auto* h = rig.h.find<Halted>();
  REQUIRE(h != nullptr);
  CHECK(h->reason == HaltReason::Desync);
  CHECK(h->lane == kLaneFinance);  // the lowest diverging lane is named
  const auto* c = rig.c.find<Halted>();
  REQUIRE(c != nullptr);
  CHECK(c->reason == HaltReason::Desync);
  // Both stopped stepping and froze.
  const auto steps = rig.h.game.sim_steps;
  rig.run(100);
  CHECK(rig.h.game.sim_steps == steps);
}

TEST_CASE("a lost client halts with Disconnected", "[sync][driver]") {
  Rig rig;
  rig.run(20);
  rig.client->disconnect();
  rig.run(20);
  const auto* c = rig.c.find<Halted>();
  REQUIRE(c != nullptr);
  CHECK(c->reason == HaltReason::Disconnected);
}

TEST_CASE("record on one machine, replay on the same save reproduces every sum",
          "[sync][driver][replay]") {
  // Session of the host alone: commands, a pause, a speed change.
  Rig rig(host_cfg(), false);
  rig.run(20);
  CHECK(rig.h.build(1) == Verdict::Suppress);
  rig.run(150);
  CHECK(rig.h.speed(4) == Verdict::Suppress);
  CHECK(rig.h.build(2) == Verdict::Suppress);
  rig.run(200);
  CHECK(rig.h.speed(0) == Verdict::Suppress);
  CHECK(rig.h.build(1) == Verdict::Suppress);
  rig.run(200);
  CHECK(rig.h.speed(1) == Verdict::Suppress);
  rig.run(300);
  REQUIRE(rig.h.driver->state() == SyncState::Running);

  const auto bytes = rig.h.recorder.serialize();
  REQUIRE(bytes.has_value());
  auto log = FlightRecorder::deserialize(*bytes);
  REQUIRE(log.has_value());
  const auto recorded_ticks = log->records().size();
  REQUIRE(recorded_ticks > 20);

  // Replay on a fresh world: same initial state, no network.
  const auto replay = [&](bool tamper) {
    Side r;
    auto port = std::make_unique<ReplayPort>(*log);
    auto* port_raw = port.get();
    r.driver =
        std::make_unique<SyncDriver>(std::move(port), r.gate, r.game, r.game, r.game, nullptr);
    r.driver->begin();
    if (tamper) {
      r.game.skew = 1;
    }
    for (int i = 0; i < 1000 && !port_raw->finished() && r.driver->state() == SyncState::Running;
         ++i) {
      r.driver->pump(static_cast<mf3::net::TimeMs>(i));
    }
    r.collect();
    struct Result {
      std::size_t ticks;
      std::size_t sums;
      std::optional<Halted> halted;
      FakeGame game;
    };
    std::optional<Halted> halted;
    if (const auto* h = r.find<Halted>()) {
      halted = *h;
    }
    return Result{port_raw->ticks_replayed(), port_raw->sums_checked(), halted, std::move(r.game)};
  };

  const auto good = replay(false);
  CHECK(good.ticks == recorded_ticks - 0);
  CHECK(good.sums >= 8);
  CHECK_FALSE(good.halted.has_value());
  CHECK(good.game.same_world_as(rig.h.game));

  const auto bad = replay(true);
  REQUIRE(bad.halted.has_value());
  CHECK(bad.halted->reason == HaltReason::Desync);
  CHECK(bad.halted->lane != 0);
  CHECK(bad.ticks < recorded_ticks);
}

TEST_CASE("replay refuses player input", "[sync][driver][replay]") {
  FlightRecorder log(77, 0);
  mf3::core::TickBundle b;
  b.world_session_nonce = 77;
  for (Tick t = 0; t < 3; ++t) {
    b.target_tick = b.granted_tick = t;
    log.record_tick(b);
  }
  Side r;
  r.driver = std::make_unique<SyncDriver>(std::make_unique<ReplayPort>(log), r.gate, r.game, r.game,
                                          r.game);
  r.driver->begin();
  CHECK(r.build(1, 4) == Verdict::Suppress);  // still suppressed: no local execution
  r.driver->pump(0);
  r.collect();
  const auto* rej = r.find<CommandRejected>();
  REQUIRE(rej != nullptr);
  CHECK(rej->local_token == 4);
  CHECK(r.game.entities == 10);
}

TEST_CASE("SyncDriver calls show_sim_state_at with bundle tick and coalesces duplicate speeds",
          "[sync][driver][sim_control]") {
  // Fake IPeerPort to count exact submit_pause vs submit_speed calls and feed deterministic
  // bundles.
  struct SpeedProbePort final : public IPeerPort {
    std::vector<bool> pauses;
    std::vector<std::uint8_t> speeds;
    std::vector<mf3::core::TickBundle> bundles;
    std::size_t next_idx = 0;

    void poll(TimeMs) override {}
    [[nodiscard]] bool ready() const override { return true; }
    [[nodiscard]] std::optional<HaltReason> halted() const override { return std::nullopt; }
    [[nodiscard]] mf3::core::ClientId self_id() const override { return 0; }
    [[nodiscard]] mf3::core::CompanyId company() const override { return 1; }
    mf3::core::Result<std::uint64_t> submit_command(mf3::core::CompanyId,
                                                    mf3::net::OpaqueCommand) override {
      return std::uint64_t{0};
    }
    mf3::core::Result<std::uint64_t> submit_pause(bool paused) override {
      pauses.push_back(paused);
      return std::uint64_t{0};
    }
    mf3::core::Result<std::uint64_t> submit_speed(std::uint8_t speed) override {
      speeds.push_back(speed);
      return std::uint64_t{0};
    }
    [[nodiscard]] bool can_step(TimeMs) override { return next_idx < bundles.size(); }
    mf3::core::Result<mf3::core::TickBundle> begin_step(TimeMs) override {
      return bundles[next_idx++];
    }
    [[nodiscard]] bool sums_due(mf3::core::Tick) const override { return false; }
    mf3::core::Result<void> report_sums(mf3::core::Tick,
                                        std::vector<mf3::core::SumEntry>) override {
      return {};
    }
  };

  auto owned_port = std::make_unique<SpeedProbePort>();
  SpeedProbePort* port = owned_port.get();
  port->bundles.push_back(mf3::core::TickBundle{
      .target_tick = 0, .granted_tick = 0, .paused = false, .sim_speed = 1, .cmds = {}});

  FakeGame game;
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  SyncConfig cfg;
  cfg.speed_dedupe_ms = 1000;
  SyncDriver driver(std::move(owned_port), gate, game, game, game, nullptr, cfg);
  driver.begin();

  // Deliver tick 0 so shown_state_ becomes {false, 1}.
  driver.pump(100);
  REQUIRE(game.shown_at.size() == 1);
  CHECK(game.shown_at[0].tick == 0);
  CHECK_FALSE(game.shown_at[0].paused);
  CHECK(game.shown_at[0].speed == 1);

  const auto push_speed = [&](std::uint64_t addr, std::int64_t speedup) {
    put_command(addr, 17);
    enc.prepared[addr] = EncodedSpeed{.speedup = speedup, .local_token = 0};
    REQUIRE(gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read) == Verdict::Suppress);
  };

  // While unpaused, requesting speed 2x three times within 1s sends ONLY ONE submit_speed(2)
  // and zero submit_pause calls!
  push_speed(0x20001, 2);
  push_speed(0x20002, 2);
  driver.pump(200);
  push_speed(0x20003, 2);
  driver.pump(900);
  CHECK(port->pauses.empty());
  REQUIRE(port->speeds.size() == 1);
  CHECK(port->speeds[0] == 2);

  // After 1000ms window expires, identical speed is allowed again; and changing to pause(0) works
  // immediately.
  port->bundles.push_back(mf3::core::TickBundle{
      .target_tick = 1, .granted_tick = 1, .paused = false, .sim_speed = 2, .cmds = {}});
  push_speed(0x20004, 2);
  driver.pump(1200);
  REQUIRE(port->speeds.size() == 2);

  port->bundles.push_back(mf3::core::TickBundle{
      .target_tick = 2, .granted_tick = 2, .paused = true, .sim_speed = 2, .cmds = {}});
  push_speed(0x20005, 0);
  driver.pump(1250);
  REQUIRE(port->pauses.size() == 1);
  CHECK(port->pauses[0] == true);
  REQUIRE(game.shown_at.size() == 3);
  CHECK(game.shown_at[1].tick == 1);
  CHECK(game.shown_at[1].speed == 2);
  CHECK(game.shown_at[2].tick == 2);
  CHECK(game.shown_at[2].paused);
}

// ---- world sums (D-112): road network and balances, with the real book, executor and sampler ----

namespace {

std::uint64_t digest_of(const std::vector<std::uint64_t>& words) {
  std::uint64_t h = 14695981039346656037ULL;
  for (const std::uint64_t w : words) {
    h = (h ^ w) * 1099511628211ULL;
  }
  return h == 0 ? 1 : h;
}

// What the Lua side would read from a fake game.
WorldReport read_world(const FakeGame& g) {
  std::vector<std::uint64_t> edges{g.roads.size()};
  std::vector<std::uint64_t> nodes{g.roads.size() + 1};
  for (const std::uint8_t r : g.roads) {
    edges.push_back(r);
    nodes.push_back(r * 2U);
    nodes.push_back(r * 2U + 1U);
  }
  // The fake's income per simulated step is left out: a paused game earns nothing, and the
  // reader runs at different moments on the two peers.
  const std::int64_t balance = g.balance - static_cast<std::int64_t>(g.sim_steps) * 10;
  return WorldReport{.money = digest_of({static_cast<std::uint64_t>(balance)}),
                     .edges = digest_of(edges),
                     .nodes = digest_of(nodes),
                     .accounts = 1,
                     .edge_count = static_cast<std::uint32_t>(g.roads.size()),
                     .node_count = static_cast<std::uint32_t>(g.roads.size() * 2 + 1)};
}

// The sim-tick lane only: the fake game's own finance lane would hide the world lanes.
struct SimTickOnly final : IStateSampler {
  explicit SimTickOnly(FakeGame& g) : game(g) {}
  FakeGame& game;
  std::vector<mf3::core::SumEntry> sample(Tick) override {
    return {{.sum_id = kLaneSimTick, .value = game.sim_steps}};
  }
};

// One peer's world-sum wiring: book + activity executor + sampler around its fake game.
struct WorldWiring {
  explicit WorldWiring(Side& side, bool& paused, mf3::sync::TimeMs& now)
      : book([&paused,
              &now]() { return WorldSettle{.paused = paused, .queue_idle = true, .now = now}; },
             30),
        activity(side.game, book, [&now]() { return now; }),
        inner(side.game),
        sampler(inner, &book, [this](std::string_view line) { log.emplace_back(line); }) {
    side.executor = &activity;
    side.sampler = &sampler;
  }
  // What mf3_world_sums.lua does when the bridge asks.
  void read(const FakeGame& g) {
    if (const auto epoch = book.want()) {
      auto report = read_world(g);
      report.epoch = *epoch;
      static_cast<void>(book.accept(report));
    }
  }
  WorldReportBook book;
  ActivityExecutor activity;
  SimTickOnly inner;
  WorldSumSampler sampler;
  std::vector<std::string> log;
};

struct WorldRig {
  bool paused = true;
  mf3::sync::TimeMs now = 0;
  bool h_paused = true;
  bool c_paused = true;
  std::unique_ptr<WorldWiring> hw;
  std::unique_ptr<WorldWiring> cw;
  Rig rig;

  WorldRig()
      : rig(host_cfg(), true, [this](Side& h, Side& c) {
          hw = std::make_unique<WorldWiring>(h, h_paused, now);
          cw = std::make_unique<WorldWiring>(c, c_paused, now);
        }) {}

  void run(int steps) {
    for (int i = 0; i < steps; ++i) {
      rig.step(10);
      now = rig.net.now_ms();
      hw->read(rig.h.game);
      cw->read(rig.c.game);
    }
  }
};

}  // namespace

TEST_CASE("world sums: equal worlds after a build on one side raise no desync", "[sync][world]") {
  WorldRig w;
  w.run(20);
  CHECK(w.rig.h.build(1, 0) == Verdict::Suppress);
  w.rig.h.player_action(
      24, EncodedCommand{.kind = CmdKind::ApiCmd, .data = {6, 7}, .bbox = {}, .local_token = 0});
  w.run(900);
  CHECK(w.rig.h.find<Halted>() == nullptr);
  CHECK(w.rig.c.find<Halted>() == nullptr);
  CHECK(w.rig.h.game.roads == std::set<std::uint8_t>{7});
  CHECK(w.rig.c.game.roads == std::set<std::uint8_t>{7});
  CHECK(w.hw->sampler.sampled_ticks() > 3);
  CHECK(w.rig.h.driver->state() == SyncState::Running);
}

TEST_CASE("world sums: a road the joiner did not build is a desync on road_edges",
          "[sync][world]") {
  WorldRig w;
  w.run(20);
  w.rig.c.game.drop_roads = true;  // the replay failed on the joiner, success was reported
  w.rig.h.player_action(
      24, EncodedCommand{.kind = CmdKind::ApiCmd, .data = {6, 7}, .bbox = {}, .local_token = 0});
  w.run(900);
  const auto* h = w.rig.h.find<Halted>();
  REQUIRE(h != nullptr);
  CHECK(h->reason == HaltReason::Desync);
  // The balances differ too (the host paid, so did the joiner); the lowest diverging lane is
  // named, and here only the network differs.
  CHECK(h->lane == kLaneRoadEdges);
  CHECK(std::string(lane_name(h->lane)) == "road_edges");
  REQUIRE(w.rig.h.recorder.desync().has_value());
}

TEST_CASE("world sums: a balance that differs on one side is a desync on finance",
          "[sync][world]") {
  WorldRig w;
  w.run(20);
  w.rig.c.game.skew = 48081;
  w.rig.h.player_action(
      24, EncodedCommand{.kind = CmdKind::ApiCmd, .data = {6, 7}, .bbox = {}, .local_token = 0});
  w.run(900);
  const auto* h = w.rig.h.find<Halted>();
  REQUIRE(h != nullptr);
  CHECK(h->reason == HaltReason::Desync);
  CHECK(h->lane == kLaneFinance);
}

TEST_CASE("world sums: while the game runs the lanes are skipped and nothing is flagged",
          "[sync][world]") {
  WorldRig w;
  w.h_paused = false;
  w.c_paused = false;
  w.run(20);
  w.rig.c.game.drop_roads = true;
  w.rig.h.player_action(
      24, EncodedCommand{.kind = CmdKind::ApiCmd, .data = {6, 7}, .bbox = {}, .local_token = 0});
  w.run(600);
  CHECK(w.rig.h.find<Halted>() == nullptr);
  CHECK(w.hw->sampler.sampled_ticks() == 0);
  CHECK(w.hw->sampler.unsampled_ticks() > 3);
  // Paused and settled again: the difference is found.
  w.h_paused = true;
  w.c_paused = true;
  w.run(900);
  const auto* h = w.rig.h.find<Halted>();
  REQUIRE(h != nullptr);
  CHECK(h->lane == kLaneRoadEdges);
}

TEST_CASE("world sums: a peer that is not settled does not cause a false desync", "[sync][world]") {
  WorldRig w;
  w.run(20);
  w.c_paused = false;  // the joiner has not paused yet: it reports the lanes as unsampled
  w.rig.h.player_action(
      24, EncodedCommand{.kind = CmdKind::ApiCmd, .data = {6, 7}, .bbox = {}, .local_token = 0});
  w.rig.c.game.drop_roads = true;
  w.run(600);
  CHECK(w.rig.h.find<Halted>() == nullptr);
  CHECK(w.rig.c.find<Halted>() == nullptr);
}
