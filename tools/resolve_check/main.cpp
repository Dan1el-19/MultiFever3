// Developer tool: runs the resolvers on a game executable without starting it.
// Usage: mf3_resolve_check <path to TransportFever3.exe>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <vector>

#include "mf3/bridge/symbol_resolver.hpp"

namespace {

struct MappedFile {
  std::vector<std::byte> image;  // offset == RVA
  std::uint64_t base = 0;        // preferred base: nothing is relocated
};

template <class T>
T load(const std::vector<char>& file, std::size_t at) {
  T value{};
  if (at <= file.size() && file.size() - at >= sizeof value) {
    std::memcpy(&value, file.data() + at, sizeof value);
  }
  return value;
}

// Lays the sections of a PE32+ file out like the loader does, without
// relocating or executing anything.
std::optional<MappedFile> map_file(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  const std::vector<char> file{std::istreambuf_iterator<char>(stream), {}};
  const std::size_t pe = load<std::uint32_t>(file, 0x3C);
  const std::size_t optional = pe + 24;
  if (load<std::uint16_t>(file, 0) != 0x5A4D || load<std::uint16_t>(file, optional) != 0x20B) {
    return std::nullopt;
  }
  MappedFile mapped;
  mapped.base = load<std::uint64_t>(file, optional + 24);
  mapped.image.resize(load<std::uint32_t>(file, optional + 56));
  const auto copy = [&](std::size_t to, std::size_t from, std::size_t size) {
    if (from >= file.size() || to >= mapped.image.size()) return;
    size = std::min({size, file.size() - from, mapped.image.size() - to});
    std::memcpy(mapped.image.data() + to, file.data() + from, size);
  };
  copy(0, 0, load<std::uint32_t>(file, optional + 60));
  const std::size_t sections = optional + load<std::uint16_t>(file, pe + 20);
  for (std::uint16_t i = 0; i < load<std::uint16_t>(file, pe + 6); ++i) {
    const std::size_t header = sections + 40ULL * i;
    copy(load<std::uint32_t>(file, header + 12), load<std::uint32_t>(file, header + 20),
         std::min(load<std::uint32_t>(file, header + 8), load<std::uint32_t>(file, header + 16)));
  }
  return mapped;
}

long long elapsed_ms(std::chrono::steady_clock::time_point since) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                               since)
      .count();
}

void print_error(const char* target, mf3::core::Errc error, long long ms) {
  const auto reason = mf3::core::to_string(error);
  std::printf("%s: %.*s (%lld ms)\n", target, static_cast<int>(reason.size()), reason.data(), ms);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) {
    std::puts("usage: mf3_resolve_check <exe>");
    return 2;
  }
  const auto mapped = map_file(argv[1]);
  if (!mapped) {
    std::puts("not a readable PE32+ file");
    return 2;
  }
  int status = 0;

  auto begin = std::chrono::steady_clock::now();
  const auto seed = mf3::bridge::resolve_makeseed(mapped->image);
  if (seed) {
    std::printf("makeseed rva=0x%x lua_newstate rva=0x%x (%lld ms)\n", seed->makeseed_rva,
                seed->lua_newstate_rva, elapsed_ms(begin));
  } else {
    print_error("makeseed", seed.error(), elapsed_ms(begin));
    status = 1;
  }

  begin = std::chrono::steady_clock::now();
  const char* step = "";
  const auto add = mf3::bridge::resolve_command_list_add(mapped->image, mapped->base, &step);
  if (add) {
    std::printf("CommandList::Add rva=0x%x lambda rva=0x%x callers=%u (%lld ms)\n", add->add_rva,
                add->lambda_rva, add->callers, elapsed_ms(begin));
  } else {
    std::printf("CommandList::Add failed at: %s\n", step);
    print_error("CommandList::Add", add.error(), elapsed_ms(begin));
    status = 1;
  }
  if (add) {
    begin = std::chrono::steady_clock::now();
    const auto autosave = mf3::bridge::resolve_game_autosave_targets(mapped->image, mapped->base,
                                                                     add->add_rva, &step);
    if (autosave) {
      std::printf(
          "UI::CGameUI::AutoSave rva=0x%x lambda rva=0x%x vtable rva=0x%x AutoSave2 rva=0x%x "
          "call site rva=0x%x (%lld ms)\n",
          autosave->auto_save_rva, autosave->lambda_rva, autosave->vtable_rva,
          autosave->auto_save2_rva, autosave->call_site_rva, elapsed_ms(begin));
    } else {
      std::printf("UI::CGameUI::AutoSave failed at: %s\n", step);
      print_error("UI::CGameUI::AutoSave", autosave.error(), elapsed_ms(begin));
      status = 1;
    }
  }
  begin = std::chrono::steady_clock::now();
  const auto scripts = mf3::bridge::resolve_script_targets(mapped->image, &step);
  if (scripts) {
    std::printf(
        "scripts: Update rva=0x%x script update rva=0x%x random install rva=0x%x (%lld ms)\n",
        scripts->update_rva, scripts->script_update_rva, scripts->random_install_rva,
        elapsed_ms(begin));
  } else {
    std::printf("scripts failed at: %s\n", step);
    print_error("scripts", scripts.error(), elapsed_ms(begin));
    status = 1;
  }
  begin = std::chrono::steady_clock::now();
  const auto game_time = mf3::bridge::resolve_game_time_targets(mapped->image, &step);
  if (game_time) {
    std::printf("game time: GameTimeChanged rva=0x%x component getter rva=0x%x (%lld ms)\n",
                game_time->changed_rva, game_time->getter_rva, elapsed_ms(begin));
  } else {
    std::printf("game time failed at: %s\n", step);
    print_error("game time", game_time.error(), elapsed_ms(begin));
    status = 1;
  }
  if (scripts) {
    begin = std::chrono::steady_clock::now();
    const auto reseed =
        mf3::bridge::resolve_reseed_targets(mapped->image, mapped->base, *scripts, &step);
    if (reseed) {
      std::printf("reseed: %u callbacks, random call rva=0x%x randomseed call rva=0x%x (%lld ms)\n",
                  reseed->callback_count, reseed->random_call_rva, reseed->random_seed_call_rva,
                  elapsed_ms(begin));
      for (std::uint32_t i = 0; i < reseed->callback_count; ++i) {
        std::printf("  callback rva=0x%x\n", reseed->callbacks[i]);
      }
    } else {
      std::printf("reseed failed at: %s\n", step);
      print_error("reseed", reseed.error(), elapsed_ms(begin));
      status = 1;
    }
  }
  begin = std::chrono::steady_clock::now();
  const auto os_time = mf3::bridge::resolve_os_time_targets(mapped->image, mapped->base, &step);
  if (os_time) {
    std::printf(
        "os time: os.clock rva=0x%x os.time rva=0x%x os.date rva=0x%x os.getenv rva=0x%x local "
        "calendar rva=0x%x gmtime slot rva=0x%x (%lld ms)\n",
        os_time->os_clock, os_time->os_time, os_time->os_date, os_time->os_getenv,
        os_time->local_time, os_time->gmtime_slot, elapsed_ms(begin));
    const auto print_sites = [](const char* name, const mf3::bridge::CallSites& sites) {
      for (const std::uint32_t site : sites.sites())
        std::printf("  %s site rva=0x%x\n", name, site);
    };
    print_sites("clock", os_time->clock);
    print_sites("_time64 in os.time", os_time->time_in_time);
    print_sites("_mktime64", os_time->mktime);
    print_sites("_time64 in os.date", os_time->time_in_date);
    print_sites("strftime", os_time->strftime);
    print_sites("_localtime64", os_time->local);
    print_sites("getenv wrapper", os_time->getenv);
  } else {
    std::printf("os time failed at: %s\n", step);
    print_error("os time", os_time.error(), elapsed_ms(begin));
    status = 1;
  }
  begin = std::chrono::steady_clock::now();
  const auto script_pool = mf3::bridge::resolve_script_pool_targets(
      mapped->image, scripts ? scripts->update_rva : 0U, &step);
  if (script_pool) {
    std::printf(
        "det_script_pool: pool=0x%x tp_ctor=0x%x hwc1=0x%x (post=0x%x) hwc2=0x%x (post=0x%x) "
        "(%lld ms)\n",
        script_pool->pool_fn_rva, script_pool->tp_ctor_rva, script_pool->hwc_call_1_rva,
        script_pool->hwc_post_1_rva, script_pool->hwc_call_2_rva, script_pool->hwc_post_2_rva,
        elapsed_ms(begin));
  } else {
    std::printf("det_script_pool failed at: %s\n", step);
    print_error("det_script_pool", script_pool.error(), elapsed_ms(begin));
    status = 1;
  }
  begin = std::chrono::steady_clock::now();
  const auto sim_step = mf3::bridge::resolve_sim_step_targets(mapped->image, &step);
  if (sim_step) {
    std::printf(
        "det_sim_step: start=0x%x stop=0x%x loop=0x%x sync=0x%x step=0x%x get_speed=0x%x "
        "(call=0x%x) get_update_count=0x%x get_game_time=0x%x replicate=0x%x (%lld ms)\n",
        sim_step->start_sim_rva, sim_step->stop_sim_rva, sim_step->sim_loop_rva, sim_step->sync_rva,
        sim_step->sim_step_rva, sim_step->get_speed_rva, sim_step->get_speed_call_rva,
        sim_step->get_update_count_rva, sim_step->get_game_time_rva, sim_step->replicate_rva,
        elapsed_ms(begin));
  } else {
    std::printf("det_sim_step failed at: %s\n", step);
    print_error("det_sim_step", sim_step.error(), elapsed_ms(begin));
    status = 1;
  }
  begin = std::chrono::steady_clock::now();
  const auto free_id_sort = mf3::bridge::resolve_free_id_sort_targets(mapped->image, &step);
  if (free_id_sort) {
    std::printf(
        "det_free_id_sort: add=0x%x remove=0x%x end_mod=0x%x insert=0x%x call=0x%x (%lld ms)\n",
        free_id_sort->add_entity_rva, free_id_sort->remove_entity_rva,
        free_id_sort->end_modification_rva, free_id_sort->insert_rva, free_id_sort->insert_call_rva,
        elapsed_ms(begin));
  } else {
    std::printf("det_free_id_sort failed at: %s\n", step);
    print_error("det_free_id_sort", free_id_sort.error(), elapsed_ms(begin));
    status = 1;
  }
  begin = std::chrono::steady_clock::now();
  const auto get_local_time = mf3::bridge::resolve_get_local_time_targets(mapped->image, &step);
  if (get_local_time) {
    std::printf(
        "det_getlocaltime: setup=0x%x reg=0x%x closure=0x%x impl=0x%x xtime_call=0x%x "
        "post_call=0x%x (%lld ms)\n",
        get_local_time->setup_core_rva, get_local_time->reg_rva, get_local_time->closure_rva,
        get_local_time->impl_rva, get_local_time->xtime_call_rva, get_local_time->post_call_rva,
        elapsed_ms(begin));
  } else {
    std::printf("det_getlocaltime failed at: %s\n", step);
    print_error("det_getlocaltime", get_local_time.error(), elapsed_ms(begin));
    status = 1;
  }
  begin = std::chrono::steady_clock::now();
  const auto lua_load = mf3::bridge::resolve_lua_load_targets(mapped->image, &step);
  if (lua_load) {
    std::printf(
        "menu_tile lua_load: lua_load=0x%x luaB_load=0x%x generic_reader=0x%x call=0x%x "
        "callers=%u (%lld ms)\n",
        lua_load->lua_load_rva, lua_load->lua_b_load_rva, lua_load->generic_reader_rva,
        lua_load->lua_load_call_rva, lua_load->callers, elapsed_ms(begin));
  } else {
    std::printf("menu_tile lua_load failed at: %s\n", step);
    print_error("menu_tile lua_load", lua_load.error(), elapsed_ms(begin));
    status = 1;
  }
  return status;
}
