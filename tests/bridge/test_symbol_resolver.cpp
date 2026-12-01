#include <catch2/catch_test_macros.hpp>

#include "mf3/bridge/symbol_resolver.hpp"
#include "pe_builder.hpp"

namespace {

using mf3::bridge::resolve_makeseed;
using mf3::core::Errc;
using mf3::test::kText;
using mf3::test::PeBuilder;

constexpr std::uint32_t kNewState = kText + 0x000;
constexpr std::uint32_t kMakeSeed = kText + 0x100;
constexpr std::uint32_t kOtherCaller = kText + 0x200;
constexpr std::uint32_t kOtherTime = kText + 0x300;

// lua_newstate calls makeseed; makeseed calls _time64 and takes lua_newstate's address.
void add_lua(PeBuilder& pe) {
  pe.function(kNewState, kNewState + 0x80);
  pe.call(kNewState + 0x10, kMakeSeed);
  pe.function(kMakeSeed, kMakeSeed + 0x70);
  pe.call_import(kMakeSeed + 0x08);
  pe.lea(kMakeSeed + 0x20, kNewState);
}

// A function that calls _time64 and has one caller, but never takes its address.
void add_decoy(PeBuilder& pe) {
  pe.function(kOtherCaller, kOtherCaller + 0x40);
  pe.call(kOtherCaller + 0x04, kOtherTime);
  pe.function(kOtherTime, kOtherTime + 0x40);
  pe.call_import(kOtherTime + 0x04);
}

}  // namespace

TEST_CASE("makeseed is the time caller that takes its only caller's address", "[resolver]") {
  PeBuilder pe;
  add_lua(pe);
  add_decoy(pe);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE(found);
  REQUIRE(found->makeseed_rva == kMakeSeed);
  REQUIRE(found->lua_newstate_rva == kNewState);
}

TEST_CASE("an image without the _time64 import is not resolved", "[resolver]") {
  PeBuilder pe("_time32");
  add_lua(pe);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE_FALSE(found);
  REQUIRE(found.error() == Errc::NotFound);
}

TEST_CASE("two matching functions fail closed as ambiguous", "[resolver]") {
  PeBuilder pe;
  add_lua(pe);
  add_decoy(pe);
  pe.lea(kOtherTime + 0x20, kOtherCaller);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE_FALSE(found);
  REQUIRE(found.error() == Errc::Ambiguous);
}

TEST_CASE("a candidate with two call sites is rejected", "[resolver]") {
  PeBuilder pe;
  add_lua(pe);
  add_decoy(pe);
  pe.call(kOtherCaller + 0x10, kMakeSeed);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE_FALSE(found);
  REQUIRE(found.error() == Errc::NotFound);
}

TEST_CASE("a long function is not taken for makeseed", "[resolver]") {
  PeBuilder pe;
  pe.function(kNewState, kNewState + 0x80);
  pe.call(kNewState + 0x10, kMakeSeed);
  pe.function(kMakeSeed, kMakeSeed + 0x201);
  pe.call_import(kMakeSeed + 0x08);
  pe.lea(kMakeSeed + 0x20, kNewState);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE_FALSE(found);
  REQUIRE(found.error() == Errc::NotFound);
}

TEST_CASE("a call from a chained .pdata chunk belongs to the primary function", "[resolver]") {
  PeBuilder pe;
  pe.function(kNewState, kNewState + 0x20);
  pe.chunk(kNewState + 0x20, kNewState + 0x80, kNewState, kNewState + 0x20);
  pe.call(kNewState + 0x40, kMakeSeed);
  pe.function(kMakeSeed, kMakeSeed + 0x70);
  pe.call_import(kMakeSeed + 0x08);
  pe.lea(kMakeSeed + 0x20, kNewState);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE(found);
  REQUIRE(found->lua_newstate_rva == kNewState);
}

TEST_CASE("a call to _time64 through an import thunk is recognised", "[resolver]") {
  constexpr std::uint32_t kThunk = kText + 0x800;
  PeBuilder pe;
  pe.function(kNewState, kNewState + 0x80);
  pe.call(kNewState + 0x10, kMakeSeed);
  pe.function(kMakeSeed, kMakeSeed + 0x70);
  pe.call(kMakeSeed + 0x08, kThunk);
  pe.lea(kMakeSeed + 0x20, kNewState);
  pe.jmp_import(kThunk);

  const auto found = resolve_makeseed(pe.bytes());

  REQUIRE(found);
  REQUIRE(found->makeseed_rva == kMakeSeed);
}

TEST_CASE("malformed images are rejected without reading out of bounds", "[resolver]") {
  PeBuilder pe;
  add_lua(pe);
  auto image = pe.bytes();

  SECTION("empty") { image.clear(); }
  SECTION("headers cut off") { image.resize(0x90); }
  SECTION("PE offset past the end") { image[0x3C + 2] = std::byte{0xFF}; }
  SECTION("not a PE") { image[0] = std::byte{0}; }

  const auto found = resolve_makeseed(image);

  REQUIRE_FALSE(found);
  REQUIRE(found.error() == Errc::BadValue);
}

TEST_CASE("an image truncated before .pdata does not crash the resolver", "[resolver]") {
  PeBuilder pe;
  add_lua(pe);
  auto image = pe.bytes();
  image.resize(mf3::test::kPdata);

  REQUIRE_FALSE(resolve_makeseed(image));
}
