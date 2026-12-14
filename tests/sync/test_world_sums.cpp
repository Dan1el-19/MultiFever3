#include <catch2/catch_test_macros.hpp>

#include "fakes.hpp"
#include "mf3/core/sync/state_sum.hpp"
#include "mf3/sync/world_sums.hpp"

using namespace mf3::sync;
using mf3::core::kSumUnsampled;

namespace {

struct Probe {
  bool paused = true;
  bool idle = true;
  TimeMs now = 0;
  SettleProbe fn() {
    return [this]() { return WorldSettle{.paused = paused, .queue_idle = idle, .now = now}; };
  }
};

WorldReport report(std::uint64_t epoch) {
  return WorldReport{.epoch = epoch,
                     .money = 11,
                     .edges = 22,
                     .nodes = 33,
                     .accounts = 2,
                     .edge_count = 5,
                     .node_count = 6};
}

const mf3::core::SumEntry* lane(const std::vector<mf3::core::SumEntry>& sums, std::uint16_t id) {
  for (const auto& s : sums) {
    if (s.sum_id == id) return &s;
  }
  return nullptr;
}

struct Inner final : IStateSampler {
  std::vector<mf3::core::SumEntry> sample(mf3::core::Tick) override {
    return {{.sum_id = kLaneSimTick, .value = 5}};
  }
};

}  // namespace

TEST_CASE("the book asks for a read only when the world is paused, idle and quiet",
          "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 100);
  p.now = 1000;
  book.note_activity(950);
  CHECK_FALSE(book.want().has_value());  // 50 ms of quiet, 100 needed
  p.now = 1050;
  const auto epoch = book.want();
  REQUIRE(epoch.has_value());
  CHECK(*epoch == book.epoch());
  CHECK_FALSE(book.want().has_value());  // asked once for this state

  p.paused = false;
  book.note_activity(1060);
  p.now = 2000;
  CHECK_FALSE(book.want().has_value());  // not paused
  p.paused = true;
  p.idle = false;
  CHECK_FALSE(book.want().has_value());  // replay queue busy
  p.idle = true;
  CHECK(book.want().has_value());
}

TEST_CASE("a report is accepted for the current state only", "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  p.now = 10;
  const auto epoch = *book.want();
  CHECK(book.accept(report(epoch)).has_value());
  CHECK(book.settled_report().has_value());
  CHECK_FALSE(book.want().has_value());  // already read

  book.note_activity(11);  // a command ran
  p.now = 12;
  CHECK_FALSE(book.settled_report().has_value());
  CHECK_FALSE(book.accept(report(epoch)).has_value());  // stale epoch
  CHECK(book.want().has_value());
}

TEST_CASE("a report goes stale when the pause ends or the queue fills", "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  p.now = 10;
  REQUIRE(book.accept(report(*book.want())).has_value());
  p.paused = false;
  CHECK_FALSE(book.settled_report().has_value());
  p.paused = true;
  CHECK(book.settled_report().has_value());
  p.idle = false;
  CHECK_FALSE(book.settled_report().has_value());
}

TEST_CASE("a lost reply is asked for again after the retry delay", "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  p.now = 100;
  REQUIRE(book.want().has_value());
  p.now = 100 + WorldReportBook::kRetryMs - 1;
  CHECK_FALSE(book.want().has_value());
  p.now = 100 + WorldReportBook::kRetryMs;
  CHECK(book.want().has_value());
}

TEST_CASE("reset forgets the report and invalidates open requests", "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  p.now = 10;
  const auto epoch = *book.want();
  REQUIRE(book.accept(report(epoch)).has_value());
  book.reset();
  CHECK_FALSE(book.settled_report().has_value());
  CHECK_FALSE(book.accept(report(epoch)).has_value());
}

TEST_CASE("the sampler adds the three world lanes, or skips them", "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  Inner inner;
  std::vector<std::string> log;
  WorldSumSampler sampler(inner, &book, [&log](std::string_view l) { log.emplace_back(l); });

  p.now = 10;
  auto sums = sampler.sample(5);
  CHECK(lane(sums, kLaneSimTick)->value == 5);
  CHECK(lane(sums, kLaneFinance)->value == kSumUnsampled);
  CHECK(lane(sums, kLaneRoadEdges)->value == kSumUnsampled);
  CHECK(lane(sums, kLaneRoadNodes)->value == kSumUnsampled);
  CHECK(sampler.unsampled_ticks() == 1);

  REQUIRE(book.accept(report(*book.want())).has_value());
  sums = sampler.sample(10);
  CHECK(lane(sums, kLaneFinance)->value == 11);
  CHECK(lane(sums, kLaneRoadEdges)->value == 22);
  CHECK(lane(sums, kLaneRoadNodes)->value == 33);
  CHECK(sampler.sampled_ticks() == 1);
  REQUIRE(log.size() == 2);
  CHECK(log[1].find("edges=5 nodes=6") != std::string::npos);
}

TEST_CASE("an unreadable lane (digest 0) and the wildcard value never travel as digests",
          "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  Inner inner;
  WorldSumSampler sampler(inner, &book);
  p.now = 10;
  auto r = report(*book.want());
  r.edges = 0;              // the Lua side could not read the edges
  r.nodes = kSumUnsampled;  // a digest that equals the wildcard
  REQUIRE(book.accept(r).has_value());
  const auto sums = sampler.sample(5);
  CHECK(lane(sums, kLaneRoadEdges)->value == kSumUnsampled);
  CHECK(lane(sums, kLaneRoadNodes)->value == kSumUnsampled - 1);
}

TEST_CASE("without a source the sampler is transparent", "[world_sums]") {
  Inner inner;
  WorldSumSampler sampler(inner, nullptr);
  const auto sums = sampler.sample(5);
  CHECK(sums.size() == 1);
}

TEST_CASE("the world clock lane carries the update count of a sampled state", "[world_sums]") {
  // D-157: lane 10 lets the detector skip the world lanes of peers paused at different counts.
  Probe p;
  WorldReportBook book(p.fn(), 0);
  Inner inner;
  std::vector<std::string> log;
  WorldSumSampler sampler(inner, &book, [&log](std::string_view l) { log.emplace_back(l); });
  std::optional<std::int64_t> count = 4321;
  sampler.set_world_clock([&count]() { return count; });

  p.now = 10;
  auto sums = sampler.sample(5);  // no report yet: the clock is not read
  CHECK(lane(sums, kLaneWorldClock)->value == kSumUnsampled);

  REQUIRE(book.accept(report(*book.want())).has_value());
  sums = sampler.sample(10);
  CHECK(lane(sums, kLaneWorldClock)->value == 4321);
  CHECK(lane(sums, kLaneFinance)->value == 11);
  REQUIRE_FALSE(log.empty());
  CHECK(log.back().find("edges=5 nodes=6 updates=4321") != std::string::npos);

  count.reset();  // the counter is unknown
  sums = sampler.sample(15);
  CHECK(lane(sums, kLaneWorldClock)->value == kSumUnsampled);
  CHECK(log.back().find("updates=-") != std::string::npos);
}

TEST_CASE("without a world clock the sampler adds no clock lane", "[world_sums]") {
  Probe p;
  WorldReportBook book(p.fn(), 0);
  Inner inner;
  std::vector<std::string> log;
  WorldSumSampler sampler(inner, &book, [&log](std::string_view l) { log.emplace_back(l); });
  p.now = 10;
  REQUIRE(book.accept(report(*book.want())).has_value());
  const auto sums = sampler.sample(10);
  CHECK(lane(sums, kLaneWorldClock) == nullptr);
  CHECK(log.back().find("updates=") == std::string::npos);
}
