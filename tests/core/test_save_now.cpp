#include <catch2/catch_test_macros.hpp>
#include <cstdint>

#include "mf3/core/cmd/save_now.hpp"
#include "mf3/core/lockstep/sequencer.hpp"

using namespace mf3::core;

TEST_CASE("SaveNow payload round-trips and has a fixed layout", "[core][save_now]") {
  const SaveNowPayload p{.slot = 2, .is_auto = true, .save_seq = 0x01020304};
  const Bytes wire = encode_save_now(p);
  REQUIRE(wire == Bytes{2, 1, 4, 3, 2, 1});  // golden: slot, flags, u32 le
  const auto back = parse_save_now(wire);
  REQUIRE(back.has_value());
  CHECK(*back == p);

  const SaveNowPayload manual{.slot = 1, .is_auto = false, .save_seq = 0};
  CHECK(encode_save_now(manual) == Bytes{1, 0, 0, 0, 0, 0});
  CHECK(*parse_save_now(encode_save_now(manual)) == manual);
}

TEST_CASE("SaveNow payload parser is strict", "[core][save_now]") {
  CHECK(parse_save_now(Bytes{}).error() == Errc::Truncated);
  CHECK(parse_save_now(Bytes{1, 1, 0, 0, 0}).error() == Errc::Truncated);
  CHECK(parse_save_now(Bytes{1, 1, 0, 0, 0, 0, 0}).error() == Errc::TrailingBytes);
  CHECK(parse_save_now(Bytes{0, 1, 0, 0, 0, 0}).error() == Errc::BadValue);  // slot 0
  CHECK(parse_save_now(Bytes{3, 1, 0, 0, 0, 0}).error() == Errc::BadValue);  // slot 3
  CHECK(parse_save_now(Bytes{1, 2, 0, 0, 0, 0}).error() == Errc::BadValue);  // unknown flag
  CHECK(parse_save_now(Bytes{1, 0x81, 0, 0, 0, 0}).error() == Errc::BadValue);
}

TEST_CASE("Sequencer accepts SaveNow only from the host and only well formed", "[core][save_now]") {
  Sequencer s(7, 1);
  CmdSubmit c;
  c.world_session_nonce = 7;
  c.client_seq = 1;
  c.cmd_kind = CmdKind::SaveNow;
  c.cmd_data = encode_save_now({.slot = 1, .is_auto = true, .save_seq = 5});

  SECTION("host is accepted and the command lands in a bundle") {
    const CmdAck ack = s.submit(kHostClientId, c);
    REQUIRE(ack.accepted);
    TickBundle b;
    for (int i = 0; i < 4 && b.cmds.empty(); ++i) {
      b = s.emit_next();
    }
    REQUIRE(b.cmds.size() == 1);
    CHECK(b.cmds[0].cmd_kind == CmdKind::SaveNow);
    CHECK(b.cmds[0].client_id == kHostClientId);
  }
  SECTION("a client is refused") {
    const CmdAck ack = s.submit(3, c);
    CHECK_FALSE(ack.accepted);
    CHECK(ack.reject_reason == CmdRejectReason::PermissionDenied);
  }
  SECTION("a malformed payload is refused") {
    c.cmd_data = Bytes{9, 9};
    const CmdAck ack = s.submit(kHostClientId, c);
    CHECK_FALSE(ack.accepted);
    CHECK(ack.reject_reason == CmdRejectReason::UnknownCmd);
  }
}
