#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "mf3/bridge/build_gate.hpp"
#include "pe_builder.hpp"

namespace {

using namespace mf3::bridge;

// Offsets in the image of PeBuilder: PE header at 0x80, optional header 24 later.
constexpr std::uint32_t kPe = 0x80;
constexpr std::uint32_t kOptional = kPe + 24;

void stamp_as(mf3::test::PeBuilder& pe, const BuildFingerprint& build) {
  pe.put16(kPe + 6, build.sections);
  pe.put32(kPe + 8, build.time_date_stamp);
  pe.put32(kOptional + 56, build.size_of_image);
  pe.put32(kOptional + 64, build.checksum);
}

}  // namespace

TEST_CASE("the fingerprint is read from the headers", "[build_gate]") {
  mf3::test::PeBuilder pe;
  stamp_as(pe,
           {.time_date_stamp = 0x11223344, .size_of_image = 0x5000, .checksum = 7, .sections = 5});

  const auto found = read_build_fingerprint(pe.bytes());

  REQUIRE(found);
  CHECK(found->time_date_stamp == 0x11223344);
  CHECK(found->size_of_image == 0x5000);
  CHECK(found->checksum == 7);
  CHECK(found->sections == 5);
}

TEST_CASE("only the exact build passes the gate", "[build_gate]") {
  mf3::test::PeBuilder pe;
  CHECK_FALSE(matches_build(pe.bytes(), kBuild40444));

  stamp_as(pe, kBuild40444);
  CHECK(matches_build(pe.bytes(), kBuild40444));

  SECTION("a different time stamp") {
    pe.put32(kPe + 8, kBuild40444.time_date_stamp + 1);
    CHECK_FALSE(matches_build(pe.bytes(), kBuild40444));
  }
  SECTION("a different size") {
    pe.put32(kOptional + 56, kBuild40444.size_of_image + 0x1000);
    CHECK_FALSE(matches_build(pe.bytes(), kBuild40444));
  }
  SECTION("a different checksum") {
    pe.put32(kOptional + 64, kBuild40444.checksum + 1);
    CHECK_FALSE(matches_build(pe.bytes(), kBuild40444));
  }
  SECTION("a different number of sections") {
    pe.put16(kPe + 6, kBuild40444.sections + 1);
    CHECK_FALSE(matches_build(pe.bytes(), kBuild40444));
  }
}

TEST_CASE("something that is not a PE32+ image has no fingerprint", "[build_gate]") {
  mf3::test::PeBuilder pe;

  SECTION("no MZ") {
    pe.put8(0, 0);
    CHECK_FALSE(read_build_fingerprint(pe.bytes()));
  }
  SECTION("no PE signature") {
    pe.put8(kPe, 0);
    CHECK_FALSE(read_build_fingerprint(pe.bytes()));
  }
  SECTION("32 bit optional header") {
    pe.put16(kOptional, 0x10B);
    CHECK_FALSE(read_build_fingerprint(pe.bytes()));
  }
  SECTION("empty and truncated") {
    CHECK_FALSE(read_build_fingerprint({}));
    pe.bytes().resize(0x90);
    CHECK_FALSE(read_build_fingerprint(pe.bytes()));
  }
  SECTION("a header offset outside the image") {
    pe.put32(0x3C, 0xFFFFFFF0);
    CHECK_FALSE(read_build_fingerprint(pe.bytes()));
  }
}
