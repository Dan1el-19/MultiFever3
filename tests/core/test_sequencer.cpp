#include <catch2/catch_test_macros.hpp>

#include "mf3/core/lockstep/sequencer.hpp"

using namespace mf3::core;

namespace {

CmdSubmit cmd(WorldNonce nonce, std::uint64_t seq, CompanyId company = 1, Bytes data = {1, 2, 3}) {
  CmdSubmit c;
  c.world_session_nonce = nonce;
  c.client_seq = seq;
  c.acting_company_id = company;
  c.cmd_kind = CmdKind::ApiCmd;
  c.cmd_data = std::move(data);
  return c;
}

}  // namespace

TEST_CASE("accepted commands are scheduled after the input delay", "[sequencer]") {
  Sequencer s(7, 100, SequencerConfig{.input_delay_ticks = 2});
  const CmdAck ack = s.submit(1, cmd(7, 5));
  REQUIRE(ack.accepted);
  REQUIRE(ack.client_seq == 5);
  REQUIRE(ack.reject_reason == CmdRejectReason::None);
  REQUIRE(ack.scheduled_tick == 102);

  // Bundles for 100 and 101 are empty; the command arrives at 102.
  REQUIRE(s.emit_next().cmds.empty());
  REQUIRE(s.emit_next().cmds.empty());
  const TickBundle b = s.emit_next();
  REQUIRE(b.target_tick == 102);
  REQUIRE(b.granted_tick == 102);
  REQUIRE(b.world_session_nonce == 7);
  REQUIRE(b.cmds.size() == 1);
  REQUIRE(b.cmds[0].client_id == 1);
  REQUIRE(b.cmds[0].client_seq == 5);
  REQUIRE(s.next_tick() == 103);
}

TEST_CASE("the delay is relative to the next unsent tick", "[sequencer]") {
  Sequencer s(7, 0, SequencerConfig{.input_delay_ticks = 1});
  REQUIRE(s.submit(1, cmd(7, 1)).scheduled_tick == 1);
  (void)s.emit_next();  // tick 0 sent
  REQUIRE(s.submit(1, cmd(7, 2)).scheduled_tick == 2);
}

TEST_CASE("a bundle's commands are sorted by company, client, seq", "[sequencer]") {
  Sequencer s(1, 0, SequencerConfig{.input_delay_ticks = 0});
  REQUIRE(s.submit(2, cmd(1, 1, /*company*/ 5)).accepted);
  REQUIRE(s.submit(1, cmd(1, 9, 5)).accepted);
  REQUIRE(s.submit(1, cmd(1, 3, 5)).accepted);
  REQUIRE(s.submit(3, cmd(1, 1, 2)).accepted);

  const TickBundle b = s.emit_next();
  REQUIRE(b.cmds.size() == 4);
  // company 2 first; then company 5 ordered by client then seq.
  REQUIRE(b.cmds[0].acting_company_id == 2);
  REQUIRE((b.cmds[1].client_id == 1 && b.cmds[1].client_seq == 3));
  REQUIRE((b.cmds[2].client_id == 1 && b.cmds[2].client_seq == 9));
  REQUIRE((b.cmds[3].client_id == 2 && b.cmds[3].client_seq == 1));
}

TEST_CASE("rejections carry the documented reason", "[sequencer]") {
  Sequencer s(7, 0);

  SECTION("wrong nonce") {
    const auto ack = s.submit(1, cmd(8, 1));
    REQUIRE_FALSE(ack.accepted);
    REQUIRE(ack.reject_reason == CmdRejectReason::InvalidNonce);
    REQUIRE(ack.scheduled_tick == 0);
  }
  SECTION("unknown and invalid command kinds") {
    CmdSubmit c = cmd(7, 1);
    c.cmd_kind = CmdKind::Invalid;
    REQUIRE(s.submit(1, c).reject_reason == CmdRejectReason::UnknownCmd);
    c.cmd_kind = static_cast<CmdKind>(500);
    REQUIRE(s.submit(1, c).reject_reason == CmdRejectReason::UnknownCmd);
  }
  SECTION("resync in progress wins over every other check") {
    s.set_resync_in_progress(true);
    REQUIRE(s.submit(1, cmd(8, 1)).reject_reason == CmdRejectReason::ResyncInProgress);
    s.set_resync_in_progress(false);
    REQUIRE(s.submit(1, cmd(7, 1)).accepted);
  }
  SECTION("rejected commands never reach a bundle") {
    (void)s.submit(1, cmd(8, 1));
    for (int i = 0; i < 5; ++i) {
      REQUIRE(s.emit_next().cmds.empty());
    }
  }
}

TEST_CASE("per-tick limits reject with QueueFull", "[sequencer]") {
  SequencerConfig cfg;
  cfg.input_delay_ticks = 0;
  cfg.max_commands_per_tick = 2;
  cfg.max_cmd_bytes_per_tick = 10;
  Sequencer s(1, 0, cfg);

  REQUIRE(s.submit(1, cmd(1, 1, 1, Bytes(4, 0))).accepted);
  REQUIRE(s.submit(1, cmd(1, 2, 1, Bytes(4, 0))).accepted);
  REQUIRE(s.submit(1, cmd(1, 3, 1, {})).reject_reason == CmdRejectReason::QueueFull);  // count

  const TickBundle b = s.emit_next();
  REQUIRE(b.cmds.size() == 2);

  // Bytes limit: 4 + 7 > 10.
  REQUIRE(s.submit(1, cmd(1, 4, 1, Bytes(4, 0))).accepted);
  REQUIRE(s.submit(1, cmd(1, 5, 1, Bytes(7, 0))).reject_reason == CmdRejectReason::QueueFull);
  // A single command over the per-tick byte limit is rejected with QueueFull.
  (void)s.emit_next();
  REQUIRE(s.submit(1, cmd(1, 6, 1, Bytes(11, 0))).reject_reason == CmdRejectReason::QueueFull);
  REQUIRE(s.emit_next().cmds.empty());
}

TEST_CASE("per-command host policy rejects with PayloadTooLarge, not QueueFull", "[sequencer]") {
  SequencerConfig cfg;
  cfg.input_delay_ticks = 0;
  cfg.max_cmd_bytes = 8;
  cfg.max_cmd_bytes_per_tick = 1024;
  Sequencer s(1, 0, cfg);

  REQUIRE(s.submit(1, cmd(1, 1, 1, Bytes(8, 0xAA))).accepted);
  const CmdAck over = s.submit(1, cmd(1, 2, 1, Bytes(9, 0xBB)));
  REQUIRE_FALSE(over.accepted);
  REQUIRE(over.reject_reason == CmdRejectReason::PayloadTooLarge);
  REQUIRE(over.scheduled_tick == 0);
}

TEST_CASE("a full bundle fits the 1 MiB frame limit", "[sequencer]") {
  Sequencer s(1, 0, SequencerConfig{.input_delay_ticks = 0});
  // Fill by command count with large payloads, then by bytes.
  std::uint64_t seq = 0;
  while (s.submit(1, cmd(1, ++seq, 1, Bytes(kMaxCmdData, 0xAB))).accepted) {
  }
  const TickBundle b = s.emit_next();
  REQUIRE_FALSE(b.cmds.empty());
  const auto frame = encode_message(b);
  REQUIRE(frame.has_value());

  Sequencer t(1, 0, SequencerConfig{.input_delay_ticks = 0});
  seq = 0;
  while (t.submit(1, cmd(1, ++seq, 1, {})).accepted) {
  }
  const TickBundle many = t.emit_next();
  REQUIRE(many.cmds.size() == kMaxBundleCommands);
  REQUIRE(encode_message(many).has_value());
}

TEST_CASE("reset starts a new world session", "[sequencer]") {
  Sequencer s(1, 10);
  REQUIRE(s.submit(1, cmd(1, 1)).accepted);
  s.set_resync_in_progress(true);
  s.reset(2, 500);
  REQUIRE(s.nonce() == 2);
  REQUIRE(s.next_tick() == 500);
  REQUIRE_FALSE(s.resync_in_progress());
  REQUIRE(s.submit(1, cmd(1, 1)).reject_reason == CmdRejectReason::InvalidNonce);  // old nonce
  for (int i = 0; i < 4; ++i) {
    REQUIRE(s.emit_next().cmds.empty());  // old pending command was dropped
  }
}

TEST_CASE("sequencer schedules pause and speed transitions deterministically", "[sequencer]") {
  Sequencer s(1, 0, SequencerConfig{.input_delay_ticks = 2});
  REQUIRE_FALSE(s.paused());
  REQUIRE(s.sim_speed() == 1);

  const auto speed_tick = s.schedule_speed(4);
  REQUIRE(speed_tick.has_value());
  REQUIRE(*speed_tick == 2);
  REQUIRE(s.schedule_speed(3).error() == Errc::BadValue);

  REQUIRE(s.emit_next().sim_speed == 1);
  REQUIRE(s.emit_next().sim_speed == 1);
  const TickBundle at2 = s.emit_next();
  REQUIRE(at2.target_tick == 2);
  REQUIRE(at2.sim_speed == 4);

  const auto pause_tick = s.schedule_pause(true);
  REQUIRE(pause_tick.has_value());
  REQUIRE(*pause_tick == 3);
  const TickBundle at3 = s.emit_next();
  REQUIRE(at3.paused);
  REQUIRE(at3.sim_speed == 4);
}

TEST_CASE("pending_command_count counts accepted commands not yet emitted", "[sequencer]") {
  Sequencer s(1, 0, SequencerConfig{.input_delay_ticks = 1});
  REQUIRE(s.pending_command_count() == 0);

  REQUIRE(s.submit(1, cmd(1, 1)).accepted);         // tick 1
  REQUIRE(s.submit(1, cmd(1, 2)).accepted);         // tick 1
  REQUIRE_FALSE(s.submit(1, cmd(99, 3)).accepted);  // wrong nonce: not counted
  REQUIRE(s.pending_command_count() == 2);

  (void)s.emit_next();  // tick 0: empty
  REQUIRE(s.pending_command_count() == 2);
  REQUIRE(s.submit(2, cmd(1, 1)).accepted);  // tick 2
  REQUIRE(s.pending_command_count() == 3);

  REQUIRE(s.emit_next().cmds.size() == 2);  // tick 1 carries two commands
  REQUIRE(s.pending_command_count() == 1);

  s.reset(2, 50);
  REQUIRE(s.pending_command_count() == 0);
}
