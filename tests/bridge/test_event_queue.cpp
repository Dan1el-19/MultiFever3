#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <thread>
#include <vector>

#include "mf3/bridge/event_queue.hpp"

namespace {

using namespace mf3::bridge;

LogEvent event(std::uint32_t value) {
  return {.kind = EventKind::ScriptRun, .thread = 1, .value = value};
}

}  // namespace

TEST_CASE("events come out in the order they went in", "[event_queue]") {
  const auto queue = std::make_unique<EventQueue>();
  for (std::uint32_t i = 0; i < 5; ++i) CHECK(queue->push(event(i)).queued);

  std::array<LogEvent, 3> out{};
  REQUIRE(queue->drain(out) == 3);
  CHECK(out[0].value == 0);
  CHECK(out[2].value == 2);
  REQUIRE(queue->drain(out) == 2);
  CHECK(out[0].value == 3);
  CHECK(out[1].value == 4);
  CHECK(queue->drain(out) == 0);
}

TEST_CASE("a full queue drops the event and says so, it never waits", "[event_queue]") {
  const auto queue = std::make_unique<EventQueue>();
  for (std::size_t i = 0; i < EventQueue::kCapacity; ++i) {
    REQUIRE(queue->push(event(static_cast<std::uint32_t>(i))).queued);
  }

  const auto dropped = queue->push(event(999999));

  CHECK_FALSE(dropped.queued);
  CHECK(dropped.wake);
  CHECK(queue->dropped() == 1);
  std::array<LogEvent, 1> out{};
  REQUIRE(queue->drain(out) == 1);
  CHECK(out[0].value == 0);             // the oldest is kept, the new one was lost
  CHECK(queue->push(event(1)).queued);  // room again
}

TEST_CASE("the writer is woken once the queue is half full", "[event_queue]") {
  const auto queue = std::make_unique<EventQueue>();
  for (std::size_t i = 0; i + 1 < EventQueue::kCapacity / 2; ++i) {
    CHECK_FALSE(queue->push(event(0)).wake);
  }

  CHECK(queue->push(event(0)).wake);
}

TEST_CASE("the ring wraps around", "[event_queue]") {
  const auto queue = std::make_unique<EventQueue>();
  std::array<LogEvent, 64> out{};
  std::uint32_t next = 0;
  std::uint32_t expected = 0;
  for (int round = 0; round < 3 * static_cast<int>(EventQueue::kCapacity) / 64; ++round) {
    for (int i = 0; i < 64; ++i) REQUIRE(queue->push(event(next++)).queued);
    REQUIRE(queue->drain(out) == 64);
    for (const LogEvent& e : out) CHECK(e.value == expected++);
  }
}

TEST_CASE("several threads push while one drains: nothing is lost or invented", "[event_queue]") {
  const auto queue = std::make_unique<EventQueue>();
  constexpr int kThreads = 4;
  constexpr std::uint32_t kPerThread = 5000;
  std::atomic<std::uint64_t> queued{0};
  std::atomic<int> running{kThreads};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (std::uint32_t i = 0; i < kPerThread; ++i) {
        if (queue->push(event(i)).queued) queued.fetch_add(1);
      }
      running.fetch_sub(1);
    });
  }
  std::uint64_t drained = 0;
  std::array<LogEvent, 256> out{};
  while (running.load() != 0) drained += queue->drain(out);
  for (auto& thread : threads) thread.join();
  for (std::size_t count = queue->drain(out); count != 0; count = queue->drain(out)) {
    drained += count;
  }

  CHECK(drained == queued.load());
  CHECK(queued.load() + queue->dropped() == std::uint64_t{kThreads} * kPerThread);
}
