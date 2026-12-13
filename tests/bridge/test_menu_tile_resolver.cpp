// Unit tests for resolve_lua_load_targets on synthetic PE32+ images (pe_builder.hpp).
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>

#include "mf3/bridge/symbol_resolver.hpp"
#include "pe_builder.hpp"

namespace {

using namespace mf3::test;
using mf3::bridge::LuaLoadTargets;
using mf3::bridge::resolve_lua_load_targets;
using mf3::core::Errc;

struct LuaLoadFixture {
  static constexpr std::uint32_t kStrReaderErr = kRdata + 0x800;
  static constexpr std::uint32_t kStrEqLoad = kRdata + 0x840;

  static constexpr std::uint32_t kGenericReader = kText + 0x0100;
  static constexpr std::uint32_t kLuaBLoad = kText + 0x0200;
  static constexpr std::uint32_t kLuaLoad = kText + 0x0300;
  static constexpr std::uint32_t kCallerBufferX = kText + 0x0400;
  static constexpr std::uint32_t kCallerString = kText + 0x0440;
  static constexpr std::uint32_t kCallerFileX = kText + 0x0480;
  static constexpr std::uint32_t kLuaLoadCallSite = kLuaBLoad + 0x24;

  static PeBuilder build_valid(bool omit_fourth_caller = false, bool add_fifth_caller = false) {
    PeBuilder pe;
    pe.text(kStrReaderErr, "reader function must return a string");
    pe.text(kStrEqLoad, "=(load)");

    // generic_reader references the reader error string.
    pe.function(kGenericReader, kGenericReader + 0x40);
    pe.lea(kGenericReader + 0x08, kStrReaderErr);

    // luaB_load references "=(load)" and generic_reader, then calls lua_load 13 bytes later.
    pe.function(kLuaBLoad, kLuaBLoad + 0x80);
    pe.lea(kLuaBLoad + 0x08, kStrEqLoad);
    pe.lea(kLuaBLoad + 0x17, kGenericReader);
    pe.call(kLuaLoadCallSite, kLuaLoad);

    // lua_load target function.
    pe.function(kLuaLoad, kLuaLoad + 0x60);

    // Three additional direct callers (total 4 including luaB_load).
    pe.function(kCallerBufferX, kCallerBufferX + 0x30);
    pe.call(kCallerBufferX + 0x08, kLuaLoad);

    pe.function(kCallerString, kCallerString + 0x30);
    pe.jmp(kCallerString + 0x08, kLuaLoad);  // tail jump counts as direct caller

    if (!omit_fourth_caller) {
      pe.function(kCallerFileX, kCallerFileX + 0x30);
      pe.call(kCallerFileX + 0x08, kLuaLoad);
    }

    if (add_fifth_caller) {
      constexpr std::uint32_t kExtraCaller = kText + 0x0500;
      pe.function(kExtraCaller, kExtraCaller + 0x30);
      pe.call(kExtraCaller + 0x08, kLuaLoad);
    }
    return pe;
  }
};

}  // namespace

TEST_CASE("resolve_lua_load_targets resolves unique chain with four callers",
          "[symbol_resolver][menu_tile]") {
  PeBuilder pe = LuaLoadFixture::build_valid();
  const char* step = "";
  const auto res = resolve_lua_load_targets(pe.bytes(), &step);
  REQUIRE(res.has_value());
  CHECK(res->lua_load_rva == LuaLoadFixture::kLuaLoad);
  CHECK(res->lua_b_load_rva == LuaLoadFixture::kLuaBLoad);
  CHECK(res->generic_reader_rva == LuaLoadFixture::kGenericReader);
  CHECK(res->lua_load_call_rva == LuaLoadFixture::kLuaLoadCallSite);
  CHECK(res->callers == LuaLoadTargets::kExpectedCallers);
}

TEST_CASE("resolve_lua_load_targets rejects invalid PE image", "[symbol_resolver][menu_tile]") {
  std::vector<std::byte> junk(128, std::byte{0});
  const char* step = "";
  const auto res = resolve_lua_load_targets(junk, &step);
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error() == Errc::BadValue);
  CHECK(std::string(step) == "image headers");
}

TEST_CASE("resolve_lua_load_targets fails closed on missing or duplicate reader string",
          "[symbol_resolver][menu_tile]") {
  SECTION("missing string") {
    PeBuilder pe;
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
    CHECK(std::string(step) == "reader error string");
  }

  SECTION("duplicate string") {
    PeBuilder pe = LuaLoadFixture::build_valid();
    pe.text(kRdata + 0x900, "reader function must return a string");
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string(step) == "reader error string");
  }
}

TEST_CASE("resolve_lua_load_targets fails closed on ambiguous generic_reader or luaB_load",
          "[symbol_resolver][menu_tile]") {
  SECTION("two functions reference reader error string") {
    PeBuilder pe = LuaLoadFixture::build_valid();
    constexpr std::uint32_t kDupReader = kText + 0x0600;
    pe.function(kDupReader, kDupReader + 0x30);
    pe.lea(kDupReader + 0x04, LuaLoadFixture::kStrReaderErr);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string(step) == "generic_reader");
  }

  SECTION("two functions LEA generic_reader") {
    PeBuilder pe = LuaLoadFixture::build_valid();
    constexpr std::uint32_t kDupLoad = kText + 0x0600;
    pe.function(kDupLoad, kDupLoad + 0x30);
    pe.lea(kDupLoad + 0x04, LuaLoadFixture::kGenericReader);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string(step) == "luaB_load");
  }

  SECTION("two LEAs of generic_reader inside luaB_load") {
    PeBuilder pe = LuaLoadFixture::build_valid();
    pe.lea(LuaLoadFixture::kLuaBLoad + 0x40, LuaLoadFixture::kGenericReader);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string(step) == "generic_reader LEA in luaB_load");
  }
}

TEST_CASE("resolve_lua_load_targets enforces =(load) cross-check", "[symbol_resolver][menu_tile]") {
  SECTION("missing =(load) string") {
    PeBuilder pe = LuaLoadFixture::build_valid();
    pe.put8(LuaLoadFixture::kStrEqLoad, 'X');
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
    CHECK(std::string(step) == "=(load) string");
  }

  SECTION("=(load) referenced by a different function") {
    PeBuilder pe;
    pe.text(LuaLoadFixture::kStrReaderErr, "reader function must return a string");
    pe.text(LuaLoadFixture::kStrEqLoad, "=(load)");
    pe.function(LuaLoadFixture::kGenericReader, LuaLoadFixture::kGenericReader + 0x40);
    pe.lea(LuaLoadFixture::kGenericReader + 0x08, LuaLoadFixture::kStrReaderErr);
    pe.function(LuaLoadFixture::kLuaBLoad, LuaLoadFixture::kLuaBLoad + 0x80);
    pe.lea(LuaLoadFixture::kLuaBLoad + 0x17, LuaLoadFixture::kGenericReader);
    pe.call(LuaLoadFixture::kLuaLoadCallSite, LuaLoadFixture::kLuaLoad);
    pe.function(LuaLoadFixture::kLuaLoad, LuaLoadFixture::kLuaLoad + 0x60);
    constexpr std::uint32_t kOtherFn = kText + 0x0600;
    pe.function(kOtherFn, kOtherFn + 0x30);
    pe.lea(kOtherFn + 0x04, LuaLoadFixture::kStrEqLoad);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string(step) == "=(load) cross-check");
  }
}

TEST_CASE("resolve_lua_load_targets requires call shortly after LEA and exactly four callers",
          "[symbol_resolver][menu_tile]") {
  SECTION("no call after LEA") {
    PeBuilder pe = LuaLoadFixture::build_valid();
    pe.put8(LuaLoadFixture::kLuaLoadCallSite, 0x90);  // wipe CALL opcode
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
    CHECK(std::string(step) == "lua_load call after generic_reader LEA");
  }

  SECTION("call beyond short window") {
    PeBuilder pe;
    pe.text(LuaLoadFixture::kStrReaderErr, "reader function must return a string");
    pe.text(LuaLoadFixture::kStrEqLoad, "=(load)");
    pe.function(LuaLoadFixture::kGenericReader, LuaLoadFixture::kGenericReader + 0x40);
    pe.lea(LuaLoadFixture::kGenericReader + 0x08, LuaLoadFixture::kStrReaderErr);
    pe.function(LuaLoadFixture::kLuaBLoad, LuaLoadFixture::kLuaBLoad + 0x100);
    pe.lea(LuaLoadFixture::kLuaBLoad + 0x08, LuaLoadFixture::kStrEqLoad);
    pe.lea(LuaLoadFixture::kLuaBLoad + 0x10, LuaLoadFixture::kGenericReader);
    pe.call(LuaLoadFixture::kLuaBLoad + 0x80, LuaLoadFixture::kLuaLoad);  // 0x70 > 64 bytes
    pe.function(LuaLoadFixture::kLuaLoad, LuaLoadFixture::kLuaLoad + 0x60);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
    CHECK(std::string(step) == "lua_load call after generic_reader LEA");
  }

  SECTION("three callers fails NotFound") {
    PeBuilder pe = LuaLoadFixture::build_valid(/*omit_fourth_caller=*/true);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
    CHECK(std::string(step) == "lua_load caller count");
  }

  SECTION("five callers fails Ambiguous") {
    PeBuilder pe = LuaLoadFixture::build_valid(/*omit_fourth_caller=*/false,
                                               /*add_fifth_caller=*/true);
    const char* step = "";
    const auto res = resolve_lua_load_targets(pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string(step) == "lua_load caller count");
  }
}
