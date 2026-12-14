#include <array>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <random>
#include <set>
#include <string_view>

#include "mf3/core/net/protocol.hpp"

using namespace mf3::core;

namespace {

template <class T>
Bytes payload_of(const T& m) {
  auto p = encode_payload(m);
  REQUIRE(p.has_value());
  return *p;
}

template <class T>
void require_round_trip(const T& m) {
  const Bytes p = payload_of(m);
  const auto back = T::decode(p);
  REQUIRE(back.has_value());
  REQUIRE(*back == m);
  // Any strict prefix must fail, never read out of bounds.
  for (std::size_t n = 0; n < p.size(); ++n) {
    REQUIRE_FALSE(T::decode(std::span<const std::uint8_t>(p).first(n)).has_value());
  }
  // Any extra byte must be rejected.
  Bytes longer = p;
  longer.push_back(0);
  REQUIRE(T::decode(longer).error() == Errc::TrailingBytes);
  // A corrupted byte (lengths, counts, enums) may be accepted or rejected, but decoding must stay
  // inside the buffer; the sanitizer builds (MF3_SANITIZE) turn an out-of-range read into a
  // failure.
  constexpr std::array<std::uint8_t, 6> kPatterns{0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF};
  for (std::size_t at = 0; at < p.size(); ++at) {
    for (const std::uint8_t v : kPatterns) {
      Bytes mutated = p;
      mutated[at] = v;
      static_cast<void>(T::decode(mutated));
    }
  }
}

template <class T>
void decode_random_payloads(std::mt19937& rng) {
  for (int round = 0; round < 2000; ++round) {
    Bytes junk(static_cast<std::size_t>(rng() % 160));
    for (auto& b : junk) {
      // Favour small and saturated bytes: they are the values that reach deep into the
      // length and count checks.
      const auto roll = rng() % 8;
      b = roll < 3 ? static_cast<std::uint8_t>(rng() % 4)
                   : (roll == 3 ? std::uint8_t{0xFF} : static_cast<std::uint8_t>(rng()));
    }
    static_cast<void>(T::decode(junk));
  }
}

Hash256 filled(std::uint8_t v) {
  Hash256 h{};
  h.fill(v);
  return h;
}

}  // namespace

TEST_CASE("every message round-trips and rejects truncation and trailing bytes", "[protocol]") {
  HelloReq hello;
  hello.game_build = 40444;
  hello.mf3_version = 0x000102;
  hello.hook_set_sha256 = filled(0x11);
  hello.mod_set_sha256 = filled(0x22);
  hello.save_sha256 = filled(0x33);
  hello.player_name = "Daniel";
  hello.client_caps = 0;
  require_round_trip(hello);

  HelloAccept acc;
  acc.client_id = 2;
  acc.assigned_company_id = 1;
  acc.world_session_nonce = 0x1122334455667788ULL;
  acc.lua_seed = 0xAABBCCDDEEFF0011ULL;
  acc.state_sum_interval_ticks = 60;
  acc.tick_rate_hz = 5;
  acc.save_sha256 = filled(0x33);
  acc.start_tick = 10;
  acc.input_delay_ticks = 2;
  acc.paused = true;
  acc.sim_speed = 2;
  acc.peers.push_back(PeerInfo{1, 1, "Host"});
  require_round_trip(acc);

  require_round_trip(HelloReject{RejectReason::HookHashMismatch, "hooks differ"});
  require_round_trip(HelloReject{RejectReason::SaveMismatch, "save differs"});
  require_round_trip(HelloReject{RejectReason::SessionInProgress, "session started"});
  require_round_trip(HeartbeatPing{123456789});
  require_round_trip(HeartbeatPong{123456789, 42});
  require_round_trip(Disconnect{DisconnectReason::Timeout, "silent"});
  require_round_trip(Disconnect{DisconnectReason::ResyncTimeout, "resync stall"});
  require_round_trip(Disconnect{DisconnectReason::ResyncHashMismatch, "sha mismatch"});
  require_round_trip(Disconnect{DisconnectReason::ResyncTooLarge, "too big"});
  require_round_trip(PeerJoined{PeerInfo{3, 1, "Bob"}, 50});
  require_round_trip(PeerLeft{3, DisconnectReason::Normal, 80});
  require_round_trip(JoinReady{9, filled(0x33), true});
  require_round_trip(SessionStart{9, 10, false, 4});

  CmdSubmit cmd;
  cmd.world_session_nonce = 9;
  cmd.client_seq = 77;
  cmd.acting_company_id = 3;
  cmd.cmd_kind = CmdKind::NativeCmd;
  cmd.cmd_data = {9, 8, 7};
  require_round_trip(cmd);
  cmd.bbox = BBoxQ8{-256, 0, 512, 1024, 2048, 4096};
  require_round_trip(cmd);

  require_round_trip(CmdAck{77, true, CmdRejectReason::None, 1005});
  require_round_trip(CmdAck{78, false, CmdRejectReason::BboxConflict, 0});
  require_round_trip(CmdAck{79, false, CmdRejectReason::PermissionDenied, 0});
  require_round_trip(CmdAck{80, false, CmdRejectReason::PayloadTooLarge, 0});

  TickBundle bundle;
  bundle.world_session_nonce = 9;
  bundle.target_tick = 100;
  bundle.granted_tick = 102;
  bundle.paused = true;
  bundle.sim_speed = 4;
  bundle.cmds.push_back({3, 1, 77, CmdKind::ApiCmd, {1, 2}});
  bundle.cmds.push_back({3, 2, 5, CmdKind::NativeCmd, {}});
  require_round_trip(bundle);
  require_round_trip(TickBundle{9, 100, 100, false, 1, {}});

  require_round_trip(TickDone{9, 100});
  require_round_trip(SimControlReq{9, 80, SimControlAction::SetPause, 1});
  require_round_trip(SimControlReq{9, 81, SimControlAction::SetSpeed, 4});

  StateSum sum;
  sum.world_session_nonce = 9;
  sum.tick = 600;
  sum.sums = {{1, 5000000}, {2, 12345}, {3, 600}};
  require_round_trip(sum);

  require_round_trip(DesyncNotice{9, 600, 2});
  require_round_trip(ResyncStart{1, ResyncCodec::ZstdFrame, 1000, 5000, 10, 600, filled(0x44)});
  require_round_trip(ResyncChunk{1, 262144, {1, 2, 3, 4}});
  require_round_trip(ResyncEnd{1, 1000, filled(0x44)});
  require_round_trip(ResyncReady{1, true, filled(0x44)});
  require_round_trip(ResyncAbort{1, DisconnectReason::ResyncFailed});
  require_round_trip(ResyncAbort{2, DisconnectReason::ResyncTimeout});
  require_round_trip(ResyncAbort{3, DisconnectReason::ResyncHashMismatch});
  require_round_trip(ResyncAbort{4, DisconnectReason::ResyncTooLarge});
}

TEST_CASE("every payload decoder survives random bytes", "[protocol]") {
  std::mt19937 rng(0x4D463350U);
  decode_random_payloads<HelloReq>(rng);
  decode_random_payloads<HelloAccept>(rng);
  decode_random_payloads<HelloReject>(rng);
  decode_random_payloads<HeartbeatPing>(rng);
  decode_random_payloads<HeartbeatPong>(rng);
  decode_random_payloads<Disconnect>(rng);
  decode_random_payloads<PeerJoined>(rng);
  decode_random_payloads<PeerLeft>(rng);
  decode_random_payloads<JoinReady>(rng);
  decode_random_payloads<SessionStart>(rng);
  decode_random_payloads<ModManifestMsg>(rng);
  decode_random_payloads<ModSyncStatusMsg>(rng);
  decode_random_payloads<LobbyStart>(rng);
  decode_random_payloads<LobbyStateMsg>(rng);
  decode_random_payloads<LobbyReady>(rng);
  decode_random_payloads<CmdSubmit>(rng);
  decode_random_payloads<CmdAck>(rng);
  decode_random_payloads<TickBundle>(rng);
  decode_random_payloads<TickDone>(rng);
  decode_random_payloads<SimControlReq>(rng);
  decode_random_payloads<StateSum>(rng);
  decode_random_payloads<DesyncNotice>(rng);
  decode_random_payloads<ResyncStart>(rng);
  decode_random_payloads<ResyncChunk>(rng);
  decode_random_payloads<ResyncEnd>(rng);
  decode_random_payloads<ResyncReady>(rng);
  decode_random_payloads<ResyncAbort>(rng);
  decode_random_payloads<LobbySaveReq>(rng);
  decode_random_payloads<LobbySaveStart>(rng);
  decode_random_payloads<LobbySaveChunk>(rng);
  decode_random_payloads<LobbySaveEnd>(rng);
  decode_random_payloads<LobbySaveAbort>(rng);
  SUCCEED();
}

TEST_CASE("decode rejects values outside their domain", "[protocol]") {
  SECTION("unknown reject reason") {
    Bytes p = payload_of(HelloReject{RejectReason::ServerFull, ""});
    p[0] = 10;
    REQUIRE(HelloReject::decode(p).error() == Errc::BadValue);
    p[0] = 0;
    REQUIRE(HelloReject::decode(p).error() == Errc::BadValue);
  }
  SECTION("unknown disconnect reason") {
    Bytes p = payload_of(Disconnect{DisconnectReason::Normal, ""});
    // The reason is a little-endian u16: p[0] is the low byte, p[1] the high byte.
    p[0] = static_cast<std::uint8_t>(kMaxDisconnectReason + 1);
    REQUIRE(Disconnect::decode(p).error() == Errc::BadValue);
    p[0] = 0;  // low byte 0 (high byte already 0): reason 0 is invalid
    REQUIRE(Disconnect::decode(p).error() == Errc::BadValue);
    p[0] = static_cast<std::uint8_t>(kMaxDisconnectReason);
    REQUIRE(Disconnect::decode(p).has_value());
  }
  SECTION("kMaxDisconnectReason + 1 is rejected by every decoder that carries a reason") {
    constexpr auto kTooBig = static_cast<DisconnectReason>(kMaxDisconnectReason + 1);
    REQUIRE(Disconnect::decode(payload_of(Disconnect{kTooBig, ""})).error() == Errc::BadValue);
    REQUIRE(PeerLeft::decode(payload_of(PeerLeft{2, kTooBig, 5})).error() == Errc::BadValue);
    REQUIRE(ResyncAbort::decode(payload_of(ResyncAbort{1, kTooBig})).error() == Errc::BadValue);
    constexpr auto kMax = static_cast<DisconnectReason>(kMaxDisconnectReason);
    REQUIRE(Disconnect::decode(payload_of(Disconnect{kMax, ""})).has_value());
    REQUIRE(PeerLeft::decode(payload_of(PeerLeft{2, kMax, 5})).has_value());
    REQUIRE(ResyncAbort::decode(payload_of(ResyncAbort{1, kMax})).has_value());
  }
  SECTION("ack must be consistent: accepted iff reject_reason is None") {
    Bytes p = payload_of(CmdAck{1, true, CmdRejectReason::None, 5});
    p[8 + 1] = 4;  // reject_reason low byte (after client_seq u64 and accepted u8)
    REQUIRE(CmdAck::decode(p).error() == Errc::BadValue);
    Bytes q = payload_of(CmdAck{1, false, CmdRejectReason::QueueFull, 0});
    q[8 + 1] = 0;
    REQUIRE(CmdAck::decode(q).error() == Errc::BadValue);
  }
  SECTION("boolean bytes must be 0 or 1") {
    Bytes p = payload_of(ResyncReady{1, true, filled(0x44)});
    p[8] = 2;
    REQUIRE(ResyncReady::decode(p).error() == Errc::BadValue);
  }
  SECTION("has_bbox must be 0 or 1") {
    CmdSubmit c;
    c.cmd_kind = CmdKind::ApiCmd;
    Bytes p = payload_of(c);
    p[8 + 8 + 4 + 2] = 2;
    REQUIRE(CmdSubmit::decode(p).error() == Errc::BadValue);
  }
  SECTION("unknown resync codec") {
    Bytes p = payload_of(ResyncStart{1, ResyncCodec::ZstdFrame, 1, 1, 1, 0, filled(0x44)});
    p[8] = 2;
    REQUIRE(ResyncStart::decode(p).error() == Errc::BadValue);
  }
  SECTION("granted_tick below target_tick and invalid sim_speed") {
    Bytes p = payload_of(TickBundle{1, 100, 100, false, 1, {}});
    p[16] = 99;  // granted_tick low byte
    REQUIRE(TickBundle::decode(p).error() == Errc::BadValue);

    Bytes bad_speed = payload_of(TickBundle{1, 100, 100, false, 1, {}});
    bad_speed[25] = 3;  // invalid speed
    REQUIRE(TickBundle::decode(bad_speed).error() == Errc::BadValue);

    Bytes bad_sim = payload_of(SimControlReq{1, 1, SimControlAction::SetSpeed, 3});
    REQUIRE(SimControlReq::decode(bad_sim).error() == Errc::BadValue);
    Bytes bad_pause = payload_of(SimControlReq{1, 1, SimControlAction::SetPause, 2});
    REQUIRE(SimControlReq::decode(bad_pause).error() == Errc::BadValue);
  }
}

TEST_CASE("decode enforces size limits before allocating", "[protocol]") {
  SECTION("player name over 64 bytes") {
    HelloReq h;
    h.player_name = std::string(kMaxPlayerName + 1, 'a');
    REQUIRE(HelloReq::decode(payload_of(h)).error() == Errc::TooLarge);
    h.player_name = std::string(kMaxPlayerName, 'a');
    REQUIRE(HelloReq::decode(payload_of(h)).has_value());
  }
  SECTION("command data over the 512 KiB protocol constant") {
    CmdSubmit c;
    c.cmd_kind = CmdKind::ApiCmd;
    c.cmd_data.assign(kMaxCmdData + 1, 0);
    const Bytes encoded = payload_of(c);
    REQUIRE(CmdSubmit::decode(encoded).error() == Errc::TooLarge);
    c.cmd_data.assign(kMaxCmdData, 0);
    REQUIRE(CmdSubmit::decode(payload_of(c)).has_value());
  }
  SECTION("worst-case HelloAccept with kMaxPeersInHello fits in 4 KiB pre-handshake") {
    HelloAccept acc;
    acc.client_id = 1;
    acc.assigned_company_id = 1;
    acc.world_session_nonce = 1;
    acc.peers.reserve(kMaxPeersInHello);
    for (std::size_t i = 0; i < kMaxPeersInHello; ++i) {
      acc.peers.push_back(
          PeerInfo{static_cast<ClientId>(i + 1), 1, std::string(kMaxPlayerName, 'p')});
    }
    const Bytes payload = payload_of(acc);
    REQUIRE(payload.size() <= FrameLimits{}.pre_handshake_max_payload);
    REQUIRE(HelloAccept::decode(payload).has_value());

    acc.peers.push_back(PeerInfo{999, 1, "extra"});
    REQUIRE(HelloAccept::decode(payload_of(acc)).error() == Errc::TooLarge);
  }
  SECTION("bundle claiming more commands than the cap") {
    Bytes p;
    ByteWriter w(p);
    w.u64(1);
    w.u64(1);
    w.u64(1);
    w.u8(0);
    w.u8(1);
    w.u32(static_cast<std::uint32_t>(kMaxBundleCommands + 1));
    REQUIRE(TickBundle::decode(p).error() == Errc::TooLarge);
  }
  SECTION("bundle count that cannot fit the remaining bytes") {
    Bytes p;
    ByteWriter w(p);
    w.u64(1);
    w.u64(1);
    w.u64(1);
    w.u8(0);
    w.u8(1);
    w.u32(1000);  // 1000 elements, no bytes follow
    REQUIRE(TickBundle::decode(p).error() == Errc::Truncated);
  }
  SECTION("state sum count over the cap") {
    Bytes p;
    ByteWriter w(p);
    w.u64(1);
    w.u64(1);
    w.u32(static_cast<std::uint32_t>(kMaxStateSums + 1));
    REQUIRE(StateSum::decode(p).error() == Errc::TooLarge);
  }
  SECTION("resync chunk over 256 KiB") {
    ResyncChunk c;
    c.data.assign(kMaxResyncChunk + 1, 0);
    REQUIRE(ResyncChunk::decode(payload_of(c)).error() == Errc::TooLarge);
    c.data.assign(kMaxResyncChunk, 0);
    REQUIRE(ResyncChunk::decode(payload_of(c)).has_value());
  }
  SECTION("text longer than the message cap") {
    HelloReject r{RejectReason::ServerFull, std::string(kMaxMessageText + 1, 'x')};
    REQUIRE(HelloReject::decode(payload_of(r)).error() == Errc::TooLarge);
  }
}

TEST_CASE("encode fails when a string cannot fit its length prefix", "[protocol]") {
  Disconnect d{DisconnectReason::Normal, std::string(70000, 'x')};
  REQUIRE(encode_payload(d).error() == Errc::TooLarge);
}

TEST_CASE("encode_message produces a decodable frame", "[protocol]") {
  const TickDone done{5, 99};
  const auto frame = encode_message(done);
  REQUIRE(frame.has_value());

  FrameDecoder d;
  d.set_phase(Phase::Established);
  d.feed(*frame);
  const auto r = d.poll();
  REQUIRE(r.has_value());
  REQUIRE(r->has_value());
  REQUIRE((*r)->header.msg_type == MsgType::TickDone);
  const auto back = TickDone::decode((*r)->payload);
  REQUIRE(back.has_value());
  REQUIRE(*back == done);
}

TEST_CASE("CmdRejectReason has a distinct log name for every value", "[protocol]") {
  std::set<std::string_view> names;
  for (std::uint16_t v = 0; v <= static_cast<std::uint16_t>(CmdRejectReason::PayloadTooLarge);
       ++v) {
    const auto name = to_string(static_cast<CmdRejectReason>(v));
    CHECK(name != "?");
    names.insert(name);
  }
  CHECK(names.size() == 12);
  CHECK(to_string(CmdRejectReason::PermissionDenied) == "permission_denied");
  CHECK(to_string(CmdRejectReason::OutOfOrderSeq) == "out_of_order_seq");
}
