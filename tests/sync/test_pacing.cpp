#include <catch2/catch_test_macros.hpp>

#include "mf3/sync/sim_control.hpp"
#include "mf3/sync/tick_pacing.hpp"

using namespace mf3::sync;

TEST_CASE("speedup maps onto the protocol's pause and speeds", "[sync][sim_control]") {
  CHECK(sim_target_from_speedup(0) == SimTarget{.paused = true, .speed = 0});
  CHECK(sim_target_from_speedup(1) == SimTarget{.paused = false, .speed = 1});
  CHECK(sim_target_from_speedup(2) == SimTarget{.paused = false, .speed = 2});
  CHECK(sim_target_from_speedup(4) == SimTarget{.paused = false, .speed = 4});
  CHECK_FALSE(sim_target_from_speedup(3).has_value());
  CHECK_FALSE(sim_target_from_speedup(8).has_value());
  CHECK_FALSE(sim_target_from_speedup(-1).has_value());
}

TEST_CASE("steps per tick: none while paused, scaled by speed", "[sync][pacing]") {
  const TickMapConfig cfg{.steps_per_tick_1x = 3};
  CHECK(steps_for_tick(cfg, true, 4) == 0);
  CHECK(steps_for_tick(cfg, false, 0) == 0);
  CHECK(steps_for_tick(cfg, false, 1) == 3);
  CHECK(steps_for_tick(cfg, false, 4) == 12);
}

TEST_CASE("tick timer: fixed cadence", "[sync][pacing]") {
  TickTimer t(5);  // 200 ms
  CHECK(t.interval_ms() == 200);
  CHECK(t.due(1000));  // first call starts the clock
  t.on_tick(1000);
  CHECK_FALSE(t.due(1100));
  CHECK(t.due(1200));
  t.on_tick(1200);
  CHECK_FALSE(t.due(1399));
  CHECK(t.due(1400));
}

TEST_CASE("tick timer: bounded catch-up, then lost time is forgotten", "[sync][pacing]") {
  TickTimer t(5, 2);
  REQUIRE(t.due(0));
  t.on_tick(0);
  // A stall of 10 s: a burst is allowed, but not 50 ticks in a row.
  int burst = 0;
  const TimeMs now = 10000;
  while (t.due(now) && burst < 100) {
    t.on_tick(now);
    ++burst;
  }
  CHECK(burst <= 4);
  CHECK(burst >= 1);
  CHECK_FALSE(t.due(now));
  CHECK(t.due(now + 200));
}

TEST_CASE("tick timer: rate 0 does not divide by zero", "[sync][pacing]") {
  TickTimer t(0);
  CHECK(t.interval_ms() == 1000);
}
