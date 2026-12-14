#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "fake_add.hpp"
#include "mf3/bridge/lua_bridge.hpp"
#include "mf3/bridge/sync_ports.hpp"
#include "mf3/core/cmd/api_cmd.hpp"

using namespace mf3::bridge;
using namespace mf3::bridge::test;
using mf3::core::Errc;
using mf3::sync::Origin;

namespace {

std::uint32_t g_thread = 1;
std::uint32_t current_thread() noexcept { return g_thread; }

struct Env final : ISyncEnv {
  std::optional<std::int64_t> counter = 100;
  std::vector<std::string> lines;
  std::optional<std::int64_t> update_count() noexcept override { return counter; }
  void log(std::string_view line) noexcept override { lines.emplace_back(line); }
};

// An MSVC std::string at `at`: text in the 16 byte buffer when short, else behind a pointer.
void put_msvc_string(std::byte* at, const std::string& text, std::string& storage) {
  std::memset(at, 0, 32);
  const std::uint64_t size = text.size();
  std::uint64_t capacity = 15;
  if (text.size() < 16) {
    std::memcpy(at, text.data(), text.size());
  } else {
    storage = text;
    capacity = storage.size();
    FakeCall::put(at, addr(storage.data()));
  }
  std::memcpy(at + 16, &size, 8);
  std::memcpy(at + 24, &capacity, 8);
}

void set_speedup(FakeCall& fake, std::int32_t speedup) {
  std::memcpy(fake.data.data(), &speedup, sizeof speedup);
}

}  // namespace

TEST_CASE("only the UI thread is the player", "[ports][classifier]") {
  UiThreadClassifier classifier(current_thread);
  const AddCall call{};

  g_thread = 7;
  CHECK(classifier.classify(mf3::sync::EntryPoint::CommandListAdd, call) ==
        Origin::Player);  // unknown

  classifier.set_ui_thread(7);
  CHECK(classifier.classify(mf3::sync::EntryPoint::CommandListAdd, call) == Origin::Player);
  g_thread = 8;
  CHECK(classifier.classify(mf3::sync::EntryPoint::CommandListAdd, call) == Origin::Simulation);
  CHECK(classifier.other_thread_calls() == 1);
}

TEST_CASE("strict encoder: speed goes as a speed change, the rest is refused", "[ports][encoder]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  NativeCommandEncoder encoder(store, real_read, EncoderMode::Strict);

  FakeCall speed(kGameSetSpeedType, 0);
  set_speedup(speed, 4);
  const auto encoded = encoder.encode(speed.call(), kGameSetSpeedType);
  REQUIRE(encoded.has_value());
  const auto* change = std::get_if<mf3::sync::EncodedSpeed>(&*encoded);
  REQUIRE(change != nullptr);
  CHECK(change->speedup == 4);

  set_speedup(speed, 0);
  const auto paused = encoder.encode(speed.call(), kGameSetSpeedType);
  REQUIRE(paused.has_value());
  CHECK(std::get<mf3::sync::EncodedSpeed>(*paused).speedup == 0);

  FakeCall build(52);
  const auto refused = encoder.encode(build.call(), 52);
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error() == Errc::BadValue);
  CHECK(store.pending() == 0);  // nothing was taken: the gate suppresses and reports
  CHECK(FakeCall::get(build.command.data()) != 0);
}

TEST_CASE("opaque encoder defers the command and sends a ticket", "[ports][encoder]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  NativeCommandEncoder encoder(store, real_read, EncoderMode::Opaque);

  FakeCall build(52);
  const auto encoded = encoder.encode(build.call(), 52);
  REQUIRE(encoded.has_value());
  const auto* command = std::get_if<mf3::sync::EncodedCommand>(&*encoded);
  REQUIRE(command != nullptr);
  CHECK(command->kind == mf3::core::CmdKind::NativeCmd);
  CHECK(command->local_token != 0);
  REQUIRE(command->data.size() == 9);
  CHECK(command->data[0] == 52);
  CHECK(store.pending() == 1);

  // The speed command is a command too here (loopback has no second peer).
  FakeCall speed(kGameSetSpeedType, 0);
  const auto second = encoder.encode(speed.call(), kGameSetSpeedType);
  REQUIRE(second.has_value());
  CHECK(std::holds_alternative<mf3::sync::EncodedCommand>(*second));
  CHECK(store.pending() == 2);
}

TEST_CASE("the executor releases local commands and refuses remote ones", "[ports][executor]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  DeferredExecutor executor(store);
  FakeCall build(52);
  const auto token = store.take(build.call());
  REQUIRE(token);

  mf3::core::BundleCmd cmd;
  CHECK(executor.execute(cmd, {.tick = 5, .local = true, .local_token = *token}).has_value());
  CHECK(original.calls.size() == 1);

  // Token unknown or missing: a failure, which the driver folds into the digest.
  const auto missing = executor.execute(cmd, {.tick = 6, .local = true, .local_token = *token});
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error() == Errc::NotFound);
  CHECK_FALSE(executor.execute(cmd, {.tick = 6, .local = true, .local_token = 0}).has_value());

  CHECK_FALSE(executor.execute(cmd, {.tick = 7, .local = false, .local_token = 0}).has_value());
  CHECK(executor.remote_refused() == 1);
  CHECK(original.calls.size() == 1);
}

TEST_CASE("the clock measures drift outside a pause and never waits for the game",
          "[ports][clock]") {
  Env env;
  GameClock clock(env);
  clock.freeze();  // base 100

  CHECK(clock.steps_finished());
  env.counter = 100;
  REQUIRE(clock.begin_steps(1).has_value());  // expected 0 -> 1
  CHECK(clock.last_drift() == 0);
  env.counter = 102;  // the free running game is ahead
  REQUIRE(clock.begin_steps(1).has_value());
  CHECK(clock.last_drift() == 1);  // observed 2, expected 1
  CHECK(clock.expected_updates() == 2);
  CHECK(clock.max_abs_drift() == 1);

  const auto sums = clock.sample(3);
  REQUIRE(sums.size() == 1);
  CHECK(sums[0].sum_id == mf3::sync::kLaneSimTick);
  CHECK(sums[0].value == 2);  // the same on every peer, not the observed counter
}

TEST_CASE("the clock notices another world", "[ports][clock]") {
  Env env;
  GameClock clock(env);
  clock.freeze();
  env.counter = 150;
  REQUIRE(clock.begin_steps(1).has_value());
  CHECK_FALSE(clock.world_changed());
  env.counter = 10;  // a save was loaded
  REQUIRE(clock.begin_steps(1).has_value());
  CHECK(clock.world_changed());
}

TEST_CASE("the clock copes with an unreadable counter", "[ports][clock]") {
  Env env;
  env.counter = std::nullopt;
  GameClock clock(env);
  clock.freeze();
  REQUIRE(clock.begin_steps(2).has_value());
  CHECK_FALSE(clock.last_drift().has_value());
  CHECK(clock.expected_updates() == 2);
}

TEST_CASE("the clock reports the session's pause and speed", "[ports][clock]") {
  Env env;
  GameClock clock(env);
  clock.show_sim_state(true, 1);
  CHECK(clock.paused());
  clock.show_sim_state(false, 4);
  CHECK(clock.speed() == 4);
  CHECK(env.lines.size() == 2);
}

TEST_CASE("the clock says once that the session start overwrites the game's pause and speed",
          "[ports][clock][sim_control]") {
  Env env;
  LuaBridge bridge;
  GameClock clock(env, &bridge);
  const auto overwrites = [&] {
    return std::count_if(env.lines.begin(), env.lines.end(), [](const std::string& l) {
      return l.find("session start overwrites") != std::string::npos;
    });
  };

  // Not applied to the game (loopback, no intercept): nothing is overwritten, nothing is said.
  clock.show_sim_state_at(0, false, 1);
  CHECK(overwrites() == 0);

  clock.set_apply_sim_state(true);
  clock.show_sim_state_at(1, false, 1);
  CHECK(overwrites() == 1);
  CHECK(std::any_of(env.lines.begin(), env.lines.end(), [](const std::string& l) {
    return l.find("paused=0 speed=1") != std::string::npos &&
           l.find("session start overwrites") != std::string::npos;
  }));
  // Later changes are the players' own: queued for the game, no repeated notice.
  clock.show_sim_state_at(2, true, 1);
  clock.show_sim_state_at(3, false, 4);
  CHECK(overwrites() == 1);
  CHECK(bridge.poll_replay("sim").has_value());
}

TEST_CASE("WorldStartGate opens on a steady heartbeat, not on the calls of a loading world",
          "[ports][exit][load]") {
  WorldStartGate gate;
  CHECK_FALSE(gate.observe(0, 0));  // the first value seen is only the baseline
  CHECK_FALSE(gate.observe(100, 1));
  CHECK_FALSE(gate.observe(150, 3));     // a burst while loading
  CHECK_FALSE(gate.observe(11'000, 4));  // after the stall a new streak begins
  CHECK_FALSE(gate.observe(11'800, 5));
  CHECK(gate.observe(12'000, 6));  // 1 s of calls without a long gap
  CHECK(gate.observe(12'200, 6));
  CHECK_FALSE(gate.observe(13'500, 6));  // the calls stopped

  gate.reset();
  CHECK_FALSE(gate.observe(14'000, 100));  // an old, published value is not a heartbeat
  CHECK_FALSE(gate.observe(20'000, 100));
}

TEST_CASE("WorldWaitLog writes the gate's inputs when they change, at most every period",
          "[ports][load]") {
  WorldWaitLog log(5000);
  WorldWaitInputs in;
  in.reason = WorldWaitReason::NoCounter;
  in.has_gui = true;
  const auto first = log.observe(0, in);
  REQUIRE(first.has_value());
  CHECK(*first ==
        "sync: waiting for the world reason=no_counter counter=- update_calls=- gui_hb=0");
  CHECK_FALSE(log.observe(6000, in).has_value());  // nothing changed: the main menu, once

  // A world loaded paused: the counter is there, the script update is silent, the GUI polls.
  in.reason = WorldWaitReason::NoUpdateStreak;
  in.counter = 1200;
  in.has_update_calls = true;
  in.update_calls = 1;
  in.gui_heartbeats = 40;
  REQUIRE(log.observe(6500, in).has_value());
  in.gui_heartbeats = 90;
  CHECK_FALSE(log.observe(7000, in).has_value());  // within the period of the line above
  in.gui_heartbeats = 140;
  const auto later = log.observe(11'600, in);
  REQUIRE(later.has_value());
  CHECK(*later ==
        "sync: waiting for the world reason=no_update_streak counter=1200 update_calls=1 (+0) "
        "gui_hb=140 (+100) since_ms=5100");

  log.reset();
  in.has_gui = false;
  in.has_update_calls = false;
  in.reason = WorldWaitReason::HandshakeHashes;
  const auto fresh = log.observe(11'700, in);
  REQUIRE(fresh.has_value());
  CHECK(*fresh ==
        "sync: waiting for the world reason=handshake_hashes counter=1200 update_calls=- gui_hb=-");
  CHECK(std::string(world_wait_reason_name(WorldWaitReason::LifecycleIdle)) == "lifecycle_idle");
}

TEST_CASE("WorldLifecycleMonitor detects explicit exit, rewinds, and world entity change",
          "[ports][lifecycle]") {
  WorldLifecycleMonitor mon;
  WorldSnapshot s;
  s.update_count = 100;
  s.tick_count = 150;
  s.world_entity = 2;

  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  CHECK(mon.observe(50, s, 0, 0, true, false) == WorldExitReason::ExplicitExit);

  s.update_count = 99;
  CHECK(mon.observe(100, s, 0, 0, false, false) == WorldExitReason::UpdateCountRewound);

  mon.reset();
  s = WorldSnapshot{};
  s.update_count = 100;
  s.tick_count = 150;
  s.world_entity = 2;
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  s.tick_count = 149;
  CHECK(mon.observe(50, s, 0, 0, false, false) == WorldExitReason::TickCountRewound);

  mon.reset();
  s = WorldSnapshot{};
  s.update_count = 100;
  s.tick_count = 150;
  s.world_entity = 2;
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  s.world_entity = 7;
  CHECK(mon.observe(50, s, 0, 0, false, false) == WorldExitReason::WorldEntityChanged);
}

TEST_CASE("WorldLifecycleMonitor handles timeouts, hitch clamping, save grace, and resync",
          "[ports][lifecycle]") {
  WorldLifecycleMonitor mon(WorldLifecycleConfig{
      .gone_timeout_ms = 500, .max_silent_step_ms = 200, .save_grace_ms = 2000});
  WorldSnapshot s{.update_count = 100,
                  .tick_count = 120,
                  .world_entity = 2,
                  .update_calls = 10,
                  .has_update_calls = true};
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());

  // Single 5s hitch is clamped to max_silent_step_ms (200 < 500), so no false exit.
  s.update_count = std::nullopt;
  CHECK_FALSE(mon.observe(5000, s, 0, 0, false, false).has_value());

  // Advancing while paused (update_calls increments) stays alive.
  s.update_count = 100;
  ++s.update_calls;
  CHECK_FALSE(mon.observe(5200, s, 0, 0, false, false).has_value());

  // Counter unreadable across enough steps triggers timeout.
  s.update_count = std::nullopt;
  CHECK_FALSE(mon.observe(5400, s, 0, 0, false, false).has_value());
  CHECK_FALSE(mon.observe(5600, s, 0, 0, false, false).has_value());
  CHECK(mon.observe(5800, s, 0, 0, false, false) == WorldExitReason::CounterUnreadableTimeout);

  // Heartbeat stall when exiting to menu triggers HeartbeatTimeout.
  mon.reset();
  s = WorldSnapshot{.update_count = 100,
                    .tick_count = 120,
                    .world_entity = 2,
                    .update_calls = 10,
                    .has_update_calls = true};
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  CHECK_FALSE(mon.observe(200, s, 0, 0, false, false).has_value());
  CHECK_FALSE(mon.observe(400, s, 0, 0, false, false).has_value());
  CHECK(mon.observe(600, s, 0, 0, false, false) == WorldExitReason::HeartbeatTimeout);

  // Save grace window prevents timeout while autosave stalls engine updates.
  mon.reset();
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  CHECK_FALSE(mon.observe(200, s, 0, 1, false, false).has_value());
  CHECK_FALSE(mon.observe(1000, s, 0, 1, false, false).has_value());
  CHECK_FALSE(mon.observe(1500, s, 0, 1, false, false).has_value());

  // Resync suppresses exit even when counters rewind / disappear, then re-baselines cleanly.
  mon.reset();
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  s.update_count = 5;
  s.world_entity = 9;
  CHECK_FALSE(mon.observe(200, s, 0, 0, false, /*resyncing=*/true).has_value());
  CHECK_FALSE(mon.observe(400, s, 0, 0, false, /*resyncing=*/false).has_value());
}

TEST_CASE("strict encoder with stage_match: thread refuses a cross-thread stage, latest takes it",
          "[ports][encoder][stage]") {
  const mf3::core::Bytes build_payload{mf3::core::kApiCmdCodecVersion,
                                       mf3::core::kWorldBuildProposalCmdTypeId, 0x00, 0x01};
  for (const auto mode : {StageMatch::Thread, StageMatch::Latest}) {
    CAPTURE(static_cast<int>(mode));
    FakeOriginal original;
    DeferredStore store(original, real_read, real_write);
    LuaBridgeConfig cfg;
    cfg.stage_match = mode;
    LuaBridge bridge(cfg);
    NativeCommandEncoder encoder(store, real_read, EncoderMode::Strict, &bridge, current_thread);

    // The GUI event that stages the proposal runs on thread 5, Add is called on thread 9.
    REQUIRE(bridge.stage_cmd(5, 52, build_payload).has_value());
    g_thread = 9;
    FakeCall build(52);
    const auto encoded = encoder.encode(build.call(), 52);
    if (mode == StageMatch::Thread) {
      REQUIRE_FALSE(encoded.has_value());  // fail-closed: the gate reports encode_failed type=52
      CHECK(store.pending() == 0);
      CHECK(bridge.stats().stage_misses == 1);
      continue;
    }
    REQUIRE(encoded.has_value());
    const auto* command = std::get_if<mf3::sync::EncodedCommand>(&*encoded);
    REQUIRE(command != nullptr);
    CHECK(command->kind == mf3::core::CmdKind::ApiCmd);
    CHECK(command->data == build_payload);
    CHECK(store.pending() == 1);  // the native command is deferred for the local execution
    CHECK(bridge.stats().stage_cross_thread == 1);

    // Used up: a second type-52 Add finds nothing and is refused without taking the command.
    FakeCall again(52);
    CHECK_FALSE(encoder.encode(again.call(), 52).has_value());
    CHECK(store.pending() == 1);
  }
}

TEST_CASE("strict encoder: an uncaptured command is refused as not found, type 27 leaves its names",
          "[ports][encoder][stage]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  LuaBridge bridge(LuaBridgeConfig{});
  NativeCommandEncoder encoder(store, real_read, EncoderMode::Strict, &bridge, current_thread);
  g_thread = 3;

  // A ScriptingSendEvent that mf3_ui_wrap did not stage (D-167): refused, nothing deferred.
  FakeCall event(kScriptingSendEventType);
  std::string long_name;
  std::string unused_a;
  std::string unused_b;
  put_msvc_string(event.data.data() + kScriptEventFileOffset, "", unused_a);
  put_msvc_string(event.data.data() + kScriptEventIdOffset, "GameTime", unused_b);
  put_msvc_string(event.data.data() + kScriptEventNameOffset, "SetMode \"x\"\n and more",
                  long_name);
  const auto refused = encoder.encode(event.call(), kScriptingSendEventType);
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error() == Errc::NotFound);
  CHECK(store.pending() == 0);
  CHECK(bridge.stats().stage_misses == 1);

  // The note carries the names, escaped, and is taken once, only for its type.
  CHECK_FALSE(encoder.take_refusal_note(52).has_value());
  const auto note = encoder.take_refusal_note(kScriptingSendEventType);
  REQUIRE(note.has_value());
  CHECK(*note == R"(event file="" id="GameTime" name="SetMode \"x\"? and more")");
  CHECK_FALSE(encoder.take_refusal_note(kScriptingSendEventType).has_value());

  // Other types leave no note; the notes are bounded (oldest dropped).
  FakeCall build(52);
  CHECK(encoder.encode(build.call(), 52).error() == Errc::NotFound);
  CHECK_FALSE(encoder.take_refusal_note(52).has_value());
  for (std::size_t i = 0; i < NativeCommandEncoder::kMaxRefusalNotes + 3; ++i) {
    FakeCall more(kScriptingSendEventType);
    std::string s1;
    std::string s2;
    std::string s3;
    put_msvc_string(more.data.data() + kScriptEventFileOffset, "f", s1);
    put_msvc_string(more.data.data() + kScriptEventIdOffset, "id" + std::to_string(i), s2);
    put_msvc_string(more.data.data() + kScriptEventNameOffset, "n", s3);
    CHECK_FALSE(encoder.encode(more.call(), kScriptingSendEventType).has_value());
  }
  const auto oldest = encoder.take_refusal_note(kScriptingSendEventType);
  REQUIRE(oldest.has_value());
  CHECK(*oldest == R"(event file="f" id="id3" name="n")");

  // A staged command of the same type is still sent (the capture path is unchanged).
  const mf3::core::Bytes payload{mf3::core::kApiCmdCodecVersion, kScriptingSendEventType, 0x00};
  REQUIRE(bridge.stage_cmd(3, kScriptingSendEventType, payload).has_value());
  FakeCall staged(kScriptingSendEventType);
  const auto sent = encoder.encode(staged.call(), kScriptingSendEventType);
  REQUIRE(sent.has_value());
  CHECK(std::get<mf3::sync::EncodedCommand>(*sent).data == payload);
}

TEST_CASE("WorldLifecycleMonitor with Method A lifecycle resists long saves and exits on stop",
          "[ports][lifecycle]") {
  WorldLifecycleMonitor mon(WorldLifecycleConfig{
      .gone_timeout_ms = 600, .max_silent_step_ms = 250, .save_grace_ms = 2000});

  WorldSnapshot s;
  s.update_count = 100;
  s.has_world_lifecycle = true;
  s.world_active = true;
  s.world_generation = 1;
  s.world_stop_count = 0;
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());

  // 16 s stall (manual GameSave) must NOT trigger a silence timeout under Method A.
  for (mf3::sync::TimeMs t = 200; t <= 16'000; t += 200) {
    CHECK_FALSE(mon.observe(t, s, 0, 0, false, false).has_value());
  }

  // StopGameSim sets world_active = false and increments world_stop_count -> immediate exit.
  WorldSnapshot stopped = s;
  stopped.world_active = false;
  stopped.world_stop_count = 1;
  stopped.update_count.reset();
  CHECK(mon.observe(16'200, stopped, 0, 0, false, false) == WorldExitReason::WorldStopped);

  // Generation change without world_active going false also triggers WorldGenerationChanged.
  mon.reset();
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  s.world_generation = 2;
  CHECK(mon.observe(200, s, 0, 0, false, false) == WorldExitReason::WorldGenerationChanged);

  // Resync reload keeps the session alive across StopGameSim -> StartGameSim, then re-baselines.
  mon.reset();
  s.world_generation = 1;
  s.world_stop_count = 0;
  CHECK_FALSE(mon.observe(0, s, 0, 0, false, false).has_value());
  WorldSnapshot reloading;
  reloading.has_world_lifecycle = true;
  reloading.world_active = false;
  reloading.world_generation = 1;
  reloading.world_stop_count = 1;
  CHECK_FALSE(mon.observe(200, reloading, 0, 0, false, /*resyncing=*/true).has_value());
  WorldSnapshot reloaded;
  reloaded.update_count = 95;
  reloaded.has_world_lifecycle = true;
  reloaded.world_active = true;
  reloaded.world_generation = 2;
  reloaded.world_stop_count = 1;
  CHECK_FALSE(mon.observe(400, reloaded, 0, 0, false, /*resyncing=*/true).has_value());
  CHECK_FALSE(mon.observe(600, reloaded, 0, 0, false, /*resyncing=*/false).has_value());
}

TEST_CASE("PausedStartAssist asks for 1x once a live GUI has waited, then retries sparingly",
          "[ports][load][unpause]") {
  PausedStartAssist assist(4000, 10'000, 2);
  std::uint64_t hb = 0;
  mf3::sync::TimeMs now = 0;
  const auto step = [&](bool waiting, bool gui_polls) {
    now += 50;
    if (gui_polls) ++hb;
    return assist.observe(now, waiting, hb);
  };
  // The main menu: nothing waits on a GUI that does not poll.
  for (int i = 0; i < 400; ++i) CHECK_FALSE(step(true, false));
  // A world loads paused: the GUI polls, the gate stays shut. Not before `after_ms`.
  for (int i = 0; i < 80; ++i) CHECK_FALSE(step(true, true));  // the first poll starts the count
  CHECK(step(true, true));                                     // 80 steps x 50 ms = 4 s later
  CHECK(assist.sends() == 1);
  for (int i = 0; i < 199; ++i) CHECK_FALSE(step(true, true));  // 10 s pause between sends
  CHECK(step(true, true));
  CHECK(assist.sends() == 2);
  for (int i = 0; i < 2000; ++i) CHECK_FALSE(step(true, true));  // `max_sends` reached
}

TEST_CASE("PausedStartAssist leaves a world that loads or runs alone", "[ports][load][unpause]") {
  PausedStartAssist assist(4000, 10'000, 3);
  std::uint64_t hb = 0;
  mf3::sync::TimeMs now = 0;
  // The gate opens (waiting=false) before the delay is over: nothing is sent, the count starts
  // anew.
  for (int i = 0; i < 70; ++i) {
    now += 50;
    CHECK_FALSE(assist.observe(now, true, ++hb));
  }
  now += 50;
  CHECK_FALSE(assist.observe(now, false, ++hb));
  for (int i = 0; i < 50; ++i) {
    now += 50;
    CHECK_FALSE(assist.observe(now, true, ++hb));  // 2.5 s again, not 5 s
  }
  // A GUI that stops polling (back in the menu) restarts the delay as well.
  for (int i = 0; i < 60; ++i) {
    now += 50;
    CHECK_FALSE(assist.observe(now, true, hb));  // the same heartbeat count for 3 s
  }
  for (int i = 0; i < 70; ++i) {
    now += 50;
    CHECK_FALSE(assist.observe(now, true, ++hb));
  }
  assist.reset();
  CHECK(assist.sends() == 0);
}
