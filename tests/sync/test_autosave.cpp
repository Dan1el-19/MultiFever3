// Synchronised autosave (docs/AUTOSAVE_DESIGN.md P1): the controller on its own, the gate's
// verdict on GameSave, and two peers saving the same world at the same tick.

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <optional>
#include <vector>

#include "fakes.hpp"
#include "mf3/core/cmd/save_now.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "mf3/sync/autosave.hpp"
#include "mf3/sync/command_gate.hpp"
#include "mf3/sync/peer_ports.hpp"
#include "mf3/sync/sync_driver.hpp"

using namespace mf3::sync;
using namespace mf3::sync::test;
using namespace mf3::net;
using mf3::core::BundleCmd;
using mf3::core::CmdKind;
using mf3::core::Errc;
using mf3::core::Hash256;
using mf3::core::SaveNowPayload;
using mf3::core::Tick;
using mf3::core::TickBundle;

namespace {

struct WorldSnapshot {
  std::uint64_t sim_steps = 0;
  std::int64_t balance = 0;
  std::uint64_t entities = 0;
  std::uint64_t cmd_hash = 0;
  friend bool operator==(const WorldSnapshot&, const WorldSnapshot&) = default;
};

struct FakeWriter final : IAutosaveWriter {
  const FakeGame* game = nullptr;
  bool idle = true;
  bool refuse = false;
  bool fail_save = false;
  int polls_to_finish = 0;  // poll() answers Running this many times
  int left = 0;
  bool running = false;
  std::vector<AutosaveJob> began;
  std::vector<WorldSnapshot> snapshots;
  std::vector<std::uint64_t> released;  // the game's own held commands run (experimental mode)
  std::vector<std::uint64_t> dropped;   // the game's own held commands forgotten (default)
  int game_busy_polls = 0;              // game_save_busy() answers true this many times
  int cancels = 0;
  int finished = 0;

  [[nodiscard]] bool replay_idle() const override { return idle; }
  mf3::core::Result<void> begin(const AutosaveJob& job) override {
    began.push_back(job);
    if (game != nullptr) {
      snapshots.push_back({game->sim_steps, game->balance, game->entities, game->cmd_hash});
    }
    if (refuse) {
      return mf3::core::fail(Errc::BadValue);
    }
    running = true;
    left = polls_to_finish;
    return {};
  }
  SaveProgress poll() override {
    if (left > 0) {
      --left;
      return SaveProgress::Running;
    }
    running = false;
    ++finished;
    return fail_save ? SaveProgress::Failed : SaveProgress::Done;
  }
  void cancel() noexcept override {
    ++cancels;
    running = false;
  }
  void release_game_save(std::uint64_t token) noexcept override { released.push_back(token); }
  void drop_game_save(std::uint64_t token) noexcept override { dropped.push_back(token); }
  bool game_save_busy() override {
    if (game_busy_polls > 0) {
      --game_busy_polls;
      return true;
    }
    return false;
  }
};

BundleCmd save_cmd(SaveNowPayload p, mf3::core::ClientId from = 0) {
  return BundleCmd{.acting_company_id = 1,
                   .client_id = from,
                   .client_seq = 1,
                   .cmd_kind = CmdKind::SaveNow,
                   .cmd_data = mf3::core::encode_save_now(p)};
}

TickBundle bundle(Tick tick, bool paused, std::size_t commands = 0) {
  TickBundle b;
  b.target_tick = tick;
  b.granted_tick = tick;
  b.paused = paused;
  b.cmds.assign(commands, BundleCmd{.cmd_kind = CmdKind::ApiCmd, .cmd_data = {1, 1}});
  return b;
}

std::vector<AutosaveEvent> events_of(AutosaveController& c) { return c.take_events(); }

}  // namespace

TEST_CASE("host plans an order only when something changed and not too often", "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(writer, AutosaveConfig{.min_gap_ms = 1000});

  SECTION("nothing ran yet: skipped as no_changes") {
    const auto d = c.plan_order(0, true);
    CHECK_FALSE(d.submit);
    CHECK(d.reason == SkipReason::NoChanges);
    const auto ev = events_of(c);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].outcome == AutosaveOutcome::Skipped);
    CHECK(ev[0].reason == SkipReason::NoChanges);
  }
  SECTION("a paused tick without commands is no change; a running tick is") {
    c.note_bundle(bundle(1, true));
    CHECK(c.plan_order(0, true).reason == SkipReason::NoChanges);
    c.note_bundle(bundle(2, true, 1));  // a command in the pause counts
    CHECK(c.plan_order(0, true).submit);
  }
  SECTION("slots alternate, the sequence counts, orders closer than min_gap are skipped") {
    c.note_bundle(bundle(1, false));
    auto d = c.plan_order(100, true);
    REQUIRE(d.submit);
    CHECK(d.payload == SaveNowPayload{.slot = 1, .is_auto = true, .save_seq = 1});
    c.order_submitted(100, d.payload);
    CHECK(c.order_in_flight());
    CHECK(c.plan_order(200, true).reason == SkipReason::Busy);  // order not executed yet

    // The order comes back in a bundle and the save runs.
    c.note_bundle(bundle(3, false));
    REQUIRE(c.on_save_now(3, save_cmd(d.payload), true, 0).has_value());
    c.poll(300);
    c.poll(310);
    CHECK_FALSE(c.holds_tick());
    CHECK(c.activity() == 1);  // reset by the save: only the steps of its own tick are left

    c.note_bundle(bundle(4, false));
    CHECK(c.plan_order(900, true).reason == SkipReason::TooSoon);  // 800 ms after the order
    d = c.plan_order(1200, true);
    REQUIRE(d.submit);
    CHECK(d.payload == SaveNowPayload{.slot = 2, .is_auto = true, .save_seq = 2});
  }
  SECTION("a failed submit frees the planner") {
    c.note_bundle(bundle(1, false));
    const auto d = c.plan_order(0, true);
    REQUIRE(d.submit);
    c.order_submitted(0, d.payload);
    c.order_failed();
    CHECK_FALSE(c.order_in_flight());
  }
}

TEST_CASE("the controller counts every request of the game and remembers the last one",
          "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(writer);
  CHECK(c.requests() == 0);
  CHECK_FALSE(c.last_request().has_value());
  c.note_request(1000);
  c.note_request(61'000);
  CHECK(c.requests() == 2);
  CHECK(c.last_request() == 61'000);
  CHECK(events_of(c).empty());  // counting alone reports nothing
}

TEST_CASE("a SaveNow holds the tick until the save is over", "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(
      writer, AutosaveConfig{
                  .drain_timeout_ms = 100, .save_timeout_ms = 500, .release_game_command = true});
  const SaveNowPayload p{.slot = 2, .is_auto = true, .save_seq = 7};
  c.note_bundle(bundle(10, false));

  SECTION("saves, reports the time it took") {
    writer.polls_to_finish = 2;
    REQUIRE(c.on_save_now(10, save_cmd(p), true, 55).has_value());
    CHECK(c.holds_tick());
    c.poll(1000);  // begin + first poll: running
    CHECK(c.holds_tick());
    CHECK(writer.released.empty());  // the game's command must not run during our save
    c.poll(1100);
    CHECK(c.holds_tick());
    CHECK(writer.released.empty());
    c.poll(1250);
    CHECK_FALSE(c.holds_tick());
    REQUIRE(writer.began.size() == 1);
    CHECK(writer.began[0].what == p);
    CHECK(writer.began[0].tick == 10);
    CHECK(writer.began[0].local);
    CHECK(writer.began[0].local_token == 55);
    // The game's own command runs once the synchronised save is over (D-103), not before.
    CHECK(writer.released == std::vector<std::uint64_t>{55});
    const auto ev = events_of(c);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0] == AutosaveEvent{.outcome = AutosaveOutcome::Saved,
                                 .reason = SkipReason::None,
                                 .slot = 2,
                                 .save_seq = 7,
                                 .tick = 10,
                                 .elapsed_ms = 250});
  }
  SECTION("waits for the replay queue, then saves") {
    writer.idle = false;
    REQUIRE(c.on_save_now(10, save_cmd(p), false, 0).has_value());
    c.poll(0);
    c.poll(50);
    CHECK(c.holds_tick());
    CHECK(writer.began.empty());
    writer.idle = true;
    c.poll(60);
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.began.size() == 1);
    CHECK_FALSE(writer.began[0].local);
  }
  SECTION("replay queue that never drains skips the save and lets the game save instead") {
    writer.idle = false;
    REQUIRE(c.on_save_now(10, save_cmd(p), true, 9).has_value());
    c.poll(0);
    c.poll(99);
    CHECK(c.holds_tick());
    c.poll(100);
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.began.empty());
    CHECK(writer.released == std::vector<std::uint64_t>{9});
    const auto ev = events_of(c);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].outcome == AutosaveOutcome::Skipped);
    CHECK(ev[0].reason == SkipReason::DrainTimeout);
  }
  SECTION("a writer that refuses to start fails the save, not the session") {
    writer.refuse = true;
    REQUIRE(c.on_save_now(10, save_cmd(p), true, 9).has_value());
    c.poll(0);
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.released == std::vector<std::uint64_t>{9});  // the game saves by itself instead
    const auto ev = events_of(c);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].outcome == AutosaveOutcome::Failed);
    CHECK(ev[0].reason == SkipReason::BeginFailed);
  }
  SECTION("a failing save is reported") {
    writer.fail_save = true;
    REQUIRE(c.on_save_now(10, save_cmd(p), false, 0).has_value());
    c.poll(0);
    CHECK_FALSE(c.holds_tick());
    CHECK(events_of(c).at(0).outcome == AutosaveOutcome::Failed);
  }
  SECTION("a save that takes too long is cancelled") {
    writer.polls_to_finish = 1000;
    REQUIRE(c.on_save_now(10, save_cmd(p), false, 0).has_value());
    c.poll(0);
    c.poll(499);
    CHECK(c.holds_tick());
    c.poll(500);
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.cancels == 1);
    const auto ev = events_of(c);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].outcome == AutosaveOutcome::TimedOut);
    CHECK(ev[0].elapsed_ms == 500);
  }
  SECTION("a second order in the same bundle is dropped") {
    writer.polls_to_finish = 5;
    REQUIRE(c.on_save_now(10, save_cmd(p), true, 1).has_value());
    REQUIRE(c.on_save_now(10, save_cmd(p), true, 2).has_value());  // still ok: same on all peers
    CHECK(writer.released.empty());  // token 2 waits for the running save to end
    CHECK(c.game_saves_held() == 1);
    const auto ev = events_of(c);
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].reason == SkipReason::Busy);
    c.poll(0);
    CHECK(writer.began.size() == 1);
    CHECK(writer.began[0].local_token == 1);
    for (int i = 1; i < 10 && c.holds_tick(); ++i) {
      c.poll(i);
    }
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.released == std::vector<std::uint64_t>{1, 2});
  }
  SECTION("cancel drops a pending or running save") {
    writer.polls_to_finish = 5;
    REQUIRE(c.on_save_now(10, save_cmd(p), true, 3).has_value());
    c.cancel();  // before the first poll: still waiting to start
    CHECK_FALSE(c.holds_tick());
    // A native save must not start while the world is being saved or reloaded: the game's
    // command is kept and goes out later, through service().
    CHECK(writer.released.empty());
    CHECK(c.game_saves_held() == 1);
    CHECK(events_of(c).at(0).reason == SkipReason::Cancelled);
    c.service(100);
    CHECK(writer.released.empty());
    c.service(100 + AutosaveConfig{}.hold_for_order_ms);
    CHECK(writer.released == std::vector<std::uint64_t>{3});
    CHECK(c.game_saves_held() == 0);

    REQUIRE(c.on_save_now(11, save_cmd(p), false, 0).has_value());
    c.poll(0);
    CHECK(c.holds_tick());
    c.cancel();  // while running
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.cancels == 1);
  }
}

TEST_CASE("the verdict on a SaveNow depends only on the bundle", "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(writer);
  const SaveNowPayload p{.slot = 1, .is_auto = true, .save_seq = 1};

  CHECK(c.on_save_now(5, save_cmd(p), false, 0).has_value());
  c.cancel();
  // malformed payload
  auto bad = save_cmd(p);
  bad.cmd_data = {9, 9, 9};
  CHECK_FALSE(c.on_save_now(5, bad, true, 4).has_value());
  CHECK(writer.dropped == std::vector<std::uint64_t>{4});  // default: dropped
  CHECK_FALSE(c.holds_tick());
  // not from the host
  CHECK_FALSE(c.on_save_now(5, save_cmd(p, 3), false, 0).has_value());
  CHECK_FALSE(c.holds_tick());
}

TEST_CASE("the game's own command is dropped by default and the writer never runs it (D-104)",
          "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(writer);
  const SaveNowPayload p{.slot = 1, .is_auto = true, .save_seq = 1};

  c.game_save_unused(10, 5, false);
  c.game_save_unused(10, 6, true);  // a client's command does not wait either
  CHECK(writer.dropped == std::vector<std::uint64_t>{5, 6});

  c.note_bundle(bundle(1, false));
  REQUIRE(c.on_save_now(3, save_cmd(p), true, 7).has_value());
  c.poll(100);
  CHECK_FALSE(c.holds_tick());
  CHECK(writer.dropped == std::vector<std::uint64_t>{5, 6, 7});  // after the save
  CHECK(writer.released.empty());
  CHECK(c.game_saves_dropped() == 3);
  CHECK(c.game_saves_released() == 0);
}

TEST_CASE("experimental: the game's own command is released after the save (D-103)",
          "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(writer, AutosaveConfig{.hold_for_order_ms = 1000,
                                              .order_timeout_ms = 5000,
                                              .release_game_command = true});

  SECTION("host, nothing to order: the command runs at once") {
    c.game_save_unused(10, 5, false);
    CHECK(writer.released == std::vector<std::uint64_t>{5});
  }
  SECTION("client: the command waits for the host's order, then runs after that save") {
    c.note_bundle(bundle(1, false));
    c.game_save_unused(10, 6, true);
    c.service(500);
    CHECK(writer.released.empty());
    const SaveNowPayload p{.slot = 1, .is_auto = true, .save_seq = 1};
    REQUIRE(c.on_save_now(3, save_cmd(p), false, 0).has_value());
    c.poll(600);
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.released == std::vector<std::uint64_t>{6});
  }
  SECTION("client: no order within hold_for_order_ms, the command runs anyway") {
    c.game_save_unused(10, 6, true);
    c.service(1009);
    CHECK(writer.released.empty());
    c.service(1010);
    CHECK(writer.released == std::vector<std::uint64_t>{6});
    CHECK(c.game_saves_held() == 0);
  }
  SECTION("a lost order does not block planning or leak the command") {
    c.note_bundle(bundle(1, false));
    const auto d = c.plan_order(100, true);
    REQUIRE(d.submit);
    c.order_submitted(100, d.payload, 8);
    c.service(4000);
    CHECK(c.order_in_flight());
    CHECK(writer.released.empty());
    c.service(5100);
    CHECK_FALSE(c.order_in_flight());
    CHECK(c.game_saves_held() == 1);  // goes out after hold_for_order_ms
    c.service(6100);
    CHECK(writer.released == std::vector<std::uint64_t>{8});
  }
  SECTION("a command noted while an order is pending runs after that save") {
    c.note_bundle(bundle(1, false));
    const auto d = c.plan_order(100, true);
    REQUIRE(d.submit);
    c.order_submitted(100, d.payload, 8);
    c.game_save_unused(150, 9, false);  // e.g. Busy
    CHECK(writer.released.empty());
    c.note_bundle(bundle(3, false));
    REQUIRE(c.on_save_now(3, save_cmd(d.payload), true, 0).has_value());  // token from the order
    c.poll(200);
    CHECK_FALSE(c.holds_tick());
    CHECK(writer.released == std::vector<std::uint64_t>{8, 9});
  }
}

TEST_CASE("the host orders saves from its own timer once the game has gone silent",
          "[sync][autosave]") {
  FakeWriter writer;
  AutosaveController c(writer, AutosaveConfig{.min_gap_ms = 1000, .own_timer_ms = 3000});
  c.note_bundle(bundle(1, false));

  SECTION("never before the game has asked once") {
    CHECK_FALSE(c.due_timer_order(100'000).has_value());
  }
  SECTION("not while the game keeps asking") {
    c.note_request(1000);
    CHECK_FALSE(c.due_timer_order(3999).has_value());
    const auto due = c.due_timer_order(4000);
    REQUIRE(due.has_value());
    CHECK(due->submit);
    CHECK(due->payload.is_auto);
    CHECK(c.timer_orders() == 1);
  }
  SECTION("one attempt per period, also when nothing changed") {
    c.note_request(0);
    c.note_bundle(bundle(2, true));  // no: activity is already counted from bundle 1
    const auto first = c.due_timer_order(3000);
    REQUIRE(first.has_value());
    c.order_submitted(3000, first->payload, 0);
    CHECK_FALSE(c.due_timer_order(3500).has_value());  // an order is in flight
    const SaveNowPayload p = first->payload;
    REQUIRE(c.on_save_now(5, save_cmd(p), true, 0).has_value());
    c.poll(3600);
    CHECK_FALSE(c.holds_tick());
    CHECK_FALSE(c.due_timer_order(5999).has_value());
    CHECK(c.due_timer_order(6000).has_value() == false);  // nothing changed since the save...
    c.note_bundle(bundle(6, false));                      // ...now something did
    CHECK_FALSE(c.due_timer_order(8999).has_value());     // rate limited to one per period
    CHECK(c.due_timer_order(9000).has_value());
    CHECK(c.timer_orders() == 2);
  }
  SECTION("off by default") {
    AutosaveController off(writer);
    off.note_bundle(bundle(1, false));
    off.note_request(0);
    CHECK_FALSE(off.due_timer_order(1'000'000).has_value());
  }
}

// ---- the gate ------------------------------------------------------------------------------

namespace {

void put_save_flags(std::uint64_t address, std::uint8_t autosave, std::uint8_t mapsave) {
  const std::uint64_t data = address + 0x100000;
  fake_memory()[data + mf3::bridge::kGameSaveIsAutosaveOffset] = autosave;
  fake_memory()[data + mf3::bridge::kGameSaveIsMapsaveOffset] = mapsave;
}

struct GateRig {
  FakeEncoder encoder;
  CommandGate gate{encoder, nullptr, 2};
  std::uint64_t next = 0x400000;

  Verdict save(std::uint8_t autosave, std::uint8_t mapsave, std::uint64_t token = 77,
               bool prepare = true) {
    const std::uint64_t addr = next;
    next += 0x1000;
    put_command(addr, mf3::bridge::kGameSaveType);
    put_save_flags(addr, autosave, mapsave);
    if (prepare) {
      encoder.prepared.emplace(addr, EncodedSave{.local_token = token});
    }
    return gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read);
  }
};

}  // namespace

TEST_CASE("gate: only the game's timer autosave is held back, and only in Synced mode",
          "[sync][autosave][gate]") {
  GateRig rig;
  rig.gate.set_mode(GateMode::Intercept);

  SECTION("Local mode (P0): everything runs locally and the encoder is not asked") {
    CHECK(rig.save(1, 0) == Verdict::PassToGame);
    CHECK(rig.encoder.calls == 0);
    CHECK(rig.gate.stats().passed_local == 1);
  }
  rig.gate.set_save_handling(SaveHandling::Synced);

  SECTION("autosave is suppressed and queued with its deferred token") {
    CHECK(rig.save(1, 0, 77) == Verdict::Suppress);
    const auto out = rig.gate.drain();
    REQUIRE(out.size() == 1);
    const auto* save = std::get_if<OutboundSave>(&out[0]);
    REQUIRE(save != nullptr);
    CHECK(save->is_auto);
    CHECK(save->local_token == 77);
    CHECK(rig.gate.stats().intercepted_saves == 1);
  }
  SECTION("a manual save, a map save and unreadable flags run locally") {
    CHECK(rig.save(0, 0) == Verdict::PassToGame);
    CHECK(rig.save(1, 1) == Verdict::PassToGame);
    CHECK(rig.save(7, 0) == Verdict::PassToGame);  // not a bool: layout is not what we think
    CHECK(rig.encoder.calls == 0);
    CHECK(rig.gate.drain().empty());
  }
  SECTION("an encoder that cannot defer the save lets it run locally") {
    CHECK(rig.save(1, 0, 0, false) == Verdict::PassToGame);  // encoder: NotFound
    CHECK(rig.gate.drain().empty());
  }
  SECTION("a full queue lets the save run locally instead of losing it") {
    CHECK(rig.save(1, 0, 1) == Verdict::Suppress);
    CHECK(rig.save(1, 0, 2) == Verdict::Suppress);
    CHECK(rig.save(1, 0, 3) == Verdict::PassToGame);
    CHECK(rig.gate.drain().size() == 2);
  }
  SECTION("an exception in the encoder suppresses and reports") {
    rig.encoder.throws = true;
    CHECK(rig.save(1, 0) == Verdict::Suppress);
    CHECK(rig.gate.take_drops().size() == 1);
  }
}

// ---- two peers -------------------------------------------------------------------------------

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

struct Peer {
  FakeGame game;
  FakeEncoder encoder;
  CommandGate gate{encoder, nullptr};
  FakeWriter writer;
  AutosaveController autosave;
  std::unique_ptr<SyncDriver> driver;
  std::vector<SyncEvent> events;
  std::uint64_t next_addr = 0x10000;

  explicit Peer(AutosaveConfig cfg) : autosave(writer, cfg) {
    writer.game = &game;
    gate.set_save_handling(SaveHandling::Synced);
  }

  // The game's own timer autosave reaches the hook.
  Verdict game_autosave(std::uint64_t token) {
    const std::uint64_t addr = next_addr;
    next_addr += 0x1000;
    put_command(addr, mf3::bridge::kGameSaveType);
    put_save_flags(addr, 1, 0);
    encoder.prepared.emplace(addr, EncodedSave{.local_token = token});
    return gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read);
  }
  Verdict pause() {
    const std::uint64_t addr = next_addr;
    next_addr += 0x1000;
    put_command(addr, 17);
    encoder.prepared.emplace(addr, EncodedSpeed{.speedup = 0, .local_token = 0});
    return gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read);
  }
  Verdict build(std::uint8_t variant) {
    const std::uint64_t addr = next_addr;
    next_addr += 0x1000;
    put_command(addr, 24);
    encoder.prepared.emplace(
        addr, EncodedCommand{
                  .kind = CmdKind::ApiCmd, .data = {1, variant}, .bbox = {}, .local_token = 0});
    return gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read);
  }
  void collect() {
    for (auto& e : driver->take_events()) {
      events.push_back(std::move(e));
    }
  }
  [[nodiscard]] std::vector<AutosaveEvent> autosave_events() const {
    std::vector<AutosaveEvent> out;
    for (const auto& e : events) {
      if (const auto* a = std::get_if<AutosaveEvent>(&e)) {
        out.push_back(*a);
      }
    }
    return out;
  }
  [[nodiscard]] std::vector<std::uint64_t> rejected_tokens() const {
    std::vector<std::uint64_t> out;
    for (const auto& e : events) {
      if (const auto* r = std::get_if<CommandRejected>(&e)) {
        out.push_back(r->local_token);
      }
    }
    return out;
  }
};

struct Rig {
  InMemoryNetwork net;
  std::unique_ptr<LockstepHost> host;
  std::unique_ptr<LockstepClient> client;
  Peer h;
  Peer c;

  explicit Rig(AutosaveConfig cfg = AutosaveConfig{.min_gap_ms = 0}) : h(cfg), c(cfg) {
    const HostConfig hc = host_cfg();
    host = std::make_unique<LockstepHost>(hc);
    h.driver = std::make_unique<SyncDriver>(
        std::make_unique<HostPort>(*host, hc.default_company_id, hc.tick_rate_hz,
                                   hc.state_sum_interval_ticks),
        h.gate, h.game, h.game, h.game);
    h.driver->set_autosave(&h.autosave);
    auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 20});
    client = std::make_unique<LockstepClient>(std::move(cs), client_cfg());
    REQUIRE(host->accept_connection(std::move(hs), net.now_ms()).has_value());
    REQUIRE(client->start(net.now_ms()).has_value());
    c.driver = std::make_unique<SyncDriver>(std::make_unique<ClientPort>(*client), c.gate, c.game,
                                            c.game, c.game);
    c.driver->set_autosave(&c.autosave);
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
    h.driver->begin();
  }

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
    if (drivers) {
      c.driver->pump(now);
    } else {
      client->poll(now);
    }
    for (auto& ev : client->take_events()) {
      c.driver->observe(ev);
    }
    h.collect();
    c.collect();
  }

  void run(int steps, mf3::net::TimeMs ms = 10) {
    for (int i = 0; i < steps; ++i) {
      step(ms);
    }
  }
};

}  // namespace

TEST_CASE("host's autosave saves the same world at the same tick on both peers",
          "[sync][autosave][driver]") {
  Rig rig;
  rig.h.writer.polls_to_finish = 3;
  rig.c.writer.polls_to_finish = 9;  // the client's disk is slower
  rig.run(100);                      // the game runs; something has changed since the start

  CHECK(rig.h.game_autosave(500) == Verdict::Suppress);
  CHECK(rig.c.game_autosave(600) == Verdict::Suppress);  // the client's own timer fires too
  rig.run(400);

  // Each peer saved once, slot 1, the same order, at the same tick.
  REQUIRE(rig.h.writer.began.size() == 1);
  REQUIRE(rig.c.writer.began.size() == 1);
  const AutosaveJob& hj = rig.h.writer.began[0];
  const AutosaveJob& cj = rig.c.writer.began[0];
  CHECK(hj.what == cj.what);
  CHECK(hj.what.slot == 1);
  CHECK(hj.what.is_auto);
  CHECK(hj.tick == cj.tick);
  CHECK(hj.local);
  CHECK(hj.local_token == 500);  // the host's deferred game command goes to its writer
  CHECK_FALSE(cj.local);
  CHECK(cj.local_token == 0);
  // The world was identical when the two writers started (same tick, same commands).
  CHECK(rig.h.writer.snapshots == rig.c.writer.snapshots);
  // By default the game's own commands are dropped, never run and never rejected (D-104).
  CHECK(rig.h.writer.dropped == std::vector<std::uint64_t>{500});
  CHECK(rig.c.writer.dropped == std::vector<std::uint64_t>{600});
  CHECK(rig.h.writer.released.empty());
  CHECK(rig.c.writer.released.empty());
  CHECK(rig.h.rejected_tokens().empty());
  CHECK(rig.c.rejected_tokens().empty());
  // Both games' requests were counted, whatever the host decided.
  CHECK(rig.h.autosave.requests() == 1);
  CHECK(rig.c.autosave.requests() == 1);
  CHECK(rig.h.autosave.last_request().has_value());
  const auto hev = rig.h.autosave_events();
  const auto cev = rig.c.autosave_events();
  REQUIRE_FALSE(hev.empty());
  CHECK(hev.back().outcome == AutosaveOutcome::Saved);
  CHECK(cev.front().reason == SkipReason::ClientRequest);
  CHECK(cev.back().outcome == AutosaveOutcome::Saved);
  CHECK(cev.back().tick == hj.tick);
  // Nothing desynced and the session went on.
  CHECK(rig.h.driver->state() == SyncState::Running);
  CHECK(rig.c.driver->state() == SyncState::Running);
  CHECK(rig.h.autosave.holds_tick() == false);
  CHECK(rig.c.autosave.holds_tick() == false);
  CHECK(rig.h.game.sim_steps > hj.tick);
  CHECK(rig.c.driver->exec_digest() == rig.h.driver->exec_digest());
}

TEST_CASE("a slow save on one peer holds the other back through the tick barrier, not a timeout",
          "[sync][autosave][driver]") {
  Rig rig;
  rig.run(100);
  rig.c.writer.polls_to_finish = 100000;  // the client "saves" for a long time
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  rig.run(300);

  REQUIRE(rig.c.writer.began.size() == 1);
  const Tick t = rig.c.writer.began[0].tick;
  // The client has not finished the save tick, the host is at most max_lead ahead of it.
  CHECK(rig.c.autosave.holds_tick());
  REQUIRE(rig.c.driver->last_completed_tick().has_value());
  CHECK(*rig.c.driver->last_completed_tick() < t);
  REQUIRE(rig.h.driver->last_completed_tick().has_value());
  CHECK(*rig.h.driver->last_completed_tick() <= t + host_cfg().max_lead_ticks);
  CHECK(rig.h.driver->state() == SyncState::Running);
  CHECK(rig.c.driver->state() == SyncState::Running);

  rig.c.writer.polls_to_finish = 0;  // the disk catches up
  rig.c.writer.left = 0;
  rig.run(300);
  CHECK_FALSE(rig.c.autosave.holds_tick());
  CHECK(*rig.c.driver->last_completed_tick() > t);
}

TEST_CASE("a save that fails on the client is not a desync", "[sync][autosave][driver]") {
  Rig rig;
  rig.c.writer.fail_save = true;
  rig.run(100);
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  rig.run(400);
  REQUIRE(rig.c.writer.began.size() == 1);
  CHECK(rig.c.autosave_events().back().outcome == AutosaveOutcome::Failed);
  CHECK(rig.h.autosave_events().back().outcome == AutosaveOutcome::Saved);
  CHECK(rig.h.driver->state() == SyncState::Running);
  CHECK(rig.c.driver->state() == SyncState::Running);
  CHECK(rig.h.game.same_world_as(rig.c.game) ==
        (*rig.h.driver->last_completed_tick() == *rig.c.driver->last_completed_tick()));
}

TEST_CASE("autosave requests while nothing changes are skipped, slots alternate",
          "[sync][autosave][driver]") {
  Rig rig;
  rig.run(100);
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  rig.run(100);
  REQUIRE(rig.h.writer.began.size() == 1);
  CHECK(rig.h.writer.began[0].what.slot == 1);

  CHECK(rig.h.pause() == Verdict::Suppress);
  rig.run(100);
  CHECK(rig.h.game_autosave(2) == Verdict::Suppress);  // the game ran since the last save
  rig.run(100);
  REQUIRE(rig.h.writer.began.size() == 2);
  CHECK(rig.h.writer.began[1].what.slot == 2);
  CHECK(rig.h.writer.began[1].what.save_seq == 2);
  CHECK(rig.c.writer.began.size() == 2);

  rig.run(100);                                        // still paused: nothing happens
  CHECK(rig.h.game_autosave(3) == Verdict::Suppress);  // skipped: the game's command runs instead
  rig.run(100);
  CHECK(rig.h.writer.began.size() == 2);
  CHECK(rig.h.rejected_tokens().empty());
  CHECK(rig.h.writer.dropped == std::vector<std::uint64_t>{1, 2, 3});
  CHECK(rig.h.autosave_events().back().reason == SkipReason::NoChanges);
  CHECK(rig.h.driver->state() == SyncState::Running);
}

TEST_CASE("a resync cancels a save in progress", "[sync][autosave][driver]") {
  Rig rig;
  rig.c.writer.polls_to_finish = 100000;
  rig.run(100);
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  rig.run(200);
  REQUIRE(rig.c.autosave.holds_tick());

  rig.c.driver->observe(
      ClientEvent{ClientResyncCompleted{.new_world_session_nonce = 99, .new_start_tick = 5}});
  CHECK_FALSE(rig.c.autosave.holds_tick());
  CHECK(rig.c.writer.cancels == 1);
}

TEST_CASE("the host's own timer saves when the game stops asking", "[sync][autosave][driver]") {
  Rig rig(AutosaveConfig{.min_gap_ms = 0, .own_timer_ms = 1000});
  rig.run(100);
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  rig.run(100);
  REQUIRE(rig.h.writer.began.size() == 1);
  REQUIRE(rig.c.writer.began.size() == 1);
  CHECK(rig.h.writer.dropped == std::vector<std::uint64_t>{1});

  // The game orders nothing more. After own_timer_ms the host orders a save itself.
  rig.run(400);
  REQUIRE(rig.h.writer.began.size() >= 2);
  REQUIRE(rig.c.writer.began.size() == rig.h.writer.began.size());
  CHECK(rig.h.writer.began[1].what.slot == 2);
  CHECK(rig.h.writer.began[1].what == rig.c.writer.began[1].what);
  CHECK(rig.h.writer.began[1].local_token == 0);  // no game command behind it
  CHECK(rig.h.autosave.timer_orders() >= 1);
  CHECK(rig.c.autosave.timer_orders() == 0);  // clients never order
  CHECK(rig.h.driver->state() == SyncState::Running);
  CHECK(rig.c.driver->state() == SyncState::Running);
}

TEST_CASE("a client's game command waits for the host's order and then runs",
          "[sync][autosave][driver]") {
  Rig rig(AutosaveConfig{.min_gap_ms = 0, .hold_for_order_ms = 500, .release_game_command = true});
  rig.run(100);
  CHECK(rig.c.game_autosave(600) == Verdict::Suppress);
  rig.run(20);
  CHECK(rig.c.writer.released.empty());  // not at once: the host may still order
  CHECK(rig.c.rejected_tokens().empty());
  rig.run(100);  // the host never ordered: after hold_for_order_ms it runs anyway
  CHECK(rig.c.writer.released == std::vector<std::uint64_t>{600});
  CHECK(rig.c.rejected_tokens().empty());
}

TEST_CASE("a resync keeps the game's command until the session runs again",
          "[sync][autosave][driver]") {
  Rig rig(
      AutosaveConfig{.min_gap_ms = 0, .hold_for_order_ms = 10000, .release_game_command = true});
  rig.c.writer.polls_to_finish = 100000;
  rig.run(100);
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  CHECK(rig.c.game_autosave(4) == Verdict::Suppress);
  rig.run(200);
  REQUIRE(rig.c.autosave.holds_tick());
  CHECK(rig.c.writer.released.empty());

  rig.c.driver->observe(
      ClientEvent{ClientResyncCompleted{.new_world_session_nonce = 99, .new_start_tick = 5}});
  CHECK_FALSE(rig.c.autosave.holds_tick());
  CHECK(rig.c.writer.released.empty());  // no native save while the world is being replaced
  CHECK(rig.c.autosave.game_saves_held() == 1);
  CHECK(rig.c.rejected_tokens().empty());
}

TEST_CASE("experimental release mode: both games' commands run after the synchronised save",
          "[sync][autosave][driver]") {
  Rig rig(AutosaveConfig{.min_gap_ms = 0, .release_game_command = true});
  rig.run(100);
  CHECK(rig.h.game_autosave(500) == Verdict::Suppress);
  CHECK(rig.c.game_autosave(600) == Verdict::Suppress);
  rig.run(400);
  REQUIRE(rig.h.writer.began.size() == 1);
  CHECK(rig.h.writer.released == std::vector<std::uint64_t>{500});
  CHECK(rig.c.writer.released == std::vector<std::uint64_t>{600});
  CHECK(rig.h.writer.dropped.empty());
  CHECK(rig.c.writer.dropped.empty());
}

TEST_CASE("game save first (D-155): the game's command runs at the request, our save waits for it",
          "[sync][autosave][driver]") {
  Rig rig(AutosaveConfig{.min_gap_ms = 0, .release_game_command_early = true});
  rig.h.writer.game_busy_polls = 5;
  rig.c.writer.game_busy_polls = 5;
  rig.run(100);
  CHECK(rig.h.game_autosave(500) == Verdict::Suppress);
  CHECK(rig.c.game_autosave(600) == Verdict::Suppress);
  rig.run(2);
  // At once, before any save of ours: the game's completion has to find its saving state set.
  CHECK(rig.h.writer.released == std::vector<std::uint64_t>{500});
  CHECK(rig.c.writer.released == std::vector<std::uint64_t>{600});
  CHECK(rig.h.writer.began.empty());
  rig.run(400);
  REQUIRE(rig.h.writer.began.size() == 1);
  REQUIRE(rig.c.writer.began.size() == 1);
  CHECK(rig.h.writer.began[0].local_token == 0);  // nothing left to release after our save
  CHECK(rig.h.writer.dropped.empty());
  CHECK(rig.c.writer.dropped.empty());
  CHECK(rig.h.writer.released.size() == 1);  // and no second run after it
  CHECK(rig.h.autosave.game_save_waits() == 1);
  CHECK(rig.h.rejected_tokens().empty());
  CHECK(rig.c.rejected_tokens().empty());
}

TEST_CASE("game save first: a game command that arrives during our save is dropped, not run",
          "[sync][autosave][driver]") {
  Rig rig(AutosaveConfig{.min_gap_ms = 0, .release_game_command_early = true});
  rig.h.writer.polls_to_finish = 100000;
  rig.c.writer.polls_to_finish = 100000;
  rig.run(100);
  CHECK(rig.h.game_autosave(1) == Verdict::Suppress);
  rig.run(200);
  REQUIRE(rig.c.autosave.holds_tick());
  CHECK(rig.c.game_autosave(7) == Verdict::Suppress);
  rig.run(2);
  CHECK(rig.c.writer.dropped == std::vector<std::uint64_t>{7});
  CHECK(rig.c.writer.released.empty());
}

TEST_CASE("game save first: a game save that never ends does not block ours for ever",
          "[sync][autosave]") {
  FakeWriter writer;
  writer.game_busy_polls = 1'000'000;
  AutosaveController c(
      writer, AutosaveConfig{
                  .min_gap_ms = 0, .release_game_command_early = true, .game_save_wait_ms = 500});
  c.note_bundle(bundle(1, false));
  const auto d = c.plan_order(0, true);
  REQUIRE(d.submit);
  c.order_submitted(0, d.payload, 9);
  CHECK(writer.released == std::vector<std::uint64_t>{9});
  REQUIRE(c.on_save_now(2, save_cmd(d.payload), true, 0).has_value());
  c.poll(10);
  c.poll(300);
  CHECK(writer.began.empty());
  c.poll(600);
  CHECK(writer.began.size() == 1);
  const auto ev = c.take_events();
  REQUIRE_FALSE(ev.empty());
  CHECK(ev.front().reason == SkipReason::GameSaveWait);
}
