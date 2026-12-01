#include <catch2/catch_test_macros.hpp>

#include "mf3/core/lockstep/barrier.hpp"

using namespace mf3::core;

namespace {

TickBundle bundle(WorldNonce nonce, Tick target, Tick granted, std::vector<BundleCmd> cmds = {}) {
  return TickBundle{nonce, target, granted, false, 1, std::move(cmds)};
}

BundleCmd bc(std::uint64_t seq) { return BundleCmd{1, 1, seq, CmdKind::ApiCmd, {9}}; }

}  // namespace

TEST_CASE("barrier is closed until a bundle arrives", "[barrier]") {
  TickBarrier b(1, 10);
  REQUIRE_FALSE(b.may_simulate());
  REQUIRE(b.commands_for_next().empty());
  REQUIRE(b.complete_tick().error() == Errc::OutOfOrder);

  REQUIRE(b.on_bundle(bundle(1, 10, 10, {bc(1)})).has_value());
  REQUIRE(b.may_simulate());
  REQUIRE(b.commands_for_next().size() == 1);

  const auto done = b.complete_tick();
  REQUIRE(done.has_value());
  REQUIRE(done->completed_tick == 10);
  REQUIRE(done->world_session_nonce == 1);
  REQUIRE(b.next_tick() == 11);
  REQUIRE_FALSE(b.may_simulate());  // pauses until the next bundle
}

TEST_CASE("a bundle can grant several command-free ticks", "[barrier]") {
  TickBarrier b(1, 0);
  REQUIRE(b.on_bundle(bundle(1, 0, 2, {bc(1)})).has_value());
  REQUIRE(b.commands_for_next().size() == 1);  // tick 0
  REQUIRE(b.complete_tick().has_value());
  REQUIRE(b.may_simulate());
  REQUIRE(b.commands_for_next().empty());  // tick 1 is idle
  REQUIRE(b.complete_tick().has_value());
  REQUIRE(b.commands_for_next().empty());  // tick 2 is idle
  REQUIRE(b.complete_tick().has_value());
  REQUIRE_FALSE(b.may_simulate());

  REQUIRE(b.on_bundle(bundle(1, 3, 3, {bc(2)})).has_value());
  REQUIRE(b.commands_for_next().size() == 1);
}

TEST_CASE("bundles must be contiguous and match the session", "[barrier]") {
  TickBarrier b(1, 5);
  REQUIRE(b.on_bundle(bundle(2, 5, 5)).error() == Errc::WrongNonce);
  REQUIRE(b.on_bundle(bundle(1, 6, 6)).error() == Errc::OutOfOrder);  // gap
  REQUIRE(b.on_bundle(bundle(1, 4, 4)).error() == Errc::OutOfOrder);  // too old
  REQUIRE(b.on_bundle(bundle(1, 5, 4)).error() == Errc::BadValue);    // granted < target
  REQUIRE(b.on_bundle(bundle(1, 5, 5)).has_value());
  REQUIRE(b.on_bundle(bundle(1, 5, 5)).error() == Errc::OutOfOrder);  // duplicate
  REQUIRE(b.on_bundle(bundle(1, 6, 6)).has_value());
}

TEST_CASE("buffered lead is bounded", "[barrier]") {
  TickBarrier b(1, 0, /*max_lead_ticks=*/4);
  for (Tick t = 0; t < 4; ++t) {
    REQUIRE(b.on_bundle(bundle(1, t, t)).has_value());
  }
  REQUIRE(b.on_bundle(bundle(1, 4, 4)).error() == Errc::TooLarge);
  REQUIRE(b.complete_tick().has_value());  // simulation catches up by one
  REQUIRE(b.on_bundle(bundle(1, 4, 4)).has_value());
}

TEST_CASE("a hostile granted_tick cannot overflow the lead check", "[barrier]") {
  TickBarrier b(1, 0);
  REQUIRE(b.on_bundle(bundle(1, 0, ~Tick{0})).error() == Errc::TooLarge);
}

TEST_CASE("host pacer tracks completed ticks per client", "[pacer]") {
  HostPacer p(1, /*max_lead_ticks=*/3);
  REQUIRE(p.can_emit(1000));  // no clients: never throttled
  REQUIRE_FALSE(p.slowest_next_tick().has_value());

  p.add_client(10, 0);
  p.add_client(11, 0);
  REQUIRE(p.can_emit(0));
  REQUIRE(p.can_emit(2));
  REQUIRE_FALSE(p.can_emit(3));  // 3 ticks ahead of a client that is at tick 0

  REQUIRE(p.on_tick_done(10, TickDone{1, 0}).has_value());
  REQUIRE(p.on_tick_done(10, TickDone{1, 1}).has_value());
  REQUIRE_FALSE(p.can_emit(3));  // client 11 is still at 0
  REQUIRE(p.slowest_next_tick() == 0);
  REQUIRE(p.on_tick_done(11, TickDone{1, 0}).has_value());
  REQUIRE(p.can_emit(3));
  REQUIRE(p.slowest_next_tick() == 1);

  p.remove_client(11);
  REQUIRE(p.slowest_next_tick() == 2);
}

TEST_CASE("host pacer validates TICK_DONE", "[pacer]") {
  HostPacer p(1, 3);
  p.add_client(10, 5);
  REQUIRE(p.on_tick_done(10, TickDone{2, 5}).error() == Errc::WrongNonce);
  REQUIRE(p.on_tick_done(99, TickDone{1, 5}).error() == Errc::UnknownClient);
  REQUIRE(p.on_tick_done(10, TickDone{1, 6}).error() == Errc::OutOfOrder);  // skipped 5
  REQUIRE(p.on_tick_done(10, TickDone{1, 4}).error() == Errc::OutOfOrder);  // replayed
  REQUIRE(p.on_tick_done(10, TickDone{1, 5}).has_value());
  REQUIRE(p.on_tick_done(10, TickDone{1, 5}).error() == Errc::OutOfOrder);
}
