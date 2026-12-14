#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include "mf3/bridge/determinism.hpp"
#include "mf3/bridge/os_time.hpp"
#include "mf3/bridge/symbol_resolver.hpp"
#include "pe_builder.hpp"

namespace {

using namespace mf3::test;
using mf3::bridge::clear_host_join_block_for_test;
using mf3::bridge::describe_tick_count_probe;
using mf3::bridge::game_xtime_ticks;
using mf3::bridge::host_join_block_reason;
using mf3::bridge::kXtimeTicksPerSecond;
using mf3::bridge::record_host_join_block;
using mf3::bridge::resolve_free_id_sort_targets;
using mf3::bridge::resolve_get_local_time_targets;
using mf3::bridge::resolve_script_pool_targets;
using mf3::bridge::resolve_sim_step_targets;
using mf3::bridge::resolve_tick_step_targets;
using mf3::bridge::sort_free_id_range;
using mf3::bridge::TickCountProbe;
using mf3::core::Errc;

void vmovups_xmm0_rip(PeBuilder& pe, std::uint32_t at, std::uint32_t target) {
  // C5 F8 10 05 rel32 (8 bytes)
  pe.put8(at, 0xC5);
  pe.put8(at + 1, 0xF8);
  pe.put8(at + 2, 0x10);
  pe.put8(at + 3, 0x05);
  pe.put32(at + 4, target - (at + 8));
}

// ---------------------------------------------------------------------------
// Synthetic image for Hook 1 (resolve_script_pool_targets)
// ---------------------------------------------------------------------------
struct ScriptPoolLayout {
  PeBuilder pe{"_Thrd_hardware_concurrency"};
  std::uint32_t str_pool = kRdata + 0x800;
  std::uint32_t str_ctor = kRdata + 0x830;
  std::uint32_t caller_update = kText + 0x0100;
  std::uint32_t caller_other = kText + 0x0140;
  std::uint32_t pool_fn = kText + 0x0200;
  std::uint32_t tp_ctor = kText + 0x0300;
  std::uint32_t hwc_thunk = kText + 0x0400;    // FF 25 [slot]
  std::uint32_t hwc_wrapper = kText + 0x0410;  // E9 hwc_thunk (no .pdata)
  std::uint32_t hwc_call_1 = kText + 0x0220;
  std::uint32_t hwc_call_2 = kText + 0x0240;
  std::uint32_t tp_call = kText + 0x0260;

  explicit ScriptPoolLayout(bool use_simd) {
    pe.text(str_pool, "GameScriptSystem Pool");
    pe.text(str_ctor, "ThreadPool::ThreadPool");

    pe.function(caller_update, caller_update + 0x30);
    pe.call(caller_update + 4, pool_fn);
    pe.function(caller_other, caller_other + 0x30);
    pe.call(caller_other + 4, pool_fn);

    pe.function(pool_fn, pool_fn + 0x90);
    pe.function(tp_ctor, tp_ctor + 0x30);
    pe.lea(tp_ctor + 4, str_ctor);

    pe.jmp_import(hwc_thunk, kIatSlot);
    pe.jmp(hwc_wrapper, hwc_thunk);

    if (use_simd) {
      vmovups_xmm0_rip(pe, pool_fn + 0x04, str_pool);
    } else {
      pe.lea(pool_fn + 0x04, str_pool);
    }
    pe.call(hwc_call_1, hwc_wrapper);
    pe.call(hwc_call_2, hwc_wrapper);
    pe.call(tp_call, tp_ctor);
  }
};

// ---------------------------------------------------------------------------
// Synthetic image for Hook 2 (resolve_sim_step_targets)
// ---------------------------------------------------------------------------
struct SimStepLayout {
  PeBuilder pe{"_Thrd_join"};
  std::uint32_t tj_slot = kIatSlot;

  std::uint32_t s_loop = kRdata + 0x800;
  std::uint32_t s_sync = kRdata + 0x830;
  std::uint32_t s_step = kRdata + 0x850;
  std::uint32_t s_swap = kRdata + 0x870;
  std::uint32_t s_gt_changed = kRdata + 0x890;
  std::uint32_t s_gt_date = kRdata + 0x8C0;
  std::uint32_t s_animal_lambda = kRdata + 0x8E0;
  std::uint32_t s_loop_impl = kRdata + 0x930;
  std::uint32_t s_repl = kRdata + 0x960;
  std::uint32_t s_start = kRdata + 0x990;
  std::uint32_t s_dtor = kRdata + 0x9C0;
  std::uint32_t s_menu_stop = kRdata + 0x9E0;
  std::uint32_t s_calc_gui = kRdata + 0xA20;
  std::uint32_t s_land_vehicle = kRdata + 0xA60;
  std::uint32_t s_account = kRdata + 0xAA0;

  std::uint32_t fn_sim_loop = kText + 0x0100;
  std::uint32_t fn_sync = kText + 0x0200;
  std::uint32_t fn_sim_step = kText + 0x0300;
  std::uint32_t fn_cmd_swap = kText + 0x0400;
  std::uint32_t fn_assert = kText + 0x0440;
  std::uint32_t fn_get_speed = kText + 0x0480;
  std::uint32_t fn_speed_comp = kText + 0x04C0;
  std::uint32_t fn_gt_changed = kText + 0x0500;
  std::uint32_t fn_gt_date = kText + 0x0540;
  std::uint32_t fn_get_gt_comp = kText + 0x0580;
  std::uint32_t fn_animal_lambda = kText + 0x0600;
  std::uint32_t fn_animal_loop = kText + 0x0640;
  std::uint32_t fn_animal_update2 = kText + 0x0680;
  std::uint32_t fn_get_update_count = kText + 0x0700;
  std::uint32_t fn_get_game_time = kText + 0x0740;
  std::uint32_t fn_replicate = kText + 0x0800;
  std::uint32_t fn_start_sim = kText + 0x0880;
  std::uint32_t fn_cgame_dtor = kText + 0x0900;
  std::uint32_t fn_join_helper = kText + 0x0980;
  std::uint32_t fn_menu_stop = kText + 0x0A00;
  std::uint32_t fn_stop_sim = kText + 0x0A80;
  std::uint32_t fn_step_helper = kText + 0x0B00;
  std::uint32_t fn_tj_thunk = kText + 0x0B80;
  // Hook 2b (resolve_tick_step_targets, D-161).
  std::uint32_t fn_calc_gui = kText + 0x0C00;
  std::uint32_t fn_get_tick_count = kText + 0x0C40;
  std::uint32_t fn_land_vehicle = kText + 0x0C80;
  std::uint32_t fn_account = kText + 0x0CC0;

  std::uint32_t get_speed_call = fn_sim_step + 0x10;

  SimStepLayout() {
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

    pe.function(fn_sim_loop, fn_sim_loop + 0x80);
    pe.lea(fn_sim_loop + 0x04, s_loop);
    pe.call(fn_sim_loop + 0x10, fn_sim_step);
    pe.call(fn_sim_loop + 0x20, fn_sim_step);
    pe.call(fn_sim_loop + 0x30, fn_get_game_time);
    pe.call(fn_sim_loop + 0x40, fn_replicate);

    pe.function(fn_sync, fn_sync + 0x60);
    pe.lea(fn_sync + 0x04, s_sync);
    pe.call(fn_sync + 0x10, fn_cmd_swap);
    pe.call(fn_sync + 0x20, fn_get_speed);

    pe.function(fn_sim_step, fn_sim_step + 0x60);
    pe.call(get_speed_call, fn_get_speed);
    pe.call(fn_sim_step + 0x20, fn_step_helper);
    pe.lea(fn_sim_step + 0x30, s_step);
    pe.call(fn_sim_step + 0x3A, fn_assert);

    pe.function(fn_cmd_swap, fn_cmd_swap + 0x30);
    pe.lea(fn_cmd_swap + 0x04, s_swap);

    pe.function(fn_assert, fn_assert + 0x20);
    pe.function(fn_step_helper, fn_step_helper + 0x20);

    pe.function(fn_get_speed, fn_get_speed + 0x30);
    pe.call(fn_get_speed + 0x08, fn_speed_comp);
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

    pe.function(fn_get_update_count, fn_get_update_count + 0x30);
    pe.call(fn_get_update_count + 0x08, fn_get_gt_comp);

    pe.function(fn_get_game_time, fn_get_game_time + 0x30);
    pe.call(fn_get_game_time + 0x08, fn_get_gt_comp);

    pe.function(fn_replicate, fn_replicate + 0x30);
    pe.lea(fn_replicate + 0x04, s_repl);

    pe.function(fn_start_sim, fn_start_sim + 0x40);
    pe.lea(fn_start_sim + 0x04, s_start);
    pe.call(fn_start_sim + 0x14, fn_replicate);

    pe.jmp_import(fn_tj_thunk, tj_slot);

    pe.function(fn_join_helper, fn_join_helper + 0x30);
    pe.call(fn_join_helper + 0x08, fn_tj_thunk);

    pe.function(fn_cgame_dtor, fn_cgame_dtor + 0x40);
    pe.lea(fn_cgame_dtor + 0x04, s_dtor);
    pe.call(fn_cgame_dtor + 0x14, fn_join_helper);

    pe.function(fn_stop_sim, fn_stop_sim + 0x30);
    pe.call(fn_stop_sim + 0x08, fn_join_helper);

    pe.function(fn_menu_stop, fn_menu_stop + 0x40);
    pe.lea(fn_menu_stop + 0x04, s_menu_stop);
    pe.call(fn_menu_stop + 0x14, fn_stop_sim);

    // Hook 2b: CalcGuiFrameTime called from CGame::Sync; GetTickCount, the GameTime component
    // reader that both anchors call besides GetUpdateCount.
    pe.text(s_calc_gui, "`anonymous-namespace'::CalcGuiFrameTime");
    pe.text(s_land_vehicle, "ecs::LandVehicleMoveSystem::Update2");
    pe.text(s_account, "ecs::AccountSystem::Update2");
    pe.call(fn_sync + 0x40, fn_calc_gui);
    pe.function(fn_calc_gui, fn_calc_gui + 0x30);
    pe.lea(fn_calc_gui + 0x04, s_calc_gui);
    pe.function(fn_get_tick_count, fn_get_tick_count + 0x30);
    pe.call(fn_get_tick_count + 0x08, fn_get_gt_comp);
    pe.function(fn_land_vehicle, fn_land_vehicle + 0x40);
    pe.lea(fn_land_vehicle + 0x04, s_land_vehicle);
    pe.call(fn_land_vehicle + 0x10, fn_get_tick_count);
    pe.call(fn_land_vehicle + 0x20, fn_get_update_count);
    pe.function(fn_account, fn_account + 0x40);
    pe.lea(fn_account + 0x04, s_account);
    pe.call(fn_account + 0x10, fn_get_tick_count);
    pe.call(fn_account + 0x20, fn_get_game_time);
  }
};

// ---------------------------------------------------------------------------
// Synthetic image for Hook 3 (resolve_free_id_sort_targets)
// ---------------------------------------------------------------------------
struct FreeIdLayout {
  PeBuilder pe;
  std::uint32_t s_add = kRdata + 0x800;
  std::uint32_t s_rem = kRdata + 0x830;
  std::uint32_t s_end = kRdata + 0x860;
  std::uint32_t fn_add = kText + 0x0100;
  std::uint32_t fn_rem = kText + 0x0200;
  std::uint32_t fn_end = kText + 0x0300;
  std::uint32_t fn_insert = kText + 0x0400;
  std::uint32_t fn_shared_helper = kText + 0x0500;
  std::uint32_t insert_call = fn_end + 0x10;

  FreeIdLayout() {
    pe.text(s_add, "ecs::Engine::AddEntity");
    pe.text(s_rem, "ecs::Engine::RemoveEntity");
    pe.text(s_end, "ecs::Engine::EndModification");

    pe.function(fn_add, fn_add + 0x30);
    pe.lea(fn_add + 0x04, s_add);
    pe.call(fn_add + 0x10, fn_shared_helper);

    pe.function(fn_rem, fn_rem + 0x30);
    pe.lea(fn_rem + 0x04, s_rem);

    pe.function(fn_end, fn_end + 0x40);
    pe.lea(fn_end + 0x04, s_end);
    pe.call(insert_call, fn_insert);
    pe.call(fn_end + 0x20, fn_shared_helper);

    pe.function(fn_insert, fn_insert + 0x40);
    pe.function(fn_shared_helper, fn_shared_helper + 0x20);
  }
};

// ---------------------------------------------------------------------------
// Synthetic image for Hook 4 (resolve_get_local_time_targets)
// ---------------------------------------------------------------------------
struct GetLocalTimeLayout {
  PeBuilder pe{"_Xtime_get_ticks"};
  std::uint32_t xtime_slot = kIatSlot;

  std::uint32_t s_setup = kRdata + 0x800;
  std::uint32_t s_glt = kRdata + 0x830;
  std::uint32_t s_next_api = kRdata + 0x850;
  std::uint32_t s_gc = kRdata + 0x870;
  std::uint32_t s_call = kRdata + 0x880;

  std::uint32_t fn_setup = kText + 0x0100;
  std::uint32_t fn_reg = kText + 0x0200;
  std::uint32_t fn_gc = kText + 0x02C0;
  std::uint32_t fn_closure = kText + 0x0300;
  std::uint32_t fn_impl = kText + 0x0400;
  std::uint32_t fn_str_helper = kText + 0x0500;
  std::uint32_t fn_xtime_thunk = kText + 0x0580;

  std::uint32_t xtime_call = fn_impl + 0x10;
  std::uint32_t post_call = fn_impl + 0x15;

  GetLocalTimeLayout() {
    pe.text(s_setup, "SetupCoreInterface");
    pe.text(s_glt, "getLocalTime");
    pe.text(s_next_api, "formatTime");
    pe.text(s_gc, "__gc");
    pe.text(s_call, "__call");

    pe.function(fn_setup, fn_setup + 0x90);
    pe.lea(fn_setup + 0x04, s_setup);
    pe.lea(fn_setup + 0x14, s_glt);
    pe.call(fn_setup + 0x20, fn_str_helper);
    pe.call(fn_setup + 0x28, fn_reg);
    pe.lea(fn_setup + 0x40, s_next_api);

    pe.function(fn_reg, fn_reg + 0x60);
    pe.lea(fn_reg + 0x04, fn_gc);
    pe.lea(fn_reg + 0x10, s_gc);
    pe.lea(fn_reg + 0x20, fn_closure);
    pe.lea(fn_reg + 0x30, s_call);

    pe.function(fn_gc, fn_gc + 0x20);
    pe.function(fn_str_helper, fn_str_helper + 0x20);

    pe.function(fn_closure, fn_closure + 0x20);
    pe.jmp(fn_closure + 0x10, fn_impl);

    pe.jmp_import(fn_xtime_thunk, xtime_slot);

    pe.function(fn_impl, fn_impl + 0x40);
    pe.call(xtime_call, fn_xtime_thunk);
  }
};

}  // namespace

TEST_CASE("resolve_script_pool_targets handles VMOVUPS, LEA, and enforces uniqueness",
          "[resolver][det_script_pool]") {
  for (const bool use_simd : {true, false}) {
    ScriptPoolLayout img(use_simd);
    const char* step = nullptr;
    const auto res = resolve_script_pool_targets(img.pe.bytes(), img.caller_update, &step);
    REQUIRE(res.has_value());
    CHECK(res->pool_fn_rva == img.pool_fn);
    CHECK(res->tp_ctor_rva == img.tp_ctor);
    CHECK(res->hwc_call_1_rva == img.hwc_call_1);
    CHECK(res->hwc_post_1_rva == img.hwc_call_1 + 5);
    CHECK(res->hwc_call_2_rva == img.hwc_call_2);
    CHECK(res->hwc_post_2_rva == img.hwc_call_2 + 5);
  }

  // Wrong expected caller -> NotFound.
  {
    ScriptPoolLayout img(true);
    const auto res = resolve_script_pool_targets(img.pe.bytes(), img.pool_fn);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // Only 1 caller instead of 2 -> NotFound.
  {
    ScriptPoolLayout img(true);
    img.pe.put8(img.caller_other + 4, 0x90);
    const auto res = resolve_script_pool_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // 3rd caller -> Ambiguous.
  {
    ScriptPoolLayout img(true);
    const std::uint32_t third = kText + 0x0500;
    img.pe.function(third, third + 0x20);
    img.pe.call(third + 4, img.pool_fn);
    const auto res = resolve_script_pool_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }

  // Duplicate "GameScriptSystem Pool" string -> Ambiguous.
  {
    ScriptPoolLayout img(true);
    img.pe.text(kRdata + 0x900, "GameScriptSystem Pool");
    const auto res = resolve_script_pool_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }

  // Extra 3rd _Thrd_hardware_concurrency call -> Ambiguous.
  {
    ScriptPoolLayout img(true);
    img.pe.call(img.hwc_call_2 + 0x10, img.hwc_wrapper);
    const auto res = resolve_script_pool_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }
}

TEST_CASE("resolve_sim_step_targets resolves all targets and fails closed on ambiguity",
          "[resolver][det_sim_step]") {
  {
    SimStepLayout img;
    const char* step = nullptr;
    const auto res = resolve_sim_step_targets(img.pe.bytes(), &step);
    REQUIRE(res.has_value());
    CHECK(res->sim_loop_rva == img.fn_sim_loop);
    CHECK(res->sync_rva == img.fn_sync);
    CHECK(res->sim_step_rva == img.fn_sim_step);
    CHECK(res->get_speed_rva == img.fn_get_speed);
    CHECK(res->get_speed_call_rva == img.get_speed_call);
    CHECK(res->get_update_count_rva == img.fn_get_update_count);
    CHECK(res->get_game_time_rva == img.fn_get_game_time);
    CHECK(res->replicate_rva == img.fn_replicate);
    CHECK(res->start_sim_rva == img.fn_start_sim);
    CHECK(res->stop_sim_rva == img.fn_stop_sim);
    CHECK(res->cmd_swap_rva == img.fn_cmd_swap);
  }

  // Missing GameSim::Step string -> NotFound.
  {
    SimStepLayout img;
    img.pe.text(img.s_step, "ReplacedStr  ");
    const char* step = nullptr;
    const auto res = resolve_sim_step_targets(img.pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // Second shared callee between GameSim::Step and Sync -> Ambiguous.
  {
    SimStepLayout img;
    img.pe.call(img.fn_sync + 0x30, img.fn_step_helper);
    const char* step = nullptr;
    const auto res = resolve_sim_step_targets(img.pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }

  // Second caller of CGame::StopGameSim -> Ambiguous.
  {
    SimStepLayout img;
    img.pe.call(img.fn_cgame_dtor + 0x24, img.fn_stop_sim);
    const char* step = nullptr;
    const auto res = resolve_sim_step_targets(img.pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }
}

TEST_CASE("resolve_tick_step_targets resolves Swap, CalcGuiFrameTime and GetTickCount",
          "[resolver][det_tick_step]") {
  {
    SimStepLayout img;
    const char* step = nullptr;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step);
    REQUIRE(res.has_value());
    CHECK(res->cmd_swap_rva == img.fn_cmd_swap);
    CHECK(res->calc_gui_frame_time_rva == img.fn_calc_gui);
    CHECK(res->get_tick_count_rva == img.fn_get_tick_count);
  }

  // One anchor missing from the build: the other one alone decides.
  {
    SimStepLayout img;
    img.pe.text(img.s_account, "ecs::AccountSystem::UpdateX");
    const char* step = nullptr;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step);
    REQUIRE(res.has_value());
    CHECK(res->get_tick_count_rva == img.fn_get_tick_count);
  }

  // No anchor at all -> NotFound (fail closed, no guess).
  {
    SimStepLayout img;
    img.pe.text(img.s_account, "ecs::AccountSystem::UpdateX");
    img.pe.text(img.s_land_vehicle, "ecs::LandVehicleMoveSystem::UpdateX");
    const char* step = nullptr;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // A second plain accessor of the component common to both anchors -> Ambiguous, and the
  // probe names both candidates for the log.
  {
    SimStepLayout img;
    constexpr std::uint32_t fn_other = kText + 0x0D00;
    img.pe.function(fn_other, fn_other + 0x30);
    img.pe.call(fn_other + 0x08, img.fn_get_gt_comp);
    img.pe.call(img.fn_land_vehicle + 0x30, fn_other);
    img.pe.call(img.fn_account + 0x30, fn_other);
    const char* step = nullptr;
    TickCountProbe probe;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step, &probe);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
    CHECK(std::string_view(step) == "CGameTime::GetTickCount");
    CHECK(probe.anchor_rvas == std::array<std::uint32_t, 2>{img.fn_land_vehicle, img.fn_account});
    CHECK(probe.shared == std::vector<std::uint32_t>{img.fn_get_tick_count, fn_other});
    CHECK(probe.accessors == std::vector<std::uint32_t>{img.fn_get_tick_count, fn_other});
    CHECK(describe_tick_count_probe(probe) ==
          "anchors=0x1c80,0x1cc0 shared=[0x1c40,0x1d00] accessors=[0x1c40,0x1d00]");
  }

  // Shared readers that call more than the component getter (a date helper that also reads
  // GameSpeed, a reader with a helper call) are not plain accessors and drop out.
  {
    SimStepLayout img;
    constexpr std::uint32_t fn_date_like = kText + 0x0D00;
    constexpr std::uint32_t fn_with_helper = kText + 0x0D40;
    img.pe.function(fn_date_like, fn_date_like + 0x30);
    img.pe.call(fn_date_like + 0x08, img.fn_get_gt_comp);
    img.pe.call(fn_date_like + 0x10, img.fn_speed_comp);
    img.pe.function(fn_with_helper, fn_with_helper + 0x30);
    img.pe.call(fn_with_helper + 0x08, img.fn_get_gt_comp);
    img.pe.call(fn_with_helper + 0x10, img.fn_step_helper);
    for (const std::uint32_t anchor : {img.fn_land_vehicle, img.fn_account}) {
      img.pe.call(anchor + 0x28, fn_date_like);
      img.pe.call(anchor + 0x30, fn_with_helper);
    }
    const char* step = nullptr;
    TickCountProbe probe;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step, &probe);
    REQUIRE(res.has_value());
    CHECK(res->get_tick_count_rva == img.fn_get_tick_count);
    CHECK(probe.shared ==
          std::vector<std::uint32_t>{img.fn_get_tick_count, fn_date_like, fn_with_helper});
    CHECK(probe.accessors == std::vector<std::uint32_t>{img.fn_get_tick_count});
  }

  // GetTickCount itself calling more than the getter -> no plain accessor left, NotFound.
  {
    SimStepLayout img;
    img.pe.call(img.fn_get_tick_count + 0x10, img.fn_step_helper);
    const char* step = nullptr;
    TickCountProbe probe;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step, &probe);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
    CHECK(probe.shared == std::vector<std::uint32_t>{img.fn_get_tick_count});
    CHECK(probe.accessors.empty());
  }

  // An absent anchor is reported as such.
  {
    SimStepLayout img;
    img.pe.text(img.s_account, "ecs::AccountSystem::UpdateX");
    TickCountProbe probe;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), nullptr, &probe);
    REQUIRE(res.has_value());
    CHECK(describe_tick_count_probe(probe) ==
          "anchors=0x1c80,absent shared=[0x1c40] accessors=[0x1c40]");
  }

  // CalcGuiFrameTime not called from CGame::Sync -> NotFound.
  {
    SimStepLayout img;
    img.pe.call(img.fn_sync + 0x40, img.fn_assert);
    const char* step = nullptr;
    const auto res = resolve_tick_step_targets(img.pe.bytes(), &step);
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }
}

TEST_CASE("resolve_free_id_sort_targets finds unique single-caller bulk insert helper",
          "[resolver][det_free_id_sort]") {
  {
    FreeIdLayout img;
    const char* step = nullptr;
    const auto res = resolve_free_id_sort_targets(img.pe.bytes(), &step);
    REQUIRE(res.has_value());
    CHECK(res->add_entity_rva == img.fn_add);
    CHECK(res->remove_entity_rva == img.fn_rem);
    CHECK(res->end_modification_rva == img.fn_end);
    CHECK(res->insert_rva == img.fn_insert);
    CHECK(res->insert_call_rva == img.insert_call);
  }

  // Second caller on insert -> NotFound (zero unique-caller callees left).
  {
    FreeIdLayout img;
    img.pe.call(img.fn_rem + 0x10, img.fn_insert);
    const auto res = resolve_free_id_sort_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // Two distinct single-caller callees -> Ambiguous.
  {
    FreeIdLayout img;
    const std::uint32_t second = kText + 0x0600;
    img.pe.function(second, second + 0x20);
    img.pe.call(img.fn_end + 0x28, second);
    const auto res = resolve_free_id_sort_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }

  // Missing EndModification -> NotFound.
  {
    FreeIdLayout img;
    img.pe.text(img.s_end, "ecs::Engine::OtherMod      ");
    const auto res = resolve_free_id_sort_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }
}

TEST_CASE("resolve_get_local_time_targets traces SetupCoreInterface to post-call window",
          "[resolver][det_getlocaltime]") {
  {
    GetLocalTimeLayout img;
    const char* step = nullptr;
    const auto res = resolve_get_local_time_targets(img.pe.bytes(), &step);
    REQUIRE(res.has_value());
    CHECK(res->setup_core_rva == img.fn_setup);
    CHECK(res->reg_rva == img.fn_reg);
    CHECK(res->closure_rva == img.fn_closure);
    CHECK(res->impl_rva == img.fn_impl);
    CHECK(res->xtime_call_rva == img.xtime_call);
    CHECK(res->post_call_rva == img.post_call);
  }

  // Missing getLocalTime string -> NotFound.
  {
    GetLocalTimeLayout img;
    img.pe.text(img.s_glt, "otherTimeFn ");
    const auto res = resolve_get_local_time_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // Insufficient post-call room (< 16 bytes remaining in impl_rva) -> NotFound.
  {
    GetLocalTimeLayout img;
    // Shrink fn_impl end in .pdata directly: third .pdata entry? Better: move xtime_call near end.
    GetLocalTimeLayout tight;
    tight.pe.put8(tight.xtime_call, 0x90);
    const std::uint32_t late_call = tight.fn_impl + 0x35;  // fn_impl ends at +0x40 -> 6 bytes left
    tight.pe.call(late_call, tight.fn_xtime_thunk);
    const auto res = resolve_get_local_time_targets(tight.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::NotFound);
  }

  // Extra caller of fn_impl -> Ambiguous.
  {
    GetLocalTimeLayout img;
    img.pe.call(img.fn_str_helper + 4, img.fn_impl);
    const auto res = resolve_get_local_time_targets(img.pe.bytes());
    REQUIRE_FALSE(res.has_value());
    CHECK(res.error() == Errc::Ambiguous);
  }
}

TEST_CASE("determinism utilities: fail-closed block registry, range sort, and xtime ticks",
          "[determinism]") {
  clear_host_join_block_for_test();
  CHECK_FALSE(host_join_block_reason().has_value());

  record_host_join_block("det_sim_step", "GameSim::Step", Errc::NotFound);
  REQUIRE(host_join_block_reason().has_value());
  CHECK(*host_join_block_reason() == "det_sim_step: GameSim::Step (not found)");

  // Both failures accumulate cleanly.
  record_host_join_block("det_getlocaltime", "SetupCoreInterface", Errc::Ambiguous);
  CHECK(
      *host_join_block_reason() ==
      "det_sim_step: GameSim::Step (not found); det_getlocaltime: SetupCoreInterface (ambiguous)");

  clear_host_join_block_for_test();
  CHECK_FALSE(host_join_block_reason().has_value());

  // Range sort edge cases.
  CHECK(sort_free_id_range(nullptr, nullptr) == 0U);
  std::int32_t single = 42;
  CHECK(sort_free_id_range(&single, &single) == 0U);
  CHECK(sort_free_id_range(&single, &single + 1) == 0U);
  CHECK(sort_free_id_range(&single + 1, &single) == 0U);

  std::array<std::int32_t, 6> unsorted = {42, -5, 19, 3, 19, 0};
  CHECK(sort_free_id_range(unsorted.data(), unsorted.data() + unsorted.size()) == 6U);
  CHECK(unsorted == std::array<std::int32_t, 6>{-5, 0, 3, 19, 19, 42});

  // game_xtime_ticks matches game_unix_time * 10^7.
  CHECK(game_xtime_ticks(0) ==
        static_cast<std::uint64_t>(mf3::bridge::game_unix_time(0)) * kXtimeTicksPerSecond);
  CHECK(game_xtime_ticks(10) ==
        static_cast<std::uint64_t>(mf3::bridge::game_unix_time(10)) * kXtimeTicksPerSecond);
}

TEST_CASE("synthetic_tick_count follows the world's updates from the anchor",
          "[determinism][det_tick_step]") {
  using mf3::bridge::synthetic_tick_count;
  CHECK(synthetic_tick_count(1001, 51, 51) == 1001);
  CHECK(synthetic_tick_count(1001, 51, 55) == 1005);
  CHECK(synthetic_tick_count(1001, 51, 40) == 990);  // a counter behind the anchor
  CHECK(synthetic_tick_count(5, 100, 10) == 0);      // clamped at zero
  CHECK(synthetic_tick_count(2'147'483'600, 0, 1000) == 2'147'483'647);  // clamped at INT32_MAX
}
