// Windows SafetyHook end-to-end tests for the four determinism hooks and fail-closed blocking.
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "mf3/bridge/build_gate.hpp"
#include "mf3/bridge/config.hpp"
#include "mf3/bridge/determinism.hpp"
#include "mf3/bridge/determinism_hooks.hpp"
#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/os_time.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/bridge/sync_hook.hpp"
#include "os_image.hpp"
#include "pe_builder.hpp"

namespace {

using namespace mf3::test;
using namespace mf3::bridge;

std::vector<std::string> g_log;
void record_log(const char* line) noexcept { g_log.emplace_back(line); }

struct ScopeGuard {
  explicit ScopeGuard(void (*cleanup)() noexcept) noexcept : fn(cleanup) {}
  ~ScopeGuard() {
    if (fn != nullptr) fn();
  }
  ScopeGuard(const ScopeGuard&) = delete;
  ScopeGuard& operator=(const ScopeGuard&) = delete;
  void (*fn)() noexcept = nullptr;
};

struct BlockResetGuard {
  ~BlockResetGuard() { clear_host_join_block_for_test(); }
};

std::span<std::byte> alloc_exec(PeBuilder& pe) {
  auto* memory = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  REQUIRE(memory != nullptr);
  std::ranges::copy(pe.bytes(), memory);
  return {memory, kImageSize};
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

void emit_vmovups(PeBuilder& pe, std::uint32_t at, std::uint32_t target) {
  // vmovups xmm0, [rip+disp32]
  pe.put8(at, 0xC5);
  pe.put8(at + 1, 0xF8);
  pe.put8(at + 2, 0x10);
  pe.put8(at + 3, 0x05);
  pe.put32(at + 4, target - (at + 8));
}

// ===========================================================================
// Hook 1 fake target state
// ===========================================================================
std::uint32_t g_fake_hwc_value = 16;
std::uint32_t fake_hwc() noexcept { return g_fake_hwc_value; }

// ===========================================================================
// Hook 2 fake target state
// ===========================================================================
struct FakeGame {
  std::int32_t speed = 1;
  std::int32_t update_count = 100;
  std::int64_t game_time = 20000;
  std::int32_t tick_count = 1000;  // GameTime.tickCount: +1 per pause step and per update
  int step_runs = 0;               // GameSim::Step bodies that ran
};

using RawGetSpeedFn = std::int32_t (*)(const void* cgt);
RawGetSpeedFn g_sim_get_speed_entry = nullptr;
std::vector<std::int64_t> g_step_live_counts;
std::atomic<int> g_world_stopped_events{0};
void on_world_stopped_cb() noexcept {
  g_world_stopped_events.fetch_add(1, std::memory_order_relaxed);
}

std::int32_t fake_get_speed(const void* cgt) noexcept {
  return static_cast<const FakeGame*>(cgt)->speed;
}
std::int32_t fake_get_update_count(const void* cgt) noexcept {
  return static_cast<const FakeGame*>(cgt)->update_count;
}
std::int64_t fake_get_game_time(const void* cgt) noexcept {
  return static_cast<const FakeGame*>(cgt)->game_time;
}
void fake_start_sim(void* /*game*/) noexcept {}
void fake_stop_sim(void* /*game*/) noexcept {}
void fake_sim_loop(void* /*game*/) noexcept {}
void fake_sim_step(void* sim, std::uint64_t /*frame_time_us*/) noexcept {
  auto* game = static_cast<FakeGame*>(sim);
  ++game->step_runs;
  // Calls the hooked CGameTime::GetSpeed entry with CGameTime* = game.
  const std::int32_t steps = g_sim_get_speed_entry(game);
  if (steps == 0) ++game->tick_count;  // the pause path
  for (std::int32_t i = 0; i < steps; ++i) {
    ++game->tick_count;
    ++game->update_count;
    game->game_time += 200;
    const auto live = sim_step_live_update_count();
    if (live) g_step_live_counts.push_back(*live);
  }
}

std::int32_t fake_get_tick_count(const void* cgt) noexcept {
  return static_cast<const FakeGame*>(cgt)->tick_count;
}
// CalcGuiFrameTime(bucket, sampleUs, forceFixed): the fixed frame time when forced [STAT].
std::uint32_t fake_calc_gui_frame_time(std::uint32_t /*bucket*/, std::uint32_t sample_us,
                                       bool force_fixed) noexcept {
  return force_fixed ? 200'000U : sample_us;
}

std::int32_t step_override_to_two(std::int32_t /*game_speed*/, const void* /*cgt*/) noexcept {
  return 2;
}

// ===========================================================================
// Hook 3 fake target state
// ===========================================================================
std::vector<std::int32_t> g_last_inserted;
void* fake_deque_insert(void* /*deque_this*/, void* sret_iter, std::size_t /*where_off*/,
                        std::int32_t* first, std::int32_t* last) noexcept {
  if (first != nullptr && last != nullptr && first < last) {
    g_last_inserted.assign(first, last);
  } else {
    g_last_inserted.clear();
  }
  return sret_iter;
}

// ===========================================================================
// Hook 4 fake target state
// ===========================================================================
std::atomic<bool> g_is_sim_thread{false};
std::atomic<std::int64_t> g_sim_counter{-1};
std::uint64_t g_real_xtime_ticks = 1'700'000'123ULL * 10'000'000ULL;
bool fake_is_sim_thread() noexcept { return g_is_sim_thread.load(std::memory_order_acquire); }
std::optional<std::int64_t> fake_read_counter() noexcept {
  const std::int64_t v = g_sim_counter.load(std::memory_order_acquire);
  return v >= 0 ? std::optional<std::int64_t>(v) : std::nullopt;
}
std::int64_t fake_xtime_get_ticks() noexcept {
  return static_cast<std::int64_t>(g_real_xtime_ticks);
}

struct FakeTm {
  int sec = 0;
  int min = 0;
  int hour = 0;
  int mday = 0;
  int mon = 0;
  int year = 0;
  int wday = 0;
  int yday = 0;
  int isdst = 0;
};
FakeTm g_local_tm{};
FakeTm g_gm_tm{};
FakeTm* fake_localtime64(const std::int64_t* /*t*/) noexcept {
  g_local_tm.year = 111;
  return &g_local_tm;
}
FakeTm* fake_gmtime64(const std::int64_t* /*t*/) noexcept {
  g_gm_tm.year = 222;
  return &g_gm_tm;
}
std::uint64_t fake_crt_stub() noexcept { return 0; }

}  // namespace

TEST_CASE("Hook 1 (det_script_pool): Option A overrides both hardware_concurrency checks to 1",
          "[determinism_hooks][det_script_pool]") {
  deactivate_script_pool_hook();
  const ScopeGuard cleanup(&deactivate_script_pool_hook);

  PeBuilder pe("_Thrd_hardware_concurrency");
  constexpr std::uint32_t kStrPool = kRdata + 0x800;
  constexpr std::uint32_t kStrCtor = kRdata + 0x830;
  constexpr std::uint32_t kCallerA = kText + 0x0100;
  constexpr std::uint32_t kCallerB = kText + 0x0140;
  constexpr std::uint32_t kPoolFn = kText + 0x0200;
  constexpr std::uint32_t kTpCtor = kText + 0x0380;
  constexpr std::uint32_t kHwcThunk = kText + 0x0400;
  constexpr std::uint32_t kHwcWrap = kText + 0x0410;

  pe.text(kStrPool, "GameScriptSystem Pool");
  pe.text(kStrCtor, "ThreadPool::ThreadPool");

  pe.function(kCallerA, kCallerA + 0x30);
  pe.call(kCallerA + 4, kPoolFn);
  pe.function(kCallerB, kCallerB + 0x30);
  pe.call(kCallerB + 4, kPoolFn);

  pe.function(kTpCtor, kTpCtor + 0x30);
  pe.lea(kTpCtor, kStrCtor);
  pe.put8(kTpCtor + 7, 0xC3);  // ret

  pe.jmp_import(kHwcThunk, kIatSlot);
  pe.jmp(kHwcWrap, kHwcThunk);

  // Executable GetGameScriptSystemPool(uint32_t* out1 [RCX], uint32_t* out2 [RDX]):
  // Saves out1/out2 on stack, reads VMOVUPS string ref, calls fake_hwc twice with 16 NOPs
  // after each call (hook window), writes EAX to *out1 / *out2, calls tp_ctor, returns.
  pe.function(kPoolFn, kPoolFn + 0x100);
  std::uint32_t at = kPoolFn;
  // sub rsp, 0x28
  for (const std::uint32_t b : {0x48U, 0x83U, 0xECU, 0x28U}) pe.put8(at++, b);
  // mov [rsp+0x30], rcx ; mov [rsp+0x38], rdx
  for (const std::uint32_t b : {0x48U, 0x89U, 0x4CU, 0x24U, 0x30U}) pe.put8(at++, b);
  for (const std::uint32_t b : {0x48U, 0x89U, 0x54U, 0x24U, 0x38U}) pe.put8(at++, b);
  emit_vmovups(pe, at, kStrPool);
  at += 8;
  pe.call(at, kHwcWrap);
  at += 5;
  emit_nops(pe, at, 16);
  at += 16;
  // mov rcx, [rsp+0x30]; mov [rcx], eax
  for (const std::uint32_t b : {0x48U, 0x8BU, 0x4CU, 0x24U, 0x30U, 0x89U, 0x01U}) pe.put8(at++, b);
  pe.call(at, kHwcWrap);
  at += 5;
  emit_nops(pe, at, 16);
  at += 16;
  // mov rdx, [rsp+0x38]; mov [rdx], eax
  for (const std::uint32_t b : {0x48U, 0x8BU, 0x54U, 0x24U, 0x38U, 0x89U, 0x02U}) pe.put8(at++, b);
  pe.call(at, kTpCtor);
  at += 5;
  // add rsp, 0x28; ret
  for (const std::uint32_t b : {0x48U, 0x83U, 0xC4U, 0x28U, 0xC3U}) pe.put8(at++, b);

  auto image = alloc_exec(pe);
  const auto hwc_addr = reinterpret_cast<std::uint64_t>(&fake_hwc);
  std::memcpy(image.data() + kIatSlot, &hwc_addr, sizeof hwc_addr);

  using PoolFn = void (*)(std::uint32_t*, std::uint32_t*);
  const auto call_pool = reinterpret_cast<PoolFn>(image.data() + kPoolFn);

  g_fake_hwc_value = 16;
  std::uint32_t first = 0;
  std::uint32_t second = 0;
  call_pool(&first, &second);
  CHECK(first == 16);
  CHECK(second == 16);

  g_log.clear();
  const auto res = activate_script_pool_hook(image, record_log, kCallerA);
  REQUIRE(res.has_value());
  CHECK(script_pool_hook_active());

  first = 0;
  second = 0;
  call_pool(&first, &second);
  CHECK(first == 1);
  CHECK(second == 1);
  const ScriptPoolStats st = script_pool_stats();
  CHECK(st.branch_overrides == 1);
  CHECK(st.count_overrides == 1);

  deactivate_script_pool_hook();
  CHECK_FALSE(script_pool_hook_active());
  first = 0;
  second = 0;
  call_pool(&first, &second);
  CHECK(first == 16);
  CHECK(second == 16);

  free_exec(image);
}

TEST_CASE(
    "Hook 2 (det_sim_step): live per-step counter, TLS-gated GetSpeed, and Method A lifecycle",
    "[determinism_hooks][det_sim_step]") {
  deactivate_sim_step_hook();
  const ScopeGuard cleanup(&deactivate_sim_step_hook);
  g_world_stopped_events.store(0);
  g_step_live_counts.clear();

  PeBuilder pe("_Thrd_join");
  constexpr std::uint32_t s_loop = kRdata + 0x800;
  constexpr std::uint32_t s_sync = kRdata + 0x830;
  constexpr std::uint32_t s_step = kRdata + 0x850;
  constexpr std::uint32_t s_swap = kRdata + 0x870;
  constexpr std::uint32_t s_gt_changed = kRdata + 0x890;
  constexpr std::uint32_t s_gt_date = kRdata + 0x8C0;
  constexpr std::uint32_t s_animal_lambda = kRdata + 0x8E0;
  constexpr std::uint32_t s_loop_impl = kRdata + 0x930;
  constexpr std::uint32_t s_repl = kRdata + 0x960;
  constexpr std::uint32_t s_start = kRdata + 0x990;
  constexpr std::uint32_t s_dtor = kRdata + 0x9C0;
  constexpr std::uint32_t s_menu_stop = kRdata + 0x9E0;

  constexpr std::uint32_t fn_sim_loop = kText + 0x0100;
  constexpr std::uint32_t fn_sync = kText + 0x0200;
  constexpr std::uint32_t fn_sim_step = kText + 0x0300;
  constexpr std::uint32_t fn_cmd_swap = kText + 0x0400;
  constexpr std::uint32_t fn_assert = kText + 0x0440;
  constexpr std::uint32_t fn_get_speed = kText + 0x0480;
  constexpr std::uint32_t fn_speed_comp = kText + 0x04C0;
  constexpr std::uint32_t fn_gt_changed = kText + 0x0500;
  constexpr std::uint32_t fn_gt_date = kText + 0x0540;
  constexpr std::uint32_t fn_get_gt_comp = kText + 0x0580;
  constexpr std::uint32_t fn_animal_lambda = kText + 0x0600;
  constexpr std::uint32_t fn_animal_loop = kText + 0x0640;
  constexpr std::uint32_t fn_animal_update2 = kText + 0x0680;
  constexpr std::uint32_t fn_get_update_count = kText + 0x0700;
  constexpr std::uint32_t fn_get_game_time = kText + 0x0740;
  constexpr std::uint32_t fn_replicate = kText + 0x0800;
  constexpr std::uint32_t fn_start_sim = kText + 0x0880;
  constexpr std::uint32_t fn_cgame_dtor = kText + 0x0900;
  constexpr std::uint32_t fn_join_helper = kText + 0x0980;
  constexpr std::uint32_t fn_menu_stop = kText + 0x0A00;
  constexpr std::uint32_t fn_stop_sim = kText + 0x0A80;
  constexpr std::uint32_t fn_step_helper = kText + 0x0B00;
  constexpr std::uint32_t fn_tj_thunk = kText + 0x0B80;
  constexpr std::uint32_t fn_calc_gui = kText + 0x0C00;
  constexpr std::uint32_t fn_get_tick_count = kText + 0x0C80;

  pe.text(s_loop, "CGame::RunGameSimLoop");
  pe.text(s_sync, "CGame::Sync");
  pe.text(s_step, "GameSim::Step");
  pe.text(s_swap, "CommandList::Swap");
  pe.text(s_gt_changed, "CGameTime::GameTimeChanged");
  pe.text(s_gt_date, "CGameTime::GetDate");
  pe.text(s_animal_lambda, "ecs::AnimalMoveSystem::Update2::<lambda_2>::operator ()");
  pe.text(s_loop_impl, "ThreadPool::LoopImpl");
  pe.text(s_repl, "GameState::Replicate");
  pe.text(s_start, "CGame::StartGameSim");
  pe.text(s_dtor, "CGame::~CGame");
  pe.text(s_menu_stop, "UI::CMenuUI::StopGame");

  // Hooked/called functions: 16 NOPs + abs jmp to C++ handler, followed by static resolver anchors.
  pe.function(fn_sim_loop, fn_sim_loop + 0x80);
  emit_nops(pe, fn_sim_loop, 16);
  emit_abs_jmp(pe, fn_sim_loop + 16, reinterpret_cast<std::uint64_t>(&fake_sim_loop));
  pe.lea(fn_sim_loop + 0x20, s_loop);
  pe.call(fn_sim_loop + 0x30, fn_sim_step);
  pe.call(fn_sim_loop + 0x40, fn_sim_step);
  pe.call(fn_sim_loop + 0x50, fn_get_game_time);
  pe.call(fn_sim_loop + 0x60, fn_replicate);

  pe.function(fn_sync, fn_sync + 0x60);
  pe.lea(fn_sync + 0x04, s_sync);
  pe.call(fn_sync + 0x10, fn_cmd_swap);
  pe.call(fn_sync + 0x20, fn_get_speed);

  pe.function(fn_sim_step, fn_sim_step + 0x80);
  emit_nops(pe, fn_sim_step, 16);
  emit_abs_jmp(pe, fn_sim_step + 16, reinterpret_cast<std::uint64_t>(&fake_sim_step));
  pe.call(fn_sim_step + 0x24, fn_get_speed);
  pe.call(fn_sim_step + 0x30, fn_step_helper);
  pe.lea(fn_sim_step + 0x40, s_step);
  pe.call(fn_sim_step + 0x4A, fn_assert);

  // Hook 2b targets (D-161); their resolution is tested in test_determinism_resolver.cpp.
  pe.function(fn_calc_gui, fn_calc_gui + 0x40);
  emit_nops(pe, fn_calc_gui, 16);
  emit_abs_jmp(pe, fn_calc_gui + 16,
               reinterpret_cast<std::uint64_t>(&fake_calc_gui_frame_time));
  pe.function(fn_get_tick_count, fn_get_tick_count + 0x40);
  emit_nops(pe, fn_get_tick_count, 16);
  emit_abs_jmp(pe, fn_get_tick_count + 16,
               reinterpret_cast<std::uint64_t>(&fake_get_tick_count));

  // Callable for the tick-step hook (D-161): 16 NOPs and a ret before the resolver anchor.
  pe.function(fn_cmd_swap, fn_cmd_swap + 0x30);
  emit_nops(pe, fn_cmd_swap, 16);
  pe.put8(fn_cmd_swap + 16, 0xC3);
  pe.lea(fn_cmd_swap + 0x20, s_swap);
  pe.function(fn_assert, fn_assert + 0x20);
  pe.function(fn_step_helper, fn_step_helper + 0x20);

  pe.function(fn_get_speed, fn_get_speed + 0x40);
  emit_nops(pe, fn_get_speed, 16);
  emit_abs_jmp(pe, fn_get_speed + 16, reinterpret_cast<std::uint64_t>(&fake_get_speed));
  pe.call(fn_get_speed + 0x24, fn_speed_comp);
  pe.function(fn_speed_comp, fn_speed_comp + 0x20);

  pe.function(fn_gt_changed, fn_gt_changed + 0x30);
  pe.call(fn_gt_changed + 0x04, fn_get_gt_comp);
  pe.lea(fn_gt_changed + 0x10, s_gt_changed);
  pe.function(fn_gt_date, fn_gt_date + 0x30);
  pe.call(fn_gt_date + 0x04, fn_get_gt_comp);
  pe.lea(fn_gt_date + 0x10, s_gt_date);
  pe.function(fn_get_gt_comp, fn_get_gt_comp + 0x20);

  pe.function(fn_animal_lambda, fn_animal_lambda + 0x30);
  pe.lea(fn_animal_lambda + 0x04, s_animal_lambda);
  pe.function(fn_animal_loop, fn_animal_loop + 0x30);
  pe.lea(fn_animal_loop + 0x04, s_loop_impl);
  pe.call(fn_animal_loop + 0x10, fn_animal_lambda);
  pe.function(fn_animal_update2, fn_animal_update2 + 0x40);
  pe.call(fn_animal_update2 + 0x04, fn_animal_loop);
  pe.call(fn_animal_update2 + 0x14, fn_get_update_count);

  pe.function(fn_get_update_count, fn_get_update_count + 0x40);
  emit_nops(pe, fn_get_update_count, 16);
  emit_abs_jmp(pe, fn_get_update_count + 16,
               reinterpret_cast<std::uint64_t>(&fake_get_update_count));
  pe.call(fn_get_update_count + 0x24, fn_get_gt_comp);

  pe.function(fn_get_game_time, fn_get_game_time + 0x40);
  emit_nops(pe, fn_get_game_time, 16);
  emit_abs_jmp(pe, fn_get_game_time + 16, reinterpret_cast<std::uint64_t>(&fake_get_game_time));
  pe.call(fn_get_game_time + 0x24, fn_get_gt_comp);

  pe.function(fn_replicate, fn_replicate + 0x30);
  pe.lea(fn_replicate + 0x04, s_repl);

  pe.function(fn_start_sim, fn_start_sim + 0x50);
  emit_nops(pe, fn_start_sim, 16);
  emit_abs_jmp(pe, fn_start_sim + 16, reinterpret_cast<std::uint64_t>(&fake_start_sim));
  pe.lea(fn_start_sim + 0x20, s_start);
  pe.call(fn_start_sim + 0x30, fn_replicate);

  pe.jmp_import(fn_tj_thunk, kIatSlot);
  pe.function(fn_join_helper, fn_join_helper + 0x30);
  pe.call(fn_join_helper + 0x08, fn_tj_thunk);
  pe.function(fn_cgame_dtor, fn_cgame_dtor + 0x40);
  pe.lea(fn_cgame_dtor + 0x04, s_dtor);
  pe.call(fn_cgame_dtor + 0x14, fn_join_helper);

  pe.function(fn_stop_sim, fn_stop_sim + 0x40);
  emit_nops(pe, fn_stop_sim, 16);
  emit_abs_jmp(pe, fn_stop_sim + 16, reinterpret_cast<std::uint64_t>(&fake_stop_sim));
  pe.call(fn_stop_sim + 0x24, fn_join_helper);

  pe.function(fn_menu_stop, fn_menu_stop + 0x40);
  pe.lea(fn_menu_stop + 0x04, s_menu_stop);
  pe.call(fn_menu_stop + 0x14, fn_stop_sim);

  auto image = alloc_exec(pe);
  g_log.clear();
  const auto res = activate_sim_step_hook(image, record_log);
  REQUIRE(res.has_value());
  set_sim_step_world_stopped_callback(&on_world_stopped_cb);

  using VoidPtrFn = void (*)(void*);
  using StepFn = void (*)(void*, std::uint64_t);
  const auto start_sim = reinterpret_cast<VoidPtrFn>(image.data() + res->start_sim_rva);
  const auto stop_sim = reinterpret_cast<VoidPtrFn>(image.data() + res->stop_sim_rva);
  const auto sim_loop = reinterpret_cast<VoidPtrFn>(image.data() + res->sim_loop_rva);
  const auto sim_step = reinterpret_cast<StepFn>(image.data() + res->sim_step_rva);
  g_sim_get_speed_entry = reinterpret_cast<RawGetSpeedFn>(image.data() + res->get_speed_rva);

  FakeGame world1;
  world1.speed = 4;
  world1.update_count = 100;
  start_sim(&world1);
  CHECK(sim_step_world_state().world_active);
  CHECK(sim_step_world_state().world_generation == 1);

  // 4x batch produces live per-step update counts 101..104 inside GameSim::Step.
  sim_step(&world1, 200'000);
  CHECK(g_step_live_counts == std::vector<std::int64_t>{101, 102, 103, 104});
  CHECK(sim_step_published_update_count() == 104);

  // Step override affects GameSim::Step only; external GetSpeed caller sees true speed 4.
  set_sim_step_override(&step_override_to_two);
  g_step_live_counts.clear();
  sim_step(&world1, 200'000);
  CHECK(g_step_live_counts == std::vector<std::int64_t>{105, 106});
  CHECK(g_sim_get_speed_entry(&world1) == 4);
  set_sim_step_override(nullptr);

  // Pause (0x) keeps GetSpeed working without advancing updateCount.
  world1.speed = 0;
  sim_step(&world1, 200'000);
  CHECK(sim_step_published_update_count() == 106);

  // RunGameSimLoop exit triggers idempotent world stop; subsequent StopGameSim does not
  // double-fire.
  sim_loop(&world1);
  stop_sim(&world1);
  CHECK(g_world_stopped_events.load() == 1);
  CHECK_FALSE(sim_step_world_state().world_active);
  CHECK(sim_step_world_state().world_stop_count == 1);
  CHECK_FALSE(sim_step_published_update_count().has_value());

  // Second world increments world_generation cleanly.
  FakeGame world2;
  world2.update_count = 50;
  start_sim(&world2);
  CHECK(sim_step_world_state().world_active);
  CHECK(sim_step_world_state().world_generation == 2);
  sim_step(&world2, 200'000);
  CHECK(sim_step_published_update_count() == 51);

  const SimStepStats st = sim_step_stats();
  CHECK(st.start_calls == 2);
  CHECK(st.stop_calls == 1);
  CHECK(st.step_calls == 4);
  CHECK(st.get_speed_sim_calls == 4);
  CHECK(st.get_speed_other_calls == 1);
  CHECK(st.read_failures == 0);

  // Hook 2b (D-161): the stepper decides each batch once a session engages it.
  const TickStepTargets tick_targets{.cmd_swap_rva = res->cmd_swap_rva,
                                     .calc_gui_frame_time_rva = fn_calc_gui,
                                     .get_tick_count_rva = fn_get_tick_count};
  REQUIRE(activate_tick_step_hook(image, record_log, tick_targets, 4).has_value());
  CHECK(tick_step_hook_active());
  auto* stepper = active_tick_stepper();
  REQUIRE(stepper != nullptr);
  using SwapFn = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t,
                                    std::uintptr_t);
  using TickCountFn = std::int32_t (*)(const void*);
  using GuiFrameFn = std::uint32_t (*)(std::uint32_t, std::uint32_t, bool);
  const auto cmd_swap = reinterpret_cast<SwapFn>(image.data() + res->cmd_swap_rva);
  const auto tick_count = reinterpret_cast<TickCountFn>(image.data() + fn_get_tick_count);
  const auto calc_gui = reinterpret_cast<GuiFrameFn>(image.data() + fn_calc_gui);

  // Not engaged: the game's own speed. The first batch of the world anchors tickCount
  // (T0 = 1001, U0 = 51), which from then on follows updateCount on every thread.
  world2.speed = 1;
  REQUIRE(world2.tick_count == 1001);
  sim_step(&world2, 200'000);
  CHECK(sim_step_published_update_count() == 52);
  CHECK(world2.tick_count == 1002);
  CHECK(tick_count(&world2) == 1002);
  CHECK(calc_gui(7, 123'456, false) == 123'456);  // not engaged: no pin

  stepper->engage();
  const int runs = world2.step_runs;
  sim_step(&world2, 200'000);  // engaged, no tick: GameSim::Step does not run at all
  CHECK(world2.step_runs == runs);
  CHECK(world2.tick_count == 1002);
  CHECK(tick_step_hook_stats().skipped_batches == 1);
  CHECK(calc_gui(7, 123'456, false) == 200'000);  // engaged: the fixed frame time
  CHECK(tick_step_hook_stats().gui_frame_pins == 1);

  // A paused tick: exactly one pause step, after the swap that carries its commands.
  REQUIRE(stepper->enqueue(1, 0).has_value());
  CHECK(stepper->release() == 1);
  sim_step(&world2, 200'000);
  CHECK(world2.step_runs == runs);
  static_cast<void>(cmd_swap(0, 0, 0, 0));
  CHECK(tick_step_hook_stats().swaps == 1);
  sim_step(&world2, 200'000);
  CHECK(world2.step_runs == runs + 1);
  CHECK(world2.tick_count == 1003);   // the game's own counter moved
  CHECK(tick_count(&world2) == 1002);  // what the game reads did not: no update happened
  CHECK(stepper->stats().idle_grants == 1);
  sim_step(&world2, 200'000);  // one pause step per tick, never more
  CHECK(world2.step_runs == runs + 1);

  REQUIRE(stepper->enqueue(2, 3).has_value());
  CHECK(stepper->release() == 1);
  static_cast<void>(cmd_swap(0, 0, 0, 0));
  sim_step(&world2, 200'000);  // the tick's three updates, at 1x
  CHECK(sim_step_published_update_count() == 55);
  CHECK(tick_count(&world2) == 1005);
  CHECK(stepper->all_granted());
  CHECK(stepper->stats().completed_steps == 3);
  CHECK(stepper->stats().short_batches == 0);
  CHECK(g_sim_get_speed_entry(&world2) == 1);  // other callers still see the game's speed

  // An Add on a thread other than Swap's is counted (Swap ran on this thread).
  tick_step_note_add_thread();
  CHECK(tick_step_hook_stats().adds_off_thread == 0);
  std::thread other([] { tick_step_note_add_thread(); });
  other.join();
  CHECK(tick_step_hook_stats().adds_off_thread == 1);

  // A new world (a resync's reload): the queue is dropped, the first batch runs the pause path
  // and anchors tickCount again, later batches without a tick do not run.
  sim_loop(&world2);
  FakeGame world3;
  world3.update_count = 10;
  world3.tick_count = 5000;
  start_sim(&world3);
  CHECK(stepper->engaged());
  CHECK(stepper->all_granted());
  sim_step(&world3, 200'000);
  CHECK(world3.step_runs == 1);
  CHECK(world3.tick_count == 5001);
  CHECK(tick_count(&world3) == 5000);
  CHECK(tick_step_hook_stats().first_batches == 1);
  sim_step(&world3, 200'000);
  CHECK(world3.step_runs == 1);

  deactivate_tick_step_hook();
  CHECK_FALSE(tick_step_hook_active());
  CHECK(active_tick_stepper() == nullptr);
  sim_step(&world3, 200'000);  // free again
  CHECK(world3.step_runs == 2);
  CHECK(sim_step_published_update_count() == 11);
  CHECK(tick_count(&world3) == world3.tick_count);  // the game's own counter again
  CHECK(calc_gui(7, 123'456, false) == 123'456);

  deactivate_sim_step_hook();
  g_sim_get_speed_entry = nullptr;
  free_exec(image);
}

TEST_CASE("Hook 2b (det_tick_step) refuses to activate without hook 2",
          "[determinism_hooks][det_tick_step]") {
  deactivate_tick_step_hook();
  deactivate_sim_step_hook();
  std::array<std::byte, 64> image{};
  const char* step = nullptr;
  const auto res = activate_tick_step_hook(
      image, record_log,
      TickStepTargets{.cmd_swap_rva = 0x10, .calc_gui_frame_time_rva = 0x20,
                      .get_tick_count_rva = 0x30},
      16, &step);
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error() == mf3::core::Errc::NotFound);
  CHECK_FALSE(tick_step_hook_active());
  CHECK(active_tick_stepper() == nullptr);
}

TEST_CASE("Hook 3 (det_free_id_sort): sorts EndModification bulk-insert range ascending and safely",
          "[determinism_hooks][det_free_id_sort]") {
  deactivate_free_id_sort_hook();
  const ScopeGuard cleanup(&deactivate_free_id_sort_hook);

  PeBuilder pe;
  constexpr std::uint32_t s_add = kRdata + 0x800;
  constexpr std::uint32_t s_rem = kRdata + 0x830;
  constexpr std::uint32_t s_end = kRdata + 0x860;
  constexpr std::uint32_t fn_add = kText + 0x0100;
  constexpr std::uint32_t fn_rem = kText + 0x0200;
  constexpr std::uint32_t fn_end = kText + 0x0300;
  constexpr std::uint32_t fn_insert = kText + 0x0400;

  pe.text(s_add, "ecs::Engine::AddEntity");
  pe.text(s_rem, "ecs::Engine::RemoveEntity");
  pe.text(s_end, "ecs::Engine::EndModification");
  pe.function(fn_add, fn_add + 0x30);
  pe.lea(fn_add + 0x04, s_add);
  pe.function(fn_rem, fn_rem + 0x30);
  pe.lea(fn_rem + 0x04, s_rem);
  pe.function(fn_end, fn_end + 0x30);
  pe.lea(fn_end + 0x04, s_end);
  pe.call(fn_end + 0x10, fn_insert);

  pe.function(fn_insert, fn_insert + 0x40);
  emit_nops(pe, fn_insert, 16);
  emit_abs_jmp(pe, fn_insert + 16, reinterpret_cast<std::uint64_t>(&fake_deque_insert));

  auto image = alloc_exec(pe);
  g_log.clear();
  const auto res = activate_free_id_sort_hook(image, record_log);
  REQUIRE(res.has_value());
  CHECK(free_id_sort_hook_active());

  using InsertFn = void* (*)(void*, void*, std::size_t, std::int32_t*, std::int32_t*);
  const auto insert_fn = reinterpret_cast<InsertFn>(image.data() + res->insert_rva);

  int sentinel_deque = 0;
  int sentinel_sret = 0;
  std::vector<std::int32_t> batch = {42, 7, 19, 3, 19, -1};
  g_last_inserted.clear();
  void* ret =
      insert_fn(&sentinel_deque, &sentinel_sret, 0, batch.data(), batch.data() + batch.size());
  CHECK(ret == &sentinel_sret);
  CHECK(g_last_inserted == std::vector<std::int32_t>{-1, 3, 7, 19, 19, 42});

  // 1-element batch does not count as sorted_batches.
  std::int32_t one = 99;
  static_cast<void>(insert_fn(&sentinel_deque, &sentinel_sret, 1, &one, &one + 1));
  static_cast<void>(insert_fn(&sentinel_deque, &sentinel_sret, 2, &one, &one));

  const FreeIdSortStats st = free_id_sort_stats();
  CHECK(st.insert_calls == 3);
  CHECK(st.sorted_batches == 1);
  CHECK(st.sorted_ids == 6);

  deactivate_free_id_sort_hook();
  free_exec(image);
}

TEST_CASE("Hook 4 (det_getlocaltime): overrides sim thread only and coexists with os_time",
          "[determinism_hooks][det_getlocaltime]") {
  deactivate_get_local_time_hook();
  deactivate_os_time();
  os_time_leave_callback();
  const ScopeGuard cleanup_glt(&deactivate_get_local_time_hook);
  const ScopeGuard cleanup_os(&deactivate_os_time);

  auto* memory = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  REQUIRE(memory != nullptr);

  PeBuilder pe;  // slot 0 = _time64
  const OsSlots os_slots = add_os_time(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
  const std::uint32_t xtime_slot = pe.import("_Xtime_get_ticks");

  // Fill os functions cleanly so activate_os_time can hook them in coexistence sub-test.
  const auto frame = [&](std::uint32_t entry, std::uint32_t site, std::uint32_t len, bool clrcx) {
    std::uint32_t at = entry;
    for (const std::uint32_t b : {0x48U, 0x83U, 0xECU, 0x28U}) pe.put8(at++, b);
    if (clrcx) {
      pe.put8(at++, 0x31U);
      pe.put8(at++, 0xC9U);
    }
    while (at < site) pe.put8(at++, 0x90U);
    at = site + len;
    for (const std::uint32_t b : {0x48U, 0x83U, 0xC4U, 0x28U, 0xC3U}) pe.put8(at++, b);
  };
  frame(kOsClock, kClockSite, 6, false);
  frame(kOsTime, kTimeInTimeSite, 6, true);
  frame(kOsTime + 0x1C, kMktimeSite, 6, false);
  frame(kOsDate, kTimeInDateSite, 6, true);
  frame(kOsDate + 0x1C, kStrftimeSite, 6, false);
  frame(kLocalTime, kLocalSite, 6, false);
  frame(kOsGetenv, kGetenvSite, 5, false);
  frame(kGetenvWrapper, kWrapperSite, 6, false);

  constexpr std::uint32_t s_setup = kRdata + 0x800;
  constexpr std::uint32_t s_glt = kRdata + 0x830;
  constexpr std::uint32_t s_next = kRdata + 0x850;
  constexpr std::uint32_t s_gc = kRdata + 0x870;
  constexpr std::uint32_t s_call = kRdata + 0x880;

  constexpr std::uint32_t fn_setup = kText + 0x0100;
  constexpr std::uint32_t fn_reg = kText + 0x0200;
  constexpr std::uint32_t fn_gc = kText + 0x02C0;
  constexpr std::uint32_t fn_closure = kText + 0x0300;
  constexpr std::uint32_t fn_impl = kText + 0x0400;
  constexpr std::uint32_t fn_xtime_thunk = kText + 0x0580;

  pe.text(s_setup, "SetupCoreInterface");
  pe.text(s_glt, "getLocalTime");
  pe.text(s_next, "formatTime");
  pe.text(s_gc, "__gc");
  pe.text(s_call, "__call");

  pe.function(fn_setup, fn_setup + 0x90);
  pe.lea(fn_setup + 0x04, s_setup);
  pe.lea(fn_setup + 0x14, s_glt);
  pe.call(fn_setup + 0x28, fn_reg);
  pe.lea(fn_setup + 0x40, s_next);

  pe.function(fn_reg, fn_reg + 0x60);
  pe.lea(fn_reg + 0x04, fn_gc);
  pe.lea(fn_reg + 0x10, s_gc);
  pe.lea(fn_reg + 0x20, fn_closure);
  pe.lea(fn_reg + 0x30, s_call);
  pe.function(fn_gc, fn_gc + 0x20);
  pe.function(fn_closure, fn_closure + 0x20);
  pe.jmp(fn_closure + 0x10, fn_impl);
  pe.jmp_import(fn_xtime_thunk, xtime_slot);

  // Executable getLocalTime_impl(): calls _Xtime_get_ticks(), 16 NOPs post-call hook window,
  // then divides RAX by 10,000,000 (signed) and returns.
  pe.function(fn_impl, fn_impl + 0x60);
  std::uint32_t at = fn_impl;
  for (const std::uint32_t b : {0x48U, 0x83U, 0xECU, 0x28U}) pe.put8(at++, b);  // sub rsp, 0x28
  pe.call(at, fn_xtime_thunk);
  at += 5;
  emit_nops(pe, at, 16);
  at += 16;
  // mov rcx, 10000000 (0x00989680); cqo; idiv rcx; add rsp, 0x28; ret
  for (const std::uint32_t b : {0x48U, 0xC7U, 0xC1U, 0x80U, 0x96U, 0x98U, 0x00U, 0x48U, 0x99U,
                                0x48U, 0xF7U, 0xF9U, 0x48U, 0x83U, 0xC4U, 0x28U, 0xC3U}) {
    pe.put8(at++, b);
  }

  std::ranges::copy(pe.bytes(), memory);
  const std::span<std::byte> image{memory, kImageSize};
  const auto bind = [&](std::uint32_t slot, auto* fn) {
    const auto addr = reinterpret_cast<std::uint64_t>(fn);
    std::memcpy(image.data() + slot, &addr, sizeof addr);
  };
  bind(os_slots.clock, &fake_crt_stub);
  bind(os_slots.time, &fake_crt_stub);
  bind(os_slots.mktime, &fake_crt_stub);
  bind(os_slots.strftime, &fake_crt_stub);
  bind(os_slots.localtime, &fake_localtime64);
  bind(os_slots.gmtime, &fake_gmtime64);
  bind(os_slots.getenv, &fake_crt_stub);
  bind(xtime_slot, &fake_xtime_get_ticks);

  const auto build = read_build_fingerprint(image);
  REQUIRE(build.has_value());

  using GetLocalTimeFn = std::int64_t (*)();
  using LocalTimeFn = FakeTm* (*)(const std::int64_t*);
  const auto glt_fn = reinterpret_cast<GetLocalTimeFn>(image.data() + fn_impl);
  const auto local_fn = reinterpret_cast<LocalTimeFn>(image.data() + kLocalTime);

  g_log.clear();
  const auto res = activate_get_local_time_hook(image, record_log, &fake_is_sim_thread,
                                                &fake_read_counter, /*with_localtime_utc=*/true);
  REQUIRE(res.has_value());
  CHECK(get_local_time_hook_active());

  const std::int64_t sample_time = 1'704'067'200;
  // Non-sim thread (GUI WallClock) keeps real ticks and _localtime64 untouched.
  g_is_sim_thread.store(false);
  g_sim_counter.store(500);
  CHECK(glt_fn() == 1'700'000'123);
  CHECK(local_fn(&sample_time)->year == 111);

  // Sim thread uses game_unix_time(counter) and _gmtime64 (UTC).
  g_is_sim_thread.store(true);
  CHECK(glt_fn() == game_unix_time(500));
  CHECK(local_fn(&sample_time)->year == 222);

  // Sim thread with unreadable counter passes through safely and counts no_counter.
  g_sim_counter.store(-1);
  CHECK(glt_fn() == 1'700'000'123);
  const GetLocalTimeStats st = get_local_time_stats();
  CHECK(st.applied == 1);
  CHECK(st.outside == 1);
  CHECK(st.no_counter == 1);

  // Clean coexistence with activate_os_time (reseed=1): no double-hooking on kLocal.
  g_sim_counter.store(500);
  REQUIRE(activate_os_time(image, record_log, *build).has_value());
  CHECK(glt_fn() == game_unix_time(500));
  CHECK(local_fn(&sample_time)->year == 222);

  // Deactivating det_getlocaltime leaves os_time intact cleanly, and vice versa.
  deactivate_get_local_time_hook();
  CHECK_FALSE(get_local_time_hook_active());
  g_is_sim_thread.store(false);
  const std::uint64_t kCallerReturn = 0x140001234;
  volatile std::uint64_t fake_frame = kCallerReturn;
  os_time_enter_callback(
      500, reinterpret_cast<std::uint64_t>(const_cast<const std::uint64_t*>(&fake_frame)),
      kCallerReturn);
  CHECK(local_fn(&sample_time)->year == 222);
  os_time_leave_callback();
  deactivate_os_time();
  CHECK(local_fn(&sample_time)->year == 111);

  free_exec(image);
}

TEST_CASE("Fail-closed Host/Join block refuses activate_sync and reports ERR:fail_closed",
          "[determinism_hooks][fail_closed]") {
  const BlockResetGuard block_reset;
  clear_host_join_block_for_test();
  record_host_join_block("det_sim_step", "GameSim::Step", mf3::core::Errc::NotFound);

  std::array<std::byte, 64> dummy{};
  g_log.clear();

  BridgeConfig cfg;
  cfg.sync = SyncMode::Host;
  REQUIRE_FALSE(activate_sync(dummy, record_log, cfg).has_value());
  REQUIRE_FALSE(g_log.empty());
  CHECK(g_log.back().find("Host/Join blocked (fail-closed)") != std::string::npos);

  cfg.sync = SyncMode::Join;
  g_log.clear();
  REQUIRE_FALSE(activate_sync(dummy, record_log, cfg).has_value());
  REQUIRE_FALSE(g_log.empty());
  CHECK(g_log.back().find("Host/Join blocked (fail-closed)") != std::string::npos);
}
