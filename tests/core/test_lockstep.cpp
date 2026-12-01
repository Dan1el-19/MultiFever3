// Host sequencer + client barriers + host pacer together: every participant
// applies the same commands in the same order on the same ticks.

#include <catch2/catch_test_macros.hpp>

#include "mf3/core/lockstep/barrier.hpp"
#include "mf3/core/lockstep/sequencer.hpp"

using namespace mf3::core;

namespace {

struct Applied {
  Tick tick;
  CompanyId company;
  ClientId client;
  std::uint64_t seq;

  friend bool operator==(const Applied&, const Applied&) = default;
};

// Runs a client until its barrier closes; returns what it applied.
void drain(TickBarrier& b, std::vector<Applied>& log, HostPacer& pacer, ClientId id) {
  while (b.may_simulate()) {
    for (const BundleCmd& c : b.commands_for_next()) {
      log.push_back({b.next_tick(), c.acting_company_id, c.client_id, c.client_seq});
    }
    const auto done = b.complete_tick();
    REQUIRE(done.has_value());
    REQUIRE(pacer.on_tick_done(id, *done).has_value());
  }
}

}  // namespace

TEST_CASE("all participants apply identical commands on identical ticks", "[lockstep]") {
  constexpr WorldNonce kNonce = 42;
  Sequencer seq(kNonce, 0, SequencerConfig{.input_delay_ticks = 2});
  HostPacer pacer(kNonce, 8);
  TickBarrier a(kNonce, 0);
  TickBarrier b(kNonce, 0);
  pacer.add_client(1, 0);
  pacer.add_client(2, 0);
  std::vector<Applied> log_a;
  std::vector<Applied> log_b;
  std::vector<Applied> log_host;

  std::uint64_t seq_a = 0;
  std::uint64_t seq_b = 0;
  for (Tick t = 0; t < 40; ++t) {
    // Clients submit at different times; the host decides the order.
    if (t % 3 == 0) {
      CmdSubmit c;
      c.world_session_nonce = kNonce;
      c.client_seq = ++seq_a;
      c.acting_company_id = 1;
      c.cmd_kind = CmdKind::ApiCmd;
      REQUIRE(seq.submit(1, c).accepted);
    }
    if (t % 4 == 0) {
      CmdSubmit c;
      c.world_session_nonce = kNonce;
      c.client_seq = ++seq_b;
      c.acting_company_id = 1;
      c.cmd_kind = CmdKind::ApiCmd;
      REQUIRE(seq.submit(2, c).accepted);
    }

    REQUIRE(pacer.can_emit(seq.next_tick()));
    const TickBundle bundle = seq.emit_next();
    for (const BundleCmd& c : bundle.cmds) {
      log_host.push_back({bundle.target_tick, c.acting_company_id, c.client_id, c.client_seq});
    }
    // The bundle crosses the wire as a frame.
    const auto frame = encode_message(bundle);
    REQUIRE(frame.has_value());
    const auto decoded =
        TickBundle::decode(std::span<const std::uint8_t>(*frame).subspan(kHeaderSize));
    REQUIRE(decoded.has_value());
    REQUIRE(a.on_bundle(*decoded).has_value());
    REQUIRE(b.on_bundle(*decoded).has_value());
    drain(a, log_a, pacer, 1);
    drain(b, log_b, pacer, 2);
  }

  REQUIRE_FALSE(log_host.empty());
  REQUIRE(log_a == log_host);
  REQUIRE(log_b == log_host);
}

TEST_CASE("a lagging client throttles the host through the pacer", "[lockstep]") {
  constexpr WorldNonce kNonce = 1;
  Sequencer seq(kNonce, 0);
  HostPacer pacer(kNonce, 4);
  TickBarrier slow(kNonce, 0);
  pacer.add_client(1, 0);

  int emitted = 0;
  while (pacer.can_emit(seq.next_tick())) {
    REQUIRE(slow.on_bundle(seq.emit_next()).has_value());
    ++emitted;
    REQUIRE(emitted <= 4);
  }
  REQUIRE(emitted == 4);  // the client never simulated, so the host stops at the lead

  const auto done = slow.complete_tick();
  REQUIRE(done.has_value());
  REQUIRE(pacer.on_tick_done(1, *done).has_value());
  REQUIRE(pacer.can_emit(seq.next_tick()));
}
