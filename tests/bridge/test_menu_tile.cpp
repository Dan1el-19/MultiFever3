// Portable unit tests for main-menu `lua_load` prefix helpers (chunk filter, reader wrapper,
// one-line prefix invariants).
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/bridge/menu_tile.hpp"

namespace {

using mf3::bridge::is_main_menu_chunk;
using mf3::bridge::is_menu_probe_chunk;
using mf3::bridge::lua_load_mode_allows_text;
using mf3::bridge::menu_prefix_reader;
using mf3::bridge::menu_probe_m4_prefix;
using mf3::bridge::menu_tile_prefix;
using mf3::bridge::PrefixReaderState;

struct ChunkedReader {
  std::vector<std::string> blocks;
  std::size_t next = 0;

  static const char* read(void* /*lua_state*/, void* ud, std::size_t* sz) {
    auto* self = static_cast<ChunkedReader*>(ud);
    if (self->next >= self->blocks.size()) {
      *sz = 0;
      return nullptr;
    }
    const std::string& b = self->blocks[self->next++];
    *sz = b.size();
    return b.data();
  }
};

std::string drain_reader(PrefixReaderState& st) {
  std::string out;
  for (;;) {
    std::size_t sz = 0;
    const char* ptr = menu_prefix_reader(nullptr, &st, &sz);
    if (ptr == nullptr || sz == 0) break;
    out.append(ptr, sz);
  }
  return out;
}

}  // namespace

TEST_CASE("is_main_menu_chunk matches exact suffix with zero false positives", "[menu_tile]") {
  CHECK(is_main_menu_chunk("gui/menu/main_menu.tl"));
  CHECK(is_main_menu_chunk("::/gui/menu/main_menu.tl"));
  CHECK(is_main_menu_chunk("@::/gui/menu/main_menu.tl"));
  CHECK(is_main_menu_chunk("base::/gui/menu/main_menu.tl"));

  CHECK_FALSE(is_main_menu_chunk(nullptr));
  CHECK_FALSE(is_main_menu_chunk(""));
  CHECK_FALSE(is_main_menu_chunk("main_menu.tl"));
  CHECK_FALSE(is_main_menu_chunk("gui/menu/main_page.tl"));
  CHECK_FALSE(is_main_menu_chunk("gui/menu/main_menu.tl.bak"));
  CHECK_FALSE(is_main_menu_chunk("gui/menu/main_menu.lua"));
  CHECK_FALSE(is_main_menu_chunk("gui/main/react.lua"));
}

TEST_CASE("lua_load_mode_allows_text handles null and explicit modes", "[menu_tile]") {
  CHECK(lua_load_mode_allows_text(nullptr));
  CHECK(lua_load_mode_allows_text("t"));
  CHECK(lua_load_mode_allows_text("bt"));
  CHECK(lua_load_mode_allows_text("tb"));
  CHECK_FALSE(lua_load_mode_allows_text("b"));
  CHECK_FALSE(lua_load_mode_allows_text(""));
}

TEST_CASE("is_menu_probe_chunk filters gui/menu/ paths safely", "[menu_tile]") {
  CHECK(is_menu_probe_chunk("::/gui/menu/main_menu.tl"));
  CHECK(is_menu_probe_chunk("::/gui/menu/main_page.tl"));
  CHECK_FALSE(is_menu_probe_chunk(nullptr));
  CHECK_FALSE(is_menu_probe_chunk("::/gui/main/react.lua"));
}

TEST_CASE("menu_prefix_reader injects prefix before multi-block text chunks", "[menu_tile]") {
  ChunkedReader src{.blocks = {"local a = 1\n", "return a\n"}};
  constexpr std::string_view kPrefix = "do end; ";

  PrefixReaderState st{};
  st.orig_reader = &ChunkedReader::read;
  st.orig_data = &src;
  st.prefix = kPrefix.data();
  st.prefix_len = kPrefix.size();

  const std::string combined = drain_reader(st);
  CHECK(combined == "do end; local a = 1\nreturn a\n");
  CHECK(st.has_first_byte);
  CHECK(st.first_byte == static_cast<std::uint8_t>('l'));
  CHECK(st.first_sz == 12);
  CHECK(st.injected);
  CHECK_FALSE(st.skipped_bytecode);
}

TEST_CASE("menu_prefix_reader skips binary bytecode chunks starting with 0x1B", "[menu_tile]") {
  ChunkedReader src{.blocks = {std::string("\x1bLua\x52\x00", 6), std::string("rest", 4)}};
  constexpr std::string_view kPrefix = "do end; ";

  PrefixReaderState st{};
  st.orig_reader = &ChunkedReader::read;
  st.orig_data = &src;
  st.prefix = kPrefix.data();
  st.prefix_len = kPrefix.size();

  const std::string combined = drain_reader(st);
  CHECK(combined == std::string("\x1bLua\x52\x00rest", 10));
  CHECK(st.has_first_byte);
  CHECK(st.first_byte == 0x1BU);
  CHECK(st.first_sz == 6);
  CHECK_FALSE(st.injected);
  CHECK(st.skipped_bytecode);
}

TEST_CASE("menu_prefix_reader skips the Loader require stub of the same chunk name",
          "[menu_tile]") {
  // Observed in build 40444 (docs/testing/menu_tile_probes.md section 3): the 79-byte outer chunk
  // that the game's loader builds for ::/gui/menu/main_menu.tl.
  const std::string stub =
      "local temp = require \"::/gui/menu/main_menu.tl\" function data() return temp end";
  REQUIRE(stub.size() == 79);
  constexpr std::string_view kPrefix = "do end; ";

  SECTION("whole stub in one block") {
    ChunkedReader src{.blocks = {stub}};
    PrefixReaderState st{};
    st.orig_reader = &ChunkedReader::read;
    st.orig_data = &src;
    st.prefix = kPrefix.data();
    st.prefix_len = kPrefix.size();

    CHECK(drain_reader(st) == stub);
    CHECK(st.skipped_stub);
    CHECK_FALSE(st.injected);
    CHECK_FALSE(st.skipped_bytecode);
  }

  SECTION("a text chunk that merely starts with local is still injected") {
    ChunkedReader src{.blocks = {"local temp = 1\nreturn temp\n"}};
    PrefixReaderState st{};
    st.orig_reader = &ChunkedReader::read;
    st.orig_data = &src;
    st.prefix = kPrefix.data();
    st.prefix_len = kPrefix.size();

    CHECK(drain_reader(st) == "do end; local temp = 1\nreturn temp\n");
    CHECK_FALSE(st.skipped_stub);
    CHECK(st.injected);
  }
}

TEST_CASE("menu_prefix_reader passes empty and null-prefix chunks untouched", "[menu_tile]") {
  SECTION("empty chunk") {
    ChunkedReader src{};
    constexpr std::string_view kPrefix = "do end; ";
    PrefixReaderState st{};
    st.orig_reader = &ChunkedReader::read;
    st.orig_data = &src;
    st.prefix = kPrefix.data();
    st.prefix_len = kPrefix.size();

    CHECK(drain_reader(st).empty());
    CHECK_FALSE(st.has_first_byte);
    CHECK_FALSE(st.injected);
    CHECK_FALSE(st.skipped_bytecode);
  }

  SECTION("null prefix (probe M3 observe-only)") {
    ChunkedReader src{.blocks = {"local react = ug_require('/gui/main/react.lua')"}};
    PrefixReaderState st{};
    st.orig_reader = &ChunkedReader::read;
    st.orig_data = &src;
    st.prefix = nullptr;
    st.prefix_len = 0;

    CHECK(drain_reader(st) == "local react = ug_require('/gui/main/react.lua')");
    CHECK(st.has_first_byte);
    CHECK(st.first_byte == static_cast<std::uint8_t>('l'));
    CHECK(st.first_sz == src.blocks.front().size());
    CHECK_FALSE(st.injected);
    CHECK_FALSE(st.skipped_bytecode);
  }
}

TEST_CASE("menu_tile_prefix and menu_probe_m4_prefix are single-line statements", "[menu_tile]") {
  for (const std::string_view prefix : {menu_tile_prefix(), menu_probe_m4_prefix()}) {
    REQUIRE_FALSE(prefix.empty());
    CHECK(prefix.find('\n') == std::string_view::npos);
    CHECK(prefix.find('\r') == std::string_view::npos);
    CHECK(prefix.starts_with("do "));
    CHECK(prefix.ends_with("end; "));
  }
  CHECK(menu_tile_prefix().find("mf3_menu_1::/mf3_menu.lua") != std::string_view::npos);
  CHECK(menu_tile_prefix().find("_ug_filePathRequireStack") != std::string_view::npos);
  CHECK(menu_tile_prefix().find("_currentModIdTr") != std::string_view::npos);
  CHECK(menu_tile_prefix().find("_m.install") != std::string_view::npos);
  CHECK(menu_probe_m4_prefix().find("mf3_menu_1::/mf3_menu.lua") != std::string_view::npos);
  CHECK(menu_probe_m4_prefix().find("_m.install") == std::string_view::npos);
}
