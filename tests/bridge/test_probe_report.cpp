#include <array>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "mf3/bridge/probe_report.hpp"

using mf3::bridge::AllocProbeCase;
using mf3::bridge::AllocVerdict;
using mf3::bridge::classify_alloc_case;
using mf3::bridge::combine_alloc_verdicts;
using mf3::bridge::format_alloc_case;
using mf3::bridge::GameTimeProbe;
using mf3::bridge::GameTimeProbeSample;

namespace {

// A 40 character variable as the game's wrapper returns it: 41 bytes asked for, so a block of
// the process heap of at least that size.
AllocProbeCase small_case() {
  return {.name = "long",
          .expected_size = 40,
          .size = 40,
          .capacity = 47,
          .content_ok = true,
          .data = 0x1000,
          .stored_block = 0,
          .heap_size_data = 48,
          .heap_size_block = -1};
}

// A 5000 character variable: 5001 bytes asked for, so the over-aligned layout. The block
// starts 20 bytes before the data (within 8..39), which sits on a 32 byte boundary.
AllocProbeCase big_case() {
  return {.name = "huge",
          .expected_size = 5000,
          .size = 5000,
          .capacity = 5000,
          .content_ok = true,
          .data = 0x20000,
          .stored_block = 0x20000 - 20,
          .heap_size_data = -1,
          .heap_size_block = 5001 + 39};
}

}  // namespace

TEST_CASE("a small string on the process heap", "[probe][alloc]") {
  CHECK(classify_alloc_case(small_case()) == AllocVerdict::ProcessHeap);
}

TEST_CASE("a small string that is not a block of the process heap", "[probe][alloc]") {
  AllocProbeCase value = small_case();
  value.heap_size_data = -1;
  CHECK(classify_alloc_case(value) == AllocVerdict::NotProcessHeap);
  value.heap_size_data = 10;  // a block, but smaller than the string needs
  CHECK(classify_alloc_case(value) == AllocVerdict::NotProcessHeap);
}

TEST_CASE("a big string with the over-aligned layout", "[probe][alloc]") {
  CHECK(classify_alloc_case(big_case()) == AllocVerdict::ProcessHeap);

  AllocProbeCase elsewhere = big_case();
  elsewhere.heap_size_block = -1;
  CHECK(classify_alloc_case(elsewhere) == AllocVerdict::NotProcessHeap);
}

TEST_CASE("a big string laid out differently", "[probe][alloc]") {
  AllocProbeCase value = big_case();
  value.data = 0x20008;  // not 32 byte aligned
  value.stored_block = value.data - 20;
  CHECK(classify_alloc_case(value) == AllocVerdict::LayoutDiffers);

  value = big_case();
  value.stored_block = 0;  // the pointer before the data could not be read
  CHECK(classify_alloc_case(value) == AllocVerdict::LayoutDiffers);

  value = big_case();
  value.stored_block = value.data - 4;  // closer than a pointer
  CHECK(classify_alloc_case(value) == AllocVerdict::LayoutDiffers);

  value = big_case();
  value.stored_block = value.data - 64;  // farther than the padding
  CHECK(classify_alloc_case(value) == AllocVerdict::LayoutDiffers);

  value = big_case();
  value.stored_block = value.data + 8;  // behind the data
  CHECK(classify_alloc_case(value) == AllocVerdict::LayoutDiffers);
}

TEST_CASE("the threshold is on capacity plus one, as in the STL", "[probe][alloc]") {
  AllocProbeCase value = big_case();
  value.expected_size = 4090;
  value.size = 4090;
  value.capacity = 4094;  // 4095 bytes: the plain path
  value.data = 0x30010;
  value.stored_block = 0;
  value.heap_size_data = 4095;
  CHECK(classify_alloc_case(value) == AllocVerdict::ProcessHeap);

  value.capacity = 4095;  // 4096 bytes: the over-aligned path, which this layout is not
  CHECK(classify_alloc_case(value) == AllocVerdict::LayoutDiffers);
}

TEST_CASE("what the probe cannot see is inconclusive", "[probe][alloc]") {
  AllocProbeCase value = small_case();
  value.expected_size = 10;  // fits inside the string: says nothing about the allocator
  CHECK(classify_alloc_case(value) == AllocVerdict::Inconclusive);

  value = small_case();
  value.size = 0;  // the variable was not found
  value.capacity = 15;
  value.data = 0;
  CHECK(classify_alloc_case(value) == AllocVerdict::Inconclusive);

  value = small_case();
  value.content_ok = false;
  CHECK(classify_alloc_case(value) == AllocVerdict::Inconclusive);

  value = small_case();
  value.capacity = 10;  // below the length: not a string we understand
  CHECK(classify_alloc_case(value) == AllocVerdict::Inconclusive);

  value = small_case();
  value.capacity = 15;  // inside the string although the text is longer
  CHECK(classify_alloc_case(value) == AllocVerdict::Inconclusive);
}

TEST_CASE("one verdict for a run", "[probe][alloc]") {
  using V = AllocVerdict;
  CHECK(combine_alloc_verdicts({}) == V::Inconclusive);
  const std::array<V, 2> good{V::ProcessHeap, V::ProcessHeap};
  CHECK(combine_alloc_verdicts(good) == V::ProcessHeap);
  const std::array<V, 3> one_bad{V::ProcessHeap, V::NotProcessHeap, V::Inconclusive};
  CHECK(combine_alloc_verdicts(one_bad) == V::NotProcessHeap);
  const std::array<V, 2> layout{V::LayoutDiffers, V::ProcessHeap};
  CHECK(combine_alloc_verdicts(layout) == V::LayoutDiffers);
  const std::array<V, 2> unclear{V::ProcessHeap, V::Inconclusive};
  CHECK(combine_alloc_verdicts(unclear) == V::Inconclusive);
}

TEST_CASE("an allocator probe line names the case and the verdict", "[probe][alloc]") {
  const std::string line = format_alloc_case(small_case(), AllocVerdict::ProcessHeap);
  CHECK(line.find("case=long") != std::string::npos);
  CHECK(line.find("len=40") != std::string::npos);
  CHECK(line.find("heapsize_data=48") != std::string::npos);
  CHECK(line.find("verdict=process_heap") != std::string::npos);
  CHECK(line.find('\n') == std::string::npos);
}

namespace {

GameTimeProbeSample hook_sample(std::uint32_t thread, std::uint32_t time_us, std::int32_t ticks,
                                std::int32_t updates, std::uint64_t engine = 0x1000,
                                bool same_engine = true, std::uint64_t object = 0xA0) {
  return {.thread = thread,
          .time_us = time_us,
          .readable = true,
          .ticks = ticks,
          .updates = updates,
          .object = object,
          .engine = engine,
          .engine_is_update_engine = same_engine};
}

GameTimeProbeSample update_sample(std::uint32_t thread, std::uint32_t time_us, std::int32_t ticks,
                                  std::int32_t updates, std::uint64_t call) {
  return {.thread = thread,
          .time_us = time_us,
          .readable = true,
          .ticks = ticks,
          .updates = updates,
          .update_calls = call};
}

}  // namespace

TEST_CASE("the first hook calls are logged one by one, then only counted", "[probe][time]") {
  GameTimeProbe probe;
  const std::string first = probe.on_hook(hook_sample(7, 1000, 100, 60));
  CHECK(first.find("gametime hook n=1 tid=7") != std::string::npos);
  CHECK(first.find("ticks=100 updates=60") != std::string::npos);
  CHECK(first.back() == '\n');

  for (std::uint32_t i = 1; i < GameTimeProbe::kDetailHooks; ++i) {
    CHECK_FALSE(
        probe.on_hook(hook_sample(7, 1000 + i * 1000, 100 + static_cast<int>(i), 60)).empty());
  }
  CHECK(probe.on_hook(hook_sample(7, 999000, 200, 61)).empty());
  CHECK(probe.hook_calls() == GameTimeProbe::kDetailHooks + 1);
}

TEST_CASE("the hook value is compared with the Update before and after it", "[probe][time]") {
  GameTimeProbe probe;
  // Update sees 60; the hook then sees 61 (already increased), the next Update sees 61.
  static_cast<void>(probe.on_update(update_sample(3, 0, 100, 60, 1)));
  static_cast<void>(probe.on_hook(hook_sample(3, 100, 101, 61)));
  static_cast<void>(probe.on_update(update_sample(3, 200, 101, 61, 2)));
  const std::string summary = probe.summary();
  // Against the previous Update: +1. Against the next one: 0.
  CHECK(summary.find("<=-2/-1/0/+1/>=+2: 0/0/0/1/0") != std::string::npos);
  CHECK(summary.find("hook before an Update minus that Update (updateCount) <=-2/-1/0/+1/>=+2: "
                     "0/0/1/0/0") != std::string::npos);
}

TEST_CASE("calls and rate over the span", "[probe][time]") {
  GameTimeProbe probe;
  // 11 calls, 100 ms apart: 10 gaps = 1 s span, 11 calls per second.
  for (std::uint32_t i = 0; i < 11; ++i) {
    static_cast<void>(probe.on_hook(hook_sample(5, i * 100'000, 10 + static_cast<int>(i), 5)));
  }
  const std::string summary = probe.summary();
  CHECK(summary.find("GameTimeChanged: calls=11 unreadable=0 span_ms=1000 rate_per_s=11.00") !=
        std::string::npos);
  CHECK(summary.find("gap_us_min/avg/max=100000/100000/100000") != std::string::npos);
  CHECK(summary.find("threads(tid:calls)=5:11") != std::string::npos);
}

TEST_CASE("the clock wrap does not make a gap", "[probe][time]") {
  GameTimeProbe probe;
  static_cast<void>(probe.on_hook(hook_sample(1, 0xFFFFFF00U, 1, 1)));
  static_cast<void>(probe.on_hook(hook_sample(1, 0x100U, 2, 2)));  // 512 us later
  CHECK(probe.summary().find("span_ms=0 ") != std::string::npos);
  CHECK(probe.summary().find("gap_us_min/avg/max=512/512/512") != std::string::npos);
}

TEST_CASE("counter movement and a paused game", "[probe][time]") {
  GameTimeProbe probe;
  static_cast<void>(probe.on_hook(hook_sample(1, 0, 100, 50)));
  static_cast<void>(probe.on_hook(hook_sample(1, 10, 101, 51)));  // both +1
  static_cast<void>(probe.on_hook(hook_sample(1, 20, 102, 51)));  // paused: ticks grew, updates not
  static_cast<void>(probe.on_hook(hook_sample(1, 30, 105, 53)));  // jumped
  static_cast<void>(probe.on_hook(hook_sample(1, 40, 90, 40)));   // went back
  const std::string summary = probe.summary();
  CHECK(summary.find("updateCount back/same/+1/more=1/1/1/1") != std::string::npos);
  CHECK(summary.find("tickCount back/same/+1/more=1/0/2/1") != std::string::npos);
  CHECK(summary.find("ticks_grew_while_updates_stood=1") != std::string::npos);
}

TEST_CASE("a different engine in the same object means a new world", "[probe][time]") {
  GameTimeProbe probe;
  static_cast<void>(probe.on_hook(hook_sample(1, 0, 1, 1, 0x1000)));
  const std::string change = probe.on_hook(hook_sample(1, 10, 1, 1, 0x2000, false));
  CHECK(change.find("engine read in GameTimeChanged changed 0x1000 -> 0x2000 (object 0xa0") !=
        std::string::npos);
  const std::string summary = probe.summary();
  CHECK(summary.find("object#1(0xa0) hook minus last Update") != std::string::npos);
  CHECK(summary.find("engine equals the Update's: 1 of 2 calls; engine changes=1") !=
        std::string::npos);
}

TEST_CASE("two objects taking turns are told apart", "[probe][time]") {
  GameTimeProbe probe;
  // Object A has the Update's engine, object B another one. Each is called once per step,
  // both with the same counter: read together this looks like an engine that changes at every
  // call, read apart there is no change at all.
  static_cast<void>(probe.on_update(update_sample(1, 0, 10, 100, 1)));
  for (int step = 0; step < 5; ++step) {
    const std::uint32_t t = 100U + 10U * static_cast<std::uint32_t>(step);
    static_cast<void>(probe.on_hook(hook_sample(1, t, 11 + step, 101 + step, 0x1000, true, 0xA0)));
    static_cast<void>(probe.on_hook(hook_sample(1, t + 1, 11 + step, 101 + step, 0x2000, false,
                                                0xB0)));
    static_cast<void>(
        probe.on_update(update_sample(1, t + 5, 11 + step, 101 + step, 2U + static_cast<unsigned>(step))));
  }
  const std::string summary = probe.summary();
  CHECK(summary.find("hook objects=2") != std::string::npos);
  CHECK(summary.find("engine changes (per object)=0") != std::string::npos);
  CHECK(summary.find("object#1(0xa0) hook minus last Update") != std::string::npos);
  CHECK(summary.find("object#2(0xb0) hook minus last Update") != std::string::npos);
  CHECK(summary.find("engine equals the Update's: 5 of 5 calls") != std::string::npos);
  CHECK(summary.find("engine equals the Update's: 0 of 5 calls") != std::string::npos);
  CHECK(summary.find("object#1(0xa0): calls=5") != std::string::npos);
  CHECK(summary.find("object#2(0xb0): calls=5") != std::string::npos);
}

TEST_CASE("objects past the table are only counted", "[probe][time]") {
  GameTimeProbe probe;
  for (std::uint64_t o = 0; o < GameTimeProbe::kMaxObjects + 3; ++o) {
    static_cast<void>(probe.on_hook(hook_sample(1, static_cast<std::uint32_t>(o), 1, 1, 0x1000, true,
                                                0x100 + o)));
  }
  CHECK(probe.summary().find("calls of further ones=3") != std::string::npos);
}

TEST_CASE("an unreadable sample is counted and does not move the counters", "[probe][time]") {
  GameTimeProbe probe;
  static_cast<void>(probe.on_hook(hook_sample(1, 0, 100, 50)));
  GameTimeProbeSample bad = hook_sample(1, 10, 0, 0);
  bad.readable = false;
  static_cast<void>(probe.on_hook(bad));
  static_cast<void>(probe.on_hook(hook_sample(1, 20, 101, 51)));
  const std::string summary = probe.summary();
  CHECK(summary.find("calls=3 unreadable=1") != std::string::npos);
  CHECK(summary.find("updateCount back/same/+1/more=0/0/1/0") != std::string::npos);
}

TEST_CASE("threads past the table are only counted", "[probe][time]") {
  GameTimeProbe probe;
  for (std::uint32_t thread = 1; thread <= GameTimeProbe::kMaxThreads + 2; ++thread) {
    static_cast<void>(probe.on_update(update_sample(thread, thread * 10, 1, 1, thread)));
  }
  CHECK(probe.summary().find("other_threads=2") != std::string::npos);
}

TEST_CASE("take_summary is empty until something new arrives", "[probe][time]") {
  GameTimeProbe probe;
  CHECK(probe.take_summary().empty());
  static_cast<void>(probe.on_update(update_sample(1, 0, 1, 1, 1)));
  CHECK_FALSE(probe.take_summary().empty());
  CHECK(probe.take_summary().empty());
  static_cast<void>(probe.on_hook(hook_sample(1, 5, 1, 1)));
  CHECK_FALSE(probe.take_summary().empty());
}
