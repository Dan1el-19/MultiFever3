#include <catch2/catch_test_macros.hpp>
#include <random>

#include "mf3/core/net/frame.hpp"

using namespace mf3::core;

namespace {

Bytes make_frame(MsgType type, const Bytes& payload) {
  auto f = encode_frame(type, payload);
  REQUIRE(f.has_value());
  return *f;
}

Bytes raw_header(std::uint32_t magic, std::uint16_t proto, std::uint16_t type, std::uint32_t flags,
                 std::uint32_t len) {
  Bytes b;
  const auto put = [&b](std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) {
      b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
  };
  put(magic, 4);
  put(proto, 2);
  put(type, 2);
  put(flags, 4);
  put(len, 4);
  return b;
}

}  // namespace

TEST_CASE("header layout matches docs/PROTOCOL.md", "[frame]") {
  FrameHeader h;
  h.msg_type = MsgType::CmdSubmit;
  h.payload_len = 0x01020304U;
  const auto bytes = encode_header(h);
  const std::array<std::uint8_t, kHeaderSize> expected = {0x21, 0x4D, 0x46, 0x33,   // magic "!MF3"
                                                          0x01, 0x00,               // proto_ver 1
                                                          0x01, 0x01,               // 0x0101
                                                          0x00, 0x00, 0x00, 0x00,   // flags
                                                          0x04, 0x03, 0x02, 0x01};  // payload_len
  REQUIRE(bytes == expected);
}

TEST_CASE("frame round-trips through the decoder", "[frame]") {
  const Bytes payload = {1, 2, 3, 4, 5};
  FrameDecoder d;
  d.feed(make_frame(MsgType::HeartbeatPing, payload));
  auto r = d.poll();
  REQUIRE(r.has_value());
  REQUIRE(r->has_value());
  REQUIRE((*r)->header.msg_type == MsgType::HeartbeatPing);
  REQUIRE((*r)->header.proto_ver == kProtoVersion);
  REQUIRE((*r)->payload == payload);
  REQUIRE_FALSE(d.poll().has_value());  // nothing more
}

TEST_CASE("decoder handles any fragmentation", "[frame]") {
  const Bytes p1 = {1, 2, 3};
  const Bytes p2(100, 0x7E);
  Bytes stream = make_frame(MsgType::HeartbeatPing, p1);
  const Bytes second = make_frame(MsgType::TickDone, p2);
  stream.insert(stream.end(), second.begin(), second.end());

  for (const std::size_t step : {std::size_t{1}, std::size_t{3}, std::size_t{16}, stream.size()}) {
    FrameDecoder d;
    std::vector<Frame> got;
    for (std::size_t i = 0; i < stream.size(); i += step) {
      const std::size_t n = std::min(step, stream.size() - i);
      d.feed(std::span<const std::uint8_t>(stream).subspan(i, n));
      while (auto r = d.poll()) {
        REQUIRE(r->has_value());
        got.push_back(std::move(**r));
      }
    }
    REQUIRE(got.size() == 2);
    REQUIRE(got[0].payload == p1);
    REQUIRE(got[1].header.msg_type == MsgType::TickDone);
    REQUIRE(got[1].payload == p2);
  }
}

TEST_CASE("encode_frame enforces the payload limit", "[frame]") {
  const Bytes big(FrameLimits{}.established_max_payload + 1, 0);
  REQUIRE(encode_frame(MsgType::ResyncChunk, big).error() == Errc::TooLarge);
  const Bytes ok(FrameLimits{}.established_max_payload, 0);
  REQUIRE(encode_frame(MsgType::ResyncChunk, ok).has_value());
}

TEST_CASE("decoder rejects malformed headers", "[frame]") {
  const auto expect_error = [](const Bytes& header, Errc e) {
    FrameDecoder d;
    d.set_phase(Phase::Established);
    d.feed(header);
    const auto r = d.poll();
    REQUIRE(r.has_value());
    REQUIRE_FALSE(r->has_value());
    REQUIRE(r->error() == e);
  };
  expect_error(raw_header(0xDEADBEEFU, 1, 1, 0, 0), Errc::BadMagic);
  expect_error(raw_header(kMagic, 1, 1, 1, 0), Errc::BadFlags);
  expect_error(raw_header(kMagic, 1, 0x0999, 0, 0), Errc::UnknownMsgType);
  expect_error(raw_header(kMagic, 2, 1, 0, 0), Errc::BadVersion);
  expect_error(raw_header(kMagic, 1, 1, 0, (1U << 20) + 1), Errc::TooLarge);
}

TEST_CASE("pre-handshake phase has a small limit and does not enforce proto_ver", "[frame]") {
  {
    // Rejected from the header alone: the payload never has to arrive.
    FrameDecoder d;
    d.feed(raw_header(kMagic, 1, 0x0001, 0, 4097));
    const auto r = d.poll();
    REQUIRE(r.has_value());
    REQUIRE(r->error() == Errc::TooLarge);
  }
  {
    FrameDecoder d;
    Bytes f = raw_header(kMagic, 7, 0x0001, 0, 2);  // other protocol version
    f.push_back(0xAA);
    f.push_back(0xBB);
    d.feed(f);
    const auto r = d.poll();
    REQUIRE(r.has_value());
    REQUIRE(r->has_value());
    REQUIRE((*r)->header.proto_ver == 7);
  }
  {
    FrameDecoder d;
    d.feed(raw_header(kMagic, 1, 0x0001, 0, 4096));  // exactly at the limit: wait for payload
    REQUIRE_FALSE(d.poll().has_value());
  }
}

TEST_CASE("decoder errors are sticky and stop buffering", "[frame]") {
  FrameDecoder d;
  d.feed(raw_header(0, 1, 1, 0, 0));
  REQUIRE(d.poll()->error() == Errc::BadMagic);
  d.feed(make_frame(MsgType::HeartbeatPing, Bytes(8, 0)));  // valid frame after the error
  const auto r = d.poll();
  REQUIRE(r.has_value());
  REQUIRE(r->error() == Errc::BadMagic);
}

TEST_CASE("decoder survives random garbage without exceeding limits", "[frame]") {
  std::mt19937 rng(12345);
  for (int round = 0; round < 200; ++round) {
    FrameDecoder d;
    if (round % 2 == 1) {
      d.set_phase(Phase::Established);
    }
    const std::uint32_t limit = round % 2 == 1 ? (1U << 20) : 4096U;
    Bytes junk(static_cast<std::size_t>(rng() % 96));
    for (auto& b : junk) {
      b = static_cast<std::uint8_t>(rng());
    }
    // Half the rounds start with a valid magic so the later fields are exercised.
    if (round % 4 >= 2 && junk.size() >= 4) {
      junk[0] = 0x21;
      junk[1] = 0x4D;
      junk[2] = 0x46;
      junk[3] = 0x33;
    }
    d.feed(junk);
    while (auto r = d.poll()) {
      if (!r->has_value()) {
        break;
      }
      REQUIRE((*r)->payload.size() <= limit);
    }
  }
}
