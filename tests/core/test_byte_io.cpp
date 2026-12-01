#include <catch2/catch_test_macros.hpp>

#include "mf3/core/net/byte_io.hpp"

using namespace mf3::core;

TEST_CASE("writer emits little-endian fixed-width integers", "[byte_io]") {
  Bytes out;
  ByteWriter w(out);
  w.u8(0xAB);
  w.u16(0x1234);
  w.u32(0x01020304U);
  w.u64(0x0102030405060708ULL);
  w.i32(-2);

  const Bytes expected = {0xAB, 0x34, 0x12, 0x04, 0x03, 0x02, 0x01, 0x08, 0x07, 0x06,
                          0x05, 0x04, 0x03, 0x02, 0x01, 0xFE, 0xFF, 0xFF, 0xFF};
  REQUIRE(out == expected);
  REQUIRE(w.ok());
}

TEST_CASE("reader round-trips what the writer wrote", "[byte_io]") {
  Bytes out;
  ByteWriter w(out);
  Hash256 h{};
  h[0] = 7;
  h[31] = 9;
  w.u8(1);
  w.u16(65535);
  w.u32(0xDEADBEEFU);
  w.u64(0xFEDCBA9876543210ULL);
  w.i32(-123456);
  w.hash(h);
  w.string("zażółć");
  const Bytes blob = {1, 2, 3};
  w.blob(blob);

  ByteReader r(out);
  REQUIRE(r.u8() == 1);
  REQUIRE(r.u16() == 65535);
  REQUIRE(r.u32() == 0xDEADBEEFU);
  REQUIRE(r.u64() == 0xFEDCBA9876543210ULL);
  REQUIRE(r.i32() == -123456);
  REQUIRE(r.hash() == h);
  REQUIRE(r.string(64) == "zażółć");
  const auto b = r.blob(16);
  REQUIRE(Bytes(b.begin(), b.end()) == blob);
  REQUIRE(r.finish().has_value());
}

TEST_CASE("reading past the end is a sticky Truncated error", "[byte_io]") {
  const Bytes in = {1, 2, 3};
  ByteReader r(in);
  REQUIRE(r.u16() == 0x0201);
  REQUIRE(r.u32() == 0);  // only one byte left
  REQUIRE_FALSE(r.ok());
  REQUIRE(r.u8() == 0);  // stays failed, does not recover
  const auto f = r.finish();
  REQUIRE_FALSE(f.has_value());
  REQUIRE(f.error() == Errc::Truncated);
}

TEST_CASE("finish reports trailing bytes", "[byte_io]") {
  const Bytes in = {1, 2};
  ByteReader r(in);
  REQUIRE(r.u8() == 1);
  REQUIRE(r.finish().error() == Errc::TrailingBytes);
}

TEST_CASE("string and blob lengths are checked before reading", "[byte_io]") {
  Bytes out;
  ByteWriter w(out);
  w.string("abcdef");

  ByteReader r(out);
  REQUIRE(r.string(5).empty());
  REQUIRE(r.finish().error() == Errc::TooLarge);

  Bytes big;
  ByteWriter w2(big);
  w2.u32(0xFFFFFFFFU);  // blob claiming 4 GiB
  ByteReader r2(big);
  REQUIRE(r2.blob(1024).empty());
  REQUIRE(r2.finish().error() == Errc::TooLarge);
}

TEST_CASE("count rejects values above the limit or beyond the remaining bytes", "[byte_io]") {
  {
    Bytes out;
    ByteWriter w(out);
    w.u32(5);
    ByteReader r(out);
    REQUIRE(r.count(1, 4) == 0);
    REQUIRE(r.finish().error() == Errc::TooLarge);
  }
  {
    Bytes out;
    ByteWriter w(out);
    w.u32(3);
    w.u64(0);  // 8 bytes follow, but 3 elements of 4 bytes need 12
    ByteReader r(out);
    REQUIRE(r.count(4, 10) == 0);
    REQUIRE(r.finish().error() == Errc::Truncated);
  }
  {
    Bytes out;
    ByteWriter w(out);
    w.u32(2);
    w.u64(0);
    ByteReader r(out);
    REQUIRE(r.count(4, 10) == 2);
    REQUIRE(r.ok());
  }
}

TEST_CASE("writer refuses strings that do not fit the length prefix", "[byte_io]") {
  Bytes out;
  ByteWriter w(out);
  w.string(std::string(65536, 'x'));
  REQUIRE_FALSE(w.ok());
  Bytes out2;
  ByteWriter w2(out2);
  w2.string(std::string(65535, 'x'));
  REQUIRE(w2.ok());
}
