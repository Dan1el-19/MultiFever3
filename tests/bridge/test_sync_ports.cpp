#include <catch2/catch_test_macros.hpp>
#include <string>

#include "fake_add.hpp"
#include "mf3/bridge/sync_ports.hpp"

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
