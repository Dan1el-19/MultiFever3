// Windows SafetyHook end-to-end tests for the main-menu `lua_load` hook (Task A).
#include <windows.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/bridge/menu_tile.hpp"
#include "mf3/bridge/menu_tile_hook.hpp"
#include "pe_builder.hpp"

namespace {

using namespace mf3::test;
using namespace mf3::bridge;

std::vector<std::string> g_log;
void record_log(const char* line) noexcept { g_log.emplace_back(line); }

struct ScopeGuard {
  explicit ScopeGuard(void (*fn)() noexcept) noexcept : cleanup(fn) {}
  ~ScopeGuard() {
    if (cleanup != nullptr) cleanup();
  }
  ScopeGuard(const ScopeGuard&) = delete;
  ScopeGuard& operator=(const ScopeGuard&) = delete;
  void (*cleanup)() noexcept = nullptr;
};

std::span<std::byte> alloc_exec(PeBuilder& pe) {
  auto* mem = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  REQUIRE(mem != nullptr);
  std::ranges::copy(pe.bytes(), mem);
  return {mem, kImageSize};
}

void free_exec(std::span<std::byte> image) noexcept {
  if (!image.empty()) VirtualFree(image.data(), 0, MEM_RELEASE);
}

void emit_nops(PeBuilder& pe, std::uint32_t at, std::uint32_t count) {
  for (std::uint32_t i = 0; i < count; ++i) pe.put8(at + i, 0x90);
}

void emit_abs_jmp(PeBuilder& pe, std::uint32_t at, std::uint64_t target) {
  // mov rax, imm64; jmp rax (12 bytes)
  pe.put8(at, 0x48);
  pe.put8(at + 1, 0xB8);
  pe.put64(at + 2, target);
  pe.put8(at + 10, 0xFF);
  pe.put8(at + 11, 0xE0);
}

struct CapturedLoad {
  void* lua_state = nullptr;
  std::string chunkname;
  std::string mode;
  std::string body;
};

CapturedLoad g_last_load;

int fake_lua_load(void* lua_state, LuaReaderFn reader, void* data, const char* chunkname,
                  const char* mode) noexcept {
  g_last_load = {};
  g_last_load.lua_state = lua_state;
  g_last_load.chunkname = chunkname != nullptr ? chunkname : "<null>";
  g_last_load.mode = mode != nullptr ? mode : "<null>";
  if (reader != nullptr) {
    for (;;) {
      std::size_t sz = 0;
      const char* buf = reader(lua_state, data, &sz);
      if (buf == nullptr || sz == 0) break;
      g_last_load.body.append(buf, sz);
    }
  }
  return 0;
}

struct BufReader {
  const char* ptr = nullptr;
  std::size_t len = 0;
  bool done = false;

  static const char* read(void* /*L*/, void* ud, std::size_t* sz) {
    auto* self = static_cast<BufReader*>(ud);
    if (self->done || self->ptr == nullptr || self->len == 0) {
      *sz = 0;
      return nullptr;
    }
    self->done = true;
    *sz = self->len;
    return self->ptr;
  }
};

constexpr std::uint32_t kLuaLoadRva = kText + 0x0300;

PeBuilder build_menu_image(bool pre_hook_jmp = false) {
  PeBuilder pe;
  constexpr std::uint32_t kStrReaderErr = kRdata + 0x800;
  constexpr std::uint32_t kStrEqLoad = kRdata + 0x840;
  constexpr std::uint32_t kGenericReader = kText + 0x0100;
  constexpr std::uint32_t kLuaBLoad = kText + 0x0200;
  constexpr std::uint32_t kCaller1 = kText + 0x0400;
  constexpr std::uint32_t kCaller2 = kText + 0x0440;
  constexpr std::uint32_t kCaller3 = kText + 0x0480;

  pe.text(kStrReaderErr, "reader function must return a string");
  pe.text(kStrEqLoad, "=(load)");

  pe.function(kGenericReader, kGenericReader + 0x40);
  pe.lea(kGenericReader + 0x08, kStrReaderErr);

  pe.function(kLuaBLoad, kLuaBLoad + 0x80);
  pe.lea(kLuaBLoad + 0x08, kStrEqLoad);
  pe.lea(kLuaBLoad + 0x17, kGenericReader);
  pe.call(kLuaBLoad + 0x24, kLuaLoadRva);

  pe.function(kLuaLoadRva, kLuaLoadRva + 0x60);
  if (pre_hook_jmp) {
    pe.jmp(kLuaLoadRva, kText + 0x0500);
  } else {
    emit_nops(pe, kLuaLoadRva, 16);
    emit_abs_jmp(pe, kLuaLoadRva + 16, reinterpret_cast<std::uint64_t>(&fake_lua_load));
  }

  pe.function(kCaller1, kCaller1 + 0x30);
  pe.call(kCaller1 + 0x08, kLuaLoadRva);
  pe.function(kCaller2, kCaller2 + 0x30);
  pe.call(kCaller2 + 0x08, kLuaLoadRva);
  pe.function(kCaller3, kCaller3 + 0x30);
  pe.call(kCaller3 + 0x08, kLuaLoadRva);
  return pe;
}

}  // namespace

TEST_CASE("menu_tile hook injects one-line prefix on main_menu.tl and skips bytecode/others",
          "[menu_tile_hook]") {
  deactivate_menu_tile_hook();
  const ScopeGuard cleanup(&deactivate_menu_tile_hook);

  PeBuilder pe = build_menu_image();
  auto image = alloc_exec(pe);

  g_log.clear();
  const auto res = activate_menu_tile_hook(image, record_log, MenuTileHookMode::Inject);
  REQUIRE(res.has_value());
  CHECK(menu_tile_hook_active());

  using LuaLoadFn = int (*)(void*, LuaReaderFn, void*, const char*, const char*);
  const auto call_lua_load = reinterpret_cast<LuaLoadFn>(image.data() + res->lua_load_rva);
  int fake_state = 1;

  // 1. Non-matching chunk passes straight through unchanged.
  {
    const std::string src = "local x = 1\n";
    BufReader r{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&fake_state, &BufReader::read, &r, "::/gui/main/react.lua", "bt") == 0);
    CHECK(g_last_load.body == src);
  }

  // 2. First load of gui/menu/main_menu.tl (text source) receives the production prefix.
  {
    const std::string src = "local react = ug_require('/gui/main/react.lua')\n";
    BufReader r{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&fake_state, &BufReader::read, &r, "::/gui/menu/main_menu.tl", "bt") == 0);
    const std::string expected = std::string(menu_tile_prefix()) + src;
    CHECK(g_last_load.body == expected);
  }

  // 3. Subsequent load from bytecode cache (starts with 0x1B) is NOT prefixed again.
  {
    const std::string bc(
        "\x1b"
        "Lua\x52\x00"
        "cached",
        12);
    BufReader r{.ptr = bc.data(), .len = bc.size()};
    CHECK(call_lua_load(&fake_state, &BufReader::read, &r, "::/gui/menu/main_menu.tl", "bt") == 0);
    CHECK(g_last_load.body == bc);
  }

  // 3b. The Loader require stub shares the chunk name and must not be prefixed (M9).
  {
    const std::string stub =
        "local temp = require \"::/gui/menu/main_menu.tl\" function data() return temp end";
    BufReader r{.ptr = stub.data(), .len = stub.size()};
    CHECK(call_lua_load(&fake_state, &BufReader::read, &r, "::/gui/menu/main_menu.tl", nullptr) ==
          0);
    CHECK(g_last_load.body == stub);
  }

  // 4. Binary-only mode ("b") is skipped even if text bytes are supplied.
  {
    const std::string src = "local x = 2\n";
    BufReader r{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&fake_state, &BufReader::read, &r, "::/gui/menu/main_menu.tl", "b") == 0);
    CHECK(g_last_load.body == src);
  }

  const MenuTileStats st = menu_tile_stats();
  CHECK(st.main_menu_hits == 4);
  CHECK(st.skipped_stub == 1);
  CHECK(st.injected == 1);
  CHECK(st.skipped_bytecode == 1);
  CHECK(st.skipped_mode == 1);
  CHECK(st.probe_chunks == 0);  // fast path never touches probe counters in Inject mode

  deactivate_menu_tile_hook();
  CHECK_FALSE(menu_tile_hook_active());

  // After deactivation, main_menu.tl is no longer modified.
  {
    const std::string src = "local react = ug_require('/gui/main/react.lua')\n";
    BufReader r{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&fake_state, &BufReader::read, &r, "::/gui/menu/main_menu.tl", "bt") == 0);
    CHECK(g_last_load.body == src);
  }

  free_exec(image);
}

TEST_CASE("menu_tile hook ProbeM3 observes without modifying and ProbeM4 injects M4 prefix",
          "[menu_tile_hook]") {
  deactivate_menu_tile_hook();
  const ScopeGuard cleanup(&deactivate_menu_tile_hook);

  PeBuilder pe = build_menu_image();
  auto image = alloc_exec(pe);
  using LuaLoadFn = int (*)(void*, LuaReaderFn, void*, const char*, const char*);

  SECTION("ProbeM3 observe-only") {
    g_log.clear();
    const auto res = activate_menu_tile_hook(image, record_log, MenuTileHookMode::ProbeM3);
    REQUIRE(res.has_value());
    const auto call_lua_load = reinterpret_cast<LuaLoadFn>(image.data() + res->lua_load_rva);
    int state1 = 1;
    int state2 = 2;
    const std::string src = "local react = 1\n";
    BufReader r1{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&state1, &BufReader::read, &r1, "::/gui/menu/main_menu.tl", "bt") == 0);
    CHECK(g_last_load.body == src);  // untouched!
    BufReader r2{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&state2, &BufReader::read, &r2, "::/gui/menu/main_page.tl", "bt") == 0);

    const MenuTileStats st = menu_tile_stats();
    CHECK(st.main_menu_hits == 1);
    CHECK(st.injected == 0);
    CHECK(st.probe_chunks == 2);
    CHECK(st.probe_states == 2);
    deactivate_menu_tile_hook();
  }

  SECTION("ProbeM4 log-only prefix") {
    g_log.clear();
    const auto res = activate_menu_tile_hook(image, record_log, MenuTileHookMode::ProbeM4);
    REQUIRE(res.has_value());
    const auto call_lua_load = reinterpret_cast<LuaLoadFn>(image.data() + res->lua_load_rva);
    int state1 = 1;
    const std::string src = "local react = 1\n";
    BufReader r1{.ptr = src.data(), .len = src.size()};
    CHECK(call_lua_load(&state1, &BufReader::read, &r1, "::/gui/menu/main_menu.tl", "bt") == 0);
    CHECK(g_last_load.body == std::string(menu_probe_m4_prefix()) + src);

    const MenuTileStats st = menu_tile_stats();
    CHECK(st.main_menu_hits == 1);
    CHECK(st.injected == 1);
    deactivate_menu_tile_hook();
  }

  free_exec(image);
}

TEST_CASE("menu_tile hook fails closed when lua_load entry is already hooked (M10)",
          "[menu_tile_hook][fail_closed]") {
  deactivate_menu_tile_hook();
  const ScopeGuard cleanup(&deactivate_menu_tile_hook);

  PeBuilder pe = build_menu_image(/*pre_hook_jmp=*/true);
  auto image = alloc_exec(pe);

  g_log.clear();
  const char* step = "";
  const auto res = activate_menu_tile_hook(image, record_log, MenuTileHookMode::Inject, &step);
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error() == mf3::core::Errc::Ambiguous);
  CHECK(std::string(step).find("already hooked") != std::string::npos);
  CHECK_FALSE(menu_tile_hook_active());

  free_exec(image);
}
