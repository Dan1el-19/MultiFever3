#include <catch2/catch_test_macros.hpp>

#include "mf3/core/sync/state_sum.hpp"

using namespace mf3::core;

namespace {

StateSum sums(WorldNonce nonce, Tick tick, std::vector<SumEntry> entries) {
  return StateSum{nonce, tick, std::move(entries)};
}

}  // namespace

TEST_CASE("sum ticks follow the interval", "[state_sum]") {
  REQUIRE(is_sum_tick(0, 60));
  REQUIRE(is_sum_tick(120, 60));
  REQUIRE_FALSE(is_sum_tick(121, 60));
  REQUIRE_FALSE(is_sum_tick(120, 0));  // 0 disables the check
}

TEST_CASE("matching sums produce no finding in either arrival order", "[state_sum]") {
  const auto s = sums(1, 60, {{1, 100}, {2, 7}});
  {
    DesyncDetector d(1);
    REQUIRE(d.record_host(s)->empty());
    REQUIRE(d.record_client(5, s)->empty());
  }
  {
    DesyncDetector d(1);
    REQUIRE(d.record_client(5, s)->empty());
    REQUIRE(d.record_host(s)->empty());
  }
}

TEST_CASE("a differing value is reported with the first diverging sum", "[state_sum]") {
  const auto host = sums(1, 60, {{1, 100}, {2, 7}, {3, 55}});
  const auto client = sums(1, 60, {{1, 100}, {2, 8}, {3, 56}});

  SECTION("client after host") {
    DesyncDetector d(1);
    REQUIRE(d.record_host(host)->empty());
    const auto f = d.record_client(5, client);
    REQUIRE(f.has_value());
    REQUIRE(*f == std::vector<DesyncFinding>{{5, 60, 2}});
  }
  SECTION("host after client") {
    DesyncDetector d(1);
    REQUIRE(d.record_client(5, client)->empty());
    const auto f = d.record_host(host);
    REQUIRE(f.has_value());
    REQUIRE(*f == std::vector<DesyncFinding>{{5, 60, 2}});
  }
}

TEST_CASE("order of entries inside a message does not matter", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{3, 3}, {1, 1}, {2, 2}}))->empty());
  REQUIRE(d.record_client(5, sums(1, 60, {{2, 2}, {3, 3}, {1, 1}}))->empty());
}

TEST_CASE("a sum present on one side only is a mismatch", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 1}, {2, 2}}))->empty());
  const auto f = d.record_client(5, sums(1, 60, {{1, 1}}));
  REQUIRE(*f == std::vector<DesyncFinding>{{5, 60, 2}});
  const auto g = d.record_client(6, sums(1, 60, {{0, 9}, {1, 1}, {2, 2}}));
  REQUIRE(*g == std::vector<DesyncFinding>{{6, 60, 0}});
}

TEST_CASE("several clients waiting for the host are all checked", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_client(1, sums(1, 60, {{1, 10}}))->empty());
  REQUIRE(d.record_client(2, sums(1, 60, {{1, 11}}))->empty());
  REQUIRE(d.record_client(3, sums(1, 60, {{1, 10}}))->empty());
  const auto f = d.record_host(sums(1, 60, {{1, 10}}));
  REQUIRE(f.has_value());
  REQUIRE(*f == std::vector<DesyncFinding>{{2, 60, 1}});
}

TEST_CASE("sums for different ticks are independent", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 1}}))->empty());
  REQUIRE(d.record_host(sums(1, 120, {{1, 2}}))->empty());
  REQUIRE(d.record_client(5, sums(1, 120, {{1, 2}}))->empty());
  REQUIRE(d.record_client(5, sums(1, 60, {{1, 9}}))->size() == 1);
}

TEST_CASE("invalid input is rejected", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(2, 60, {{1, 1}})).error() == Errc::WrongNonce);
  REQUIRE(d.record_client(5, sums(2, 60, {{1, 1}})).error() == Errc::WrongNonce);
  REQUIRE(d.record_host(sums(1, 60, {{1, 1}, {1, 2}})).error() == Errc::DuplicateSum);
  REQUIRE(d.record_client(5, sums(1, 60, {{4, 1}, {4, 1}})).error() == Errc::DuplicateSum);
}

TEST_CASE("old entries are pruned outside the window", "[state_sum]") {
  DesyncDetector d(1, /*window_ticks=*/10);
  REQUIRE(d.record_host(sums(1, 100, {{1, 1}}))->empty());
  REQUIRE(d.record_host(sums(1, 200, {{1, 1}}))->empty());  // tick 100 is now outside the window
  // The client's late sums for tick 100 find no host entry, so they just wait (no finding).
  REQUIRE(d.record_client(5, sums(1, 100, {{1, 999}}))->empty());
  // An in-window tick is still compared.
  REQUIRE(d.record_client(5, sums(1, 200, {{1, 2}}))->size() == 1);
}

TEST_CASE("reset forgets the previous session", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 1}}))->empty());
  d.reset(2);
  REQUIRE(d.record_client(5, sums(1, 60, {{1, 1}})).error() == Errc::WrongNonce);
  REQUIRE(d.record_client(5, sums(2, 60, {{1, 99}}))->empty());  // old host sums are gone
}

TEST_CASE("an unsampled lane on either side is skipped, the others are still compared",
          "[state_sum]") {
  const auto host = sums(1, 60, {{1, 100}, {8, kSumUnsampled}, {9, 5}});
  const auto client = sums(1, 60, {{1, 100}, {8, 777}, {9, 5}});

  SECTION("host unsampled") {
    DesyncDetector d(1);
    REQUIRE(d.record_host(host)->empty());
    REQUIRE(d.record_client(5, client)->empty());
  }
  SECTION("client unsampled, other order") {
    DesyncDetector d(1);
    REQUIRE(d.record_client(5, host)->empty());
    REQUIRE(d.record_host(client)->empty());
  }
  SECTION("a real difference next to an unsampled lane is still found") {
    DesyncDetector d(1);
    const auto other = sums(1, 60, {{1, 100}, {8, 777}, {9, 6}});
    REQUIRE(d.record_host(host)->empty());
    REQUIRE(*d.record_client(5, other) == std::vector<DesyncFinding>{{5, 60, 9}});
  }
  SECTION("both sides unsampled") {
    DesyncDetector d(1);
    REQUIRE(d.record_host(host)->empty());
    REQUIRE(d.record_client(5, host)->empty());
  }
}

TEST_CASE("a lane missing on one side is a mismatch even when the other is unsampled",
          "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 100}, {8, kSumUnsampled}}))->empty());
  REQUIRE(*d.record_client(5, sums(1, 60, {{1, 100}})) == std::vector<DesyncFinding>{{5, 60, 8}});
}

TEST_CASE("a digest never takes the wildcard value", "[state_sum]") {
  REQUIRE(sum_value_from_digest(kSumUnsampled) != kSumUnsampled);
  REQUIRE(sum_value_from_digest(42) == 42);
  REQUIRE(sum_value_from_digest(0) == 0);
}

TEST_CASE("different world clocks skip the guarded lanes only", "[state_sum]") {
  // D-157: the peers paused at different simulation update counts, so balances and road sums
  // describe different moments. Lane 2 (not guarded) is still compared.
  const auto host = sums(1, 60, {{1, 100}, {2, 7}, {8, 11}, {9, 12}, {kSumWorldClock, 5000}});
  const auto same_rest = sums(1, 60, {{1, 101}, {2, 7}, {8, 13}, {9, 14}, {kSumWorldClock, 5868}});
  const auto other_rest = sums(1, 60, {{1, 101}, {2, 8}, {8, 13}, {9, 14}, {kSumWorldClock, 5868}});

  SECTION("client after host") {
    DesyncDetector d(1);
    REQUIRE(d.record_host(host)->empty());
    REQUIRE(d.record_client(5, same_rest)->empty());
    REQUIRE(d.clock_skips() == 1);
  }
  SECTION("host after client") {
    DesyncDetector d(1);
    REQUIRE(d.record_client(5, same_rest)->empty());
    REQUIRE(d.record_host(host)->empty());
    REQUIRE(d.clock_skips() == 1);
  }
  SECTION("an unguarded lane still diverges") {
    DesyncDetector d(1);
    REQUIRE(d.record_host(host)->empty());
    const auto f = d.record_client(5, other_rest);
    REQUIRE(f->size() == 1);
    REQUIRE((*f)[0].sum_id == 2);
  }
}

TEST_CASE("equal world clocks compare the guarded lanes", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 100}, {8, 11}, {kSumWorldClock, 5000}}))->empty());
  const auto f = d.record_client(5, sums(1, 60, {{1, 100}, {8, 12}, {kSumWorldClock, 5000}}));
  REQUIRE(f->size() == 1);
  REQUIRE((*f)[0].sum_id == 8);
  REQUIRE(d.clock_skips() == 0);
}

TEST_CASE("an unsampled world clock does not skip anything", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 100}, {kSumWorldClock, kSumUnsampled}}))->empty());
  const auto f = d.record_client(5, sums(1, 60, {{1, 101}, {kSumWorldClock, 5000}}));
  REQUIRE(f->size() == 1);
  REQUIRE((*f)[0].sum_id == 1);
  REQUIRE(d.clock_skips() == 0);
}

TEST_CASE("a guarded lane missing on one side is still a mismatch", "[state_sum]") {
  DesyncDetector d(1);
  REQUIRE(d.record_host(sums(1, 60, {{1, 100}, {8, 3}, {kSumWorldClock, 5000}}))->empty());
  const auto f = d.record_client(5, sums(1, 60, {{1, 100}, {kSumWorldClock, 5001}}));
  REQUIRE(f->size() == 1);
  REQUIRE((*f)[0].sum_id == 8);
}
