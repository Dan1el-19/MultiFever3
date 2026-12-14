#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <thread>

#include "fakes.hpp"
#include "mf3/sync/command_gate.hpp"

using namespace mf3::sync;
using namespace mf3::sync::test;
using mf3::bridge::AddCall;
using mf3::core::CmdKind;
using mf3::core::Errc;

namespace {

constexpr std::uint64_t kA = 0x1000;
constexpr std::uint64_t kB = 0x2000;
constexpr std::uint64_t kC = 0x3000;

EncodedCommand build(std::uint8_t b, std::uint64_t token) {
  return EncodedCommand{.kind = CmdKind::ApiCmd, .data = {1, b}, .bbox = {}, .local_token = token};
}

AddCall call(std::uint64_t command) { return AddCall{.command = command}; }

struct SimClassifier final : IOriginClassifier {
  std::set<std::uint64_t> simulation;
  Origin classify(EntryPoint, const AddCall& c) noexcept override {
    return simulation.contains(c.command) ? Origin::Simulation : Origin::Player;
  }
};

}  // namespace

TEST_CASE("passthrough: nothing is touched", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  put_command(kA, 24);
  CHECK(gate.on_add(call(kA), fake_read) == Verdict::PassToGame);
  CHECK(enc.calls == 0);
  CHECK(gate.drain().empty());
  CHECK(gate.stats().passed_passthrough == 1);
}

TEST_CASE("intercept: player command is suppressed and queued, in order", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 24);
  put_command(kB, 42);
  enc.prepared[kA] = build(1, 11);
  enc.prepared[kB] = build(2, 22);

  CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  CHECK(gate.on_add(call(kB), fake_read) == Verdict::Suppress);
  const auto out = gate.drain();
  REQUIRE(out.size() == 2);
  CHECK(std::get<OutboundCommand>(out[0]).command.local_token == 11);
  CHECK(std::get<OutboundCommand>(out[1]).command.data == mf3::core::Bytes{1, 2});
  CHECK(gate.drain().empty());
  CHECK(gate.stats().intercepted == 2);
  CHECK(gate.take_drops().empty());
}

TEST_CASE("simulation-origin commands pass untouched and are not sent", "[sync][gate]") {
  FakeEncoder enc;
  SimClassifier cls;
  CommandGate gate(enc, &cls);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 24);
  put_command(kB, 24);
  enc.prepared[kA] = build(1, 1);
  cls.simulation.insert(kB);

  CHECK(gate.on_add(call(kB), fake_read) == Verdict::PassToGame);
  CHECK(enc.calls == 0);
  CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  CHECK(gate.stats().passed_simulation == 1);
  CHECK(gate.drain().size() == 1);
}

TEST_CASE("saving the game passes locally and is neither encoded nor sent", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, mf3::bridge::kGameSaveType);
  CHECK(gate.on_add(call(kA), fake_read) == Verdict::PassToGame);
  CHECK(enc.calls == 0);
  CHECK(gate.drain().empty());
  CHECK(gate.take_drops().empty());
  CHECK(gate.stats().passed_local == 1);
  CHECK(gate.stats().dropped == 0);
}

TEST_CASE("game notification events pass locally and are neither encoded nor sent",
          "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_script_event(kA, "Notifications");
  CHECK(gate.on_add(call(kA), fake_read) == Verdict::PassToGame);
  CHECK(enc.calls == 0);
  CHECK(gate.drain().empty());
  CHECK(gate.take_drops().empty());
  CHECK(gate.stats().passed_local_event == 1);
  CHECK(gate.stats().dropped == 0);
}

TEST_CASE("other script events are still player input", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_script_event(kA, "mf3_ui");
  put_script_event(kB, "notifications");  // the id is matched exactly
  enc.prepared[kA] = build(1, 1);

  CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  CHECK(gate.drain().size() == 1);
  CHECK(gate.on_add(call(kB), fake_read) == Verdict::Suppress);
  const auto drops = gate.take_drops();
  REQUIRE(drops.size() == 1);
  CHECK(drops[0].reason == DropReason::EncodeFailed);
  CHECK(drops[0].type == mf3::bridge::kScriptingSendEventType);
  CHECK(gate.stats().passed_local_event == 0);
}

TEST_CASE("a script event whose data cannot be read is player input", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kC, mf3::bridge::kScriptingSendEventType);  // type byte only, no strings
  CHECK(gate.on_add(call(kC), fake_read) == Verdict::Suppress);
  CHECK(gate.stats().passed_local_event == 0);
  CHECK(gate.take_drops().size() == 1);
}

TEST_CASE("the game's own autosave is taken only by a synced intercepting gate (D-160)",
          "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  CHECK_FALSE(gate.take_game_autosave());  // passthrough: the game saves as it would alone
  gate.set_mode(GateMode::Intercept);
  CHECK_FALSE(gate.take_game_autosave());  // local saves: the game's dialog and command run
  gate.set_save_handling(SaveHandling::Synced);
  {
    const ReplayScope replay;
    CHECK_FALSE(gate.take_game_autosave());
  }
  CHECK(gate.drain().empty());
  CHECK(gate.take_game_autosave());
  const auto out = gate.drain();
  REQUIRE(out.size() == 1);
  const auto* save = std::get_if<OutboundSave>(&out.front());
  REQUIRE(save != nullptr);
  CHECK(save->is_auto);
  CHECK(save->local_token == 0);
  CHECK(gate.stats().game_autosaves_taken == 1);
  CHECK(enc.calls == 0);
  CHECK(gate.take_drops().empty());
}

TEST_CASE("a taken autosave on a full queue is dropped and still not left to the game (D-160)",
          "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr, 1);
  gate.set_mode(GateMode::Intercept);
  gate.set_save_handling(SaveHandling::Synced);
  CHECK(gate.take_game_autosave());
  CHECK(gate.take_game_autosave());
  CHECK(gate.drain().size() == 1);
  const auto drops = gate.take_drops();
  REQUIRE(drops.size() == 1);
  CHECK(drops.front().reason == DropReason::QueueFull);
  CHECK(drops.front().type == mf3::bridge::kGameSaveType);
  CHECK(gate.stats().game_autosaves_taken == 1);
}

TEST_CASE("replay on this thread passes through the hook", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 24);
  enc.prepared[kA] = build(1, 1);
  {
    const ReplayScope outer;
    const ReplayScope nested;
    CHECK(ReplayScope::active());
    CHECK(gate.on_add(call(kA), fake_read) == Verdict::PassToGame);
  }
  CHECK_FALSE(ReplayScope::active());
  CHECK(gate.stats().passed_replay == 1);
  CHECK(enc.calls == 0);
  CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
}

TEST_CASE("replay scope is per thread", "[sync][gate]") {
  const ReplayScope scope;
  bool other_thread_active = true;
  std::thread([&] { other_thread_active = ReplayScope::active(); }).join();
  CHECK_FALSE(other_thread_active);
}

TEST_CASE("fail-closed: unencodable commands are suppressed and reported", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 52);
  enc.failing.insert(kA);

  CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  // Unreadable type.
  CHECK(gate.on_add(call(0xDEAD0000), fake_read) == Verdict::Suppress);
  // Exception in the encoder.
  put_command(kB, 24);
  enc.throws = true;
  CHECK(gate.on_add(call(kB), fake_read) == Verdict::Suppress);

  const auto drops = gate.take_drops();
  REQUIRE(drops.size() == 3);
  CHECK(drops[0].reason == DropReason::EncodeFailed);
  CHECK(drops[0].error == Errc::BadValue);
  CHECK(drops[0].type == 52);
  CHECK(drops[1].reason == DropReason::UnknownType);
  CHECK(drops[2].reason == DropReason::Exception);
  CHECK(gate.drain().empty());
  CHECK(gate.stats().dropped == 3);
}

TEST_CASE("GameSetSpeed becomes a pause / speed target, odd speeds are dropped", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 17);
  put_command(kB, 17);
  put_command(kC, 17);
  enc.prepared[kA] = EncodedSpeed{.speedup = 0, .local_token = 5};
  enc.prepared[kB] = EncodedSpeed{.speedup = 2, .local_token = 6};
  enc.prepared[kC] = EncodedSpeed{.speedup = 8, .local_token = 7};

  CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  CHECK(gate.on_add(call(kB), fake_read) == Verdict::Suppress);
  CHECK(gate.on_add(call(kC), fake_read) == Verdict::Suppress);
  const auto out = gate.drain();
  REQUIRE(out.size() == 2);
  CHECK(std::get<OutboundSpeed>(out[0]).target.paused);
  CHECK(std::get<OutboundSpeed>(out[1]).target == SimTarget{.paused = false, .speed = 2});
  const auto drops = gate.take_drops();
  REQUIRE(drops.size() == 1);
  CHECK(drops[0].reason == DropReason::UnsupportedSpeed);
  CHECK(drops[0].speedup == 8);
  CHECK(drops[0].repeats == 1);
}

TEST_CASE("repeated identical drops fold into one entry with a count (D-154)", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 17);
  put_command(kB, 17);
  enc.prepared[kA] = EncodedSpeed{.speedup = 3, .local_token = 0};
  enc.prepared[kB] = EncodedSpeed{.speedup = 5, .local_token = 0};
  for (int i = 0; i < 100; ++i) {
    CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  }
  CHECK(gate.on_add(call(kB), fake_read) == Verdict::Suppress);
  const auto drops = gate.take_drops();
  REQUIRE(drops.size() == 2);
  CHECK(drops[0].speedup == 3);
  CHECK(drops[0].repeats == 100);
  CHECK(drops[1].speedup == 5);
  CHECK(drops[1].repeats == 1);
  CHECK(gate.stats().dropped == 101);
  CHECK(gate.take_drops().empty());
}

TEST_CASE("full queue: command is suppressed and counted, never executed", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr, 2);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 24);
  enc.prepared[kA] = build(1, 1);
  for (int i = 0; i < 5; ++i) {
    CHECK(gate.on_add(call(kA), fake_read) == Verdict::Suppress);
  }
  CHECK(gate.drain().size() == 2);
  const auto drops = gate.take_drops();
  REQUIRE(drops.size() == 1);
  CHECK(drops[0].reason == DropReason::QueueFull);
  CHECK(drops[0].repeats == 3);
  CHECK(gate.stats().dropped == 3);
}

TEST_CASE("other entry point uses the same decision path", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr);
  gate.set_mode(GateMode::Intercept);
  enc.prepared[kA] = build(1, 3);
  CHECK(gate.intercept(EntryPoint::ScriptEvent, call(kA), 27) == Verdict::Suppress);
  CHECK(gate.drain().size() == 1);
}

TEST_CASE("many threads hook concurrently", "[sync][gate]") {
  FakeEncoder enc;
  CommandGate gate(enc, nullptr, 100000);
  gate.set_mode(GateMode::Intercept);
  put_command(kA, 24);
  enc.prepared[kA] = build(1, 1);  // read-only for the threads below

  constexpr int kThreads = 4;
  constexpr int kPerThread = 500;
  std::atomic<int> suppressed{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < kPerThread; ++i) {
        if (gate.on_add(call(kA), fake_read) == Verdict::Suppress) {
          ++suppressed;
        }
      }
    });
  }
  std::size_t drained = 0;
  while (suppressed.load() < kThreads * kPerThread) {
    drained += gate.drain().size();
    std::this_thread::yield();
  }
  for (auto& th : threads) {
    th.join();
  }
  drained += gate.drain().size();
  CHECK(drained == static_cast<std::size_t>(kThreads * kPerThread));
}
