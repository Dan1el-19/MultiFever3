#include <catch2/catch_test_macros.hpp>
#include <string>

#include "mf3/bridge/config.hpp"

using mf3::bridge::BridgeConfig;
using mf3::bridge::parse_config;

TEST_CASE("everything is off without a config", "[config]") {
  const BridgeConfig config = parse_config("");

  CHECK_FALSE(config.log_commands);
  CHECK_FALSE(config.log_scripts);
  CHECK_FALSE(config.reseed);
  CHECK_FALSE(config.any());
}

TEST_CASE("a switch is on only with the value 1", "[config]") {
  const BridgeConfig config = parse_config("reseed=1\nlog_commands=1\nlog_scripts=1\n");

  CHECK(config.reseed);
  CHECK(config.log_commands);
  CHECK(config.log_scripts);
  CHECK(config.any());

  for (const char* text : {"reseed=0", "reseed=", "reseed=2", "reseed=01", "reseed=true",
                           "reseed=1 # on", "reseed = yes", "reseed"}) {
    CAPTURE(text);
    CHECK_FALSE(parse_config(text).reseed);
  }
}

TEST_CASE("the switches are independent", "[config]") {
  const BridgeConfig config = parse_config("log_scripts=1");

  CHECK(config.log_scripts);
  CHECK_FALSE(config.log_commands);
  CHECK_FALSE(config.reseed);
}

TEST_CASE("whitespace, line ends and comments", "[config]") {
  const BridgeConfig config =
      parse_config("# reseed=1\r\n; log_scripts=1\r\n  log_commands = 1 \t\r\nreseed=1");

  CHECK(config.log_commands);
  CHECK(config.reseed);
  CHECK_FALSE(config.log_scripts);
}

TEST_CASE("unknown keys and lookalikes change nothing", "[config]") {
  const BridgeConfig config = parse_config("xreseed=1\nreseed2=1\nRESEED=1\nlog=1\n=1\n");

  CHECK_FALSE(config.any());
}

TEST_CASE("for a repeated key the last line counts", "[config]") {
  CHECK_FALSE(parse_config("reseed=1\nreseed=0").reseed);
  CHECK(parse_config("reseed=0\nreseed=1").reseed);
}

TEST_CASE("a file over the limit is not read", "[config]") {
  std::string text(mf3::bridge::kMaxConfigBytes - 11, '#');
  text += "\nreseed=1\n";
  REQUIRE(text.size() <= mf3::bridge::kMaxConfigBytes);
  CHECK(parse_config(text).reseed);

  text += std::string(mf3::bridge::kMaxConfigBytes, '#');
  CHECK_FALSE(parse_config(text).any());
}

TEST_CASE("sync modes", "[config][sync]") {
  using mf3::bridge::SyncMode;
  CHECK(parse_config("").sync == SyncMode::Off);
  CHECK(parse_config("sync=loopback").sync == SyncMode::Loopback);
  CHECK(parse_config("sync=host").sync == SyncMode::Host);
  CHECK(parse_config("sync = join \r\n").sync == SyncMode::Join);
  CHECK(parse_config("sync=menu\n").sync == SyncMode::Menu);
  CHECK(parse_config("sync=loopback").any());

  // Anything else is off, "1" included: a mode is a name, not a switch.
  for (const char* text : {"sync=1", "sync=", "sync=Loopback", "sync=host2", "sync=on", "sync"}) {
    CAPTURE(text);
    CHECK(parse_config(text).sync == SyncMode::Off);
    CHECK_FALSE(parse_config(text).any());
  }
  CHECK(parse_config("sync=host\nsync=off").sync == SyncMode::Off);
}

TEST_CASE("sync defaults and options", "[config][sync]") {
  const BridgeConfig defaults = parse_config("sync=join");
  CHECK(defaults.sync_address == "127.0.0.1");
  CHECK(defaults.sync_port == 27150);
  CHECK_FALSE(defaults.sync_intercept);
  CHECK(defaults.sync_steps_per_tick == 1);
  CHECK(defaults.sync_input_delay == 2);

  const BridgeConfig c = parse_config(
      "sync=join\nsync_address=192.168.1.20\nsync_port=40000\nsync_intercept=1\n"
      "sync_steps_per_tick=5\nsync_input_delay=3\n");
  CHECK(c.sync_address == "192.168.1.20");
  CHECK(c.sync_port == 40000);
  CHECK(c.sync_intercept);
  CHECK(c.sync_steps_per_tick == 5);
  CHECK(c.sync_input_delay == 3);
  CHECK(parse_config("sync_address=[::1]").sync_address == "[::1]");
}

TEST_CASE("bad sync options keep the defaults", "[config][sync]") {
  for (const char* text :
       {"sync_port=0", "sync_port=65536", "sync_port=-1", "sync_port=80x",
        "sync_port=", "sync_port=99999999999", "sync_steps_per_tick=0", "sync_steps_per_tick=65",
        "sync_input_delay=33", "sync_input_delay=1.5"}) {
    CAPTURE(text);
    const BridgeConfig c = parse_config(text);
    CHECK(c.sync_port == 27150);
    CHECK(c.sync_steps_per_tick == 1);
    CHECK(c.sync_input_delay == 2);
  }
  for (const char* text :
       {"sync_address=", "sync_address=a b", "sync_address=host/path", "sync_address=host;rm"}) {
    CAPTURE(text);
    CHECK(parse_config(text).sync_address == "127.0.0.1");
  }
}

TEST_CASE("lua_bridge switch is off by default and enabled only by 1", "[config][lua_bridge]") {
  CHECK_FALSE(parse_config("").lua_bridge);
  const BridgeConfig on = parse_config("lua_bridge=1");
  CHECK(on.lua_bridge);
  CHECK(on.any());
  CHECK_FALSE(on.reseed);
  CHECK(on.sync == mf3::bridge::SyncMode::Off);
  for (const char* text : {"lua_bridge=0", "lua_bridge=true", "lua_bridge=2", "lua_bridge"}) {
    CAPTURE(text);
    CHECK_FALSE(parse_config(text).lua_bridge);
  }
}

TEST_CASE("resync_provider switch is off by default and enabled only by 1",
          "[config][resync_provider]") {
  CHECK_FALSE(parse_config("").resync_provider);
  const BridgeConfig on = parse_config("resync_provider=1");
  CHECK(on.resync_provider);
  CHECK(on.any());
  CHECK_FALSE(on.reseed);
  CHECK_FALSE(on.lua_bridge);
  for (const char* text :
       {"resync_provider=0", "resync_provider=true", "resync_provider=2", "resync_provider"}) {
    CAPTURE(text);
    CHECK_FALSE(parse_config(text).resync_provider);
  }
}

TEST_CASE("resync_debug switch is off by default and enabled only by 1", "[config][resync_debug]") {
  CHECK_FALSE(parse_config("").resync_debug);
  const BridgeConfig on = parse_config("resync_debug=1");
  CHECK(on.resync_debug);
  CHECK_FALSE(on.any());  // does not enable anything on its own
  for (const char* text :
       {"resync_debug=0", "resync_debug=true", "resync_debug=2", "resync_debug"}) {
    CAPTURE(text);
    CHECK_FALSE(parse_config(text).resync_debug);
  }
}

TEST_CASE("probe switches are off by default and enabled only by 1", "[config][probe]") {
  const BridgeConfig none = parse_config("");
  CHECK_FALSE(none.probe_alloc);
  CHECK_FALSE(none.probe_gametime);

  const BridgeConfig alloc = parse_config("probe_alloc=1");
  CHECK(alloc.probe_alloc);
  CHECK_FALSE(alloc.probe_gametime);
  CHECK(alloc.any());

  const BridgeConfig time = parse_config("probe_gametime=1");
  CHECK(time.probe_gametime);
  CHECK_FALSE(time.probe_alloc);
  CHECK(time.any());

  for (const char* text : {"probe_alloc=0", "probe_alloc=true", "probe_alloc=2", "probe_alloc",
                           "probe_gametime=0", "probe_gametime=yes", "probe_gametime="}) {
    CAPTURE(text);
    const BridgeConfig config = parse_config(text);
    CHECK_FALSE(config.probe_alloc);
    CHECK_FALSE(config.probe_gametime);
    CHECK_FALSE(config.any());
  }
}

TEST_CASE("stage_match is thread by default and latest only for exactly `latest`",
          "[config][lua_bridge][stage]") {
  const BridgeConfig defaults = parse_config("");
  CHECK(defaults.stage_match == mf3::bridge::StageMatch::Thread);
  CHECK(defaults.stage_ttl_ms == 30'000);
  CHECK(parse_config("stage_match=latest").stage_match == mf3::bridge::StageMatch::Latest);
  CHECK(parse_config(" stage_match = latest \n").stage_match == mf3::bridge::StageMatch::Latest);
  // The key alone switches nothing on (it only tunes lua_bridge=1).
  CHECK_FALSE(parse_config("stage_match=latest").any());
  for (const char* text : {"stage_match=thread", "stage_match=1", "stage_match=Latest",
                           "stage_match=", "stage_match=latest2", "stage_match"}) {
    CAPTURE(text);
    CHECK(parse_config(text).stage_match == mf3::bridge::StageMatch::Thread);
  }
  // The last line counts.
  CHECK(parse_config("stage_match=latest\nstage_match=thread").stage_match ==
        mf3::bridge::StageMatch::Thread);
}

TEST_CASE("build_preview_refuse is off by default and on only for a true value",
          "[config][lua_bridge][refuse]") {
  CHECK_FALSE(parse_config("").build_preview_refuse);
  CHECK(parse_config("build_preview_refuse=1").build_preview_refuse);
  CHECK(parse_config(" build_preview_refuse = 1 \n").build_preview_refuse);
  CHECK_FALSE(parse_config("build_preview_refuse=true").build_preview_refuse);
  CHECK_FALSE(parse_config("build_preview_refuse=0").build_preview_refuse);
  CHECK_FALSE(parse_config("build_preview_refuse=").build_preview_refuse);
  // The switch alone starts nothing (it only tunes lua_bridge=1).
  CHECK_FALSE(parse_config("build_preview_refuse=1").any());
}

TEST_CASE("build_wire is off by default and on only for a true value",
          "[config][lua_bridge][wire]") {
  CHECK_FALSE(parse_config("").build_wire);
  CHECK(parse_config("build_wire=1").build_wire);
  CHECK(parse_config(" build_wire = 1 \n").build_wire);
  CHECK_FALSE(parse_config("build_wire=true").build_wire);
  CHECK_FALSE(parse_config("build_wire=0").build_wire);
  CHECK_FALSE(parse_config("build_wire=").build_wire);
  // The switch alone starts nothing (it only tunes lua_bridge=1).
  CHECK_FALSE(parse_config("build_wire=1").any());
}

TEST_CASE("build_costs is off by default and on only for a true value",
          "[config][lua_bridge][wire]") {
  CHECK_FALSE(parse_config("").build_costs);
  CHECK(parse_config("build_costs=1").build_costs);
  CHECK(parse_config(" build_costs = 1 \n").build_costs);
  CHECK_FALSE(parse_config("build_costs=true").build_costs);
  CHECK_FALSE(parse_config("build_costs=0").build_costs);
  // Independent of build_wire, and it starts nothing by itself.
  CHECK_FALSE(parse_config("build_costs=1").build_wire);
  CHECK_FALSE(parse_config("build_wire=1").build_costs);
  CHECK_FALSE(parse_config("build_costs=1").any());
}

TEST_CASE("build_native_forms is off by default and on only for a true value", "[bridge][config]") {
  CHECK_FALSE(parse_config("").build_native_forms);
  CHECK(parse_config("build_native_forms=1").build_native_forms);
  CHECK(parse_config(" build_native_forms = 1 \n").build_native_forms);
  CHECK_FALSE(parse_config("build_native_forms=true").build_native_forms);
  CHECK_FALSE(parse_config("build_native_forms=0").build_native_forms);
  // Independent of build_wire and build_costs, and it starts nothing by itself.
  CHECK_FALSE(parse_config("build_native_forms=1").build_wire);
  CHECK_FALSE(parse_config("build_native_forms=1").build_costs);
  CHECK_FALSE(parse_config("build_wire=1").build_native_forms);
  CHECK_FALSE(parse_config("build_costs=1").build_native_forms);
  CHECK_FALSE(parse_config("build_native_forms=1").any());
}

TEST_CASE("stage_ttl_ms accepts 1..600000 and ignores anything else",
          "[config][lua_bridge][stage]") {
  CHECK(parse_config("stage_ttl_ms=5000").stage_ttl_ms == 5000);
  CHECK(parse_config("stage_ttl_ms=600000").stage_ttl_ms == 600'000);
  for (const char* text : {"stage_ttl_ms=0", "stage_ttl_ms=600001", "stage_ttl_ms=-1",
                           "stage_ttl_ms=1.5", "stage_ttl_ms=", "stage_ttl_ms=abc"}) {
    CAPTURE(text);
    CHECK(parse_config(text).stage_ttl_ms == 30'000);
  }
}

TEST_CASE("handshake digest options", "[config][sync]") {
  const BridgeConfig defaults;
  CHECK(defaults.sync_verify);
  CHECK(defaults.sync_save.empty());
  CHECK(defaults.sync_mods.empty());

  const BridgeConfig c = parse_config(
      "sync_verify=0\nsync_save=C:\\Users\\x\\save\\my game.sav\nsync_mods=a_1, b.2\n");
  CHECK_FALSE(c.sync_verify);
  CHECK(c.sync_save == "C:\\Users\\x\\save\\my game.sav");
  CHECK(c.sync_mods == "a_1, b.2");
  // Anything but 0 keeps the check on.
  CHECK(parse_config("sync_verify=1").sync_verify);
  CHECK(parse_config("sync_verify=").sync_verify);
  // Bad values keep the defaults.
  CHECK(parse_config("sync_save=").sync_save.empty());
  CHECK(parse_config("sync_mods=a;b").sync_mods.empty());
  CHECK(parse_config("sync_mods=a/b").sync_mods.empty());
}

TEST_CASE("autosave is off by default; the interval is a plain number in range",
          "[config][autosave]") {
  CHECK_FALSE(parse_config("").autosave);
  CHECK(parse_config("").autosave_interval_min == 10);
  CHECK_FALSE(parse_config("autosave=0").autosave);
  CHECK_FALSE(parse_config("autosave=yes").autosave);

  const BridgeConfig on = parse_config("autosave=1\nautosave_interval_min=20\n");
  CHECK(on.autosave);
  CHECK(on.any());
  CHECK(on.autosave_interval_min == 20);
  CHECK(on.autosave_tag.empty());

  for (const char* text : {"autosave_interval_min=0", "autosave_interval_min=241",
                           "autosave_interval_min=ten", "autosave_interval_min=-5"}) {
    CAPTURE(text);
    CHECK(parse_config(text).autosave_interval_min == 10);
  }
}

TEST_CASE("autosave_release_game_save is an opt-in experiment (D-104)", "[config][autosave]") {
  CHECK_FALSE(parse_config("").autosave_release_game_save);
  CHECK_FALSE(parse_config("autosave=1").autosave_release_game_save);
  CHECK(parse_config("autosave_release_game_save=1").autosave_release_game_save);
  CHECK_FALSE(parse_config("autosave_release_game_save=yes").autosave_release_game_save);
  CHECK_FALSE(parse_config("autosave_release_game_save=1").any());  // only matters with autosave=1
}

TEST_CASE("autosave_tag is a short ASCII name or it is ignored", "[config][autosave]") {
  CHECK(parse_config("autosave_tag=host_a").autosave_tag == "host_a");
  CHECK(parse_config("autosave_tag = pc-2 \n").autosave_tag == "pc-2");
  for (const char* text : {"autosave_tag=", "autosave_tag=a b", "autosave_tag=../x",
                           "autosave_tag=12345678901234567", "autosave_tag=zażółć"}) {
    CAPTURE(text);
    CHECK(parse_config(text).autosave_tag.empty());
  }
  // The tag alone switches nothing on.
  CHECK_FALSE(parse_config("autosave_tag=x").any());
}

TEST_CASE("det_tick_step is off by default and its batch cap is bounded", "[config][determinism]") {
  const BridgeConfig none = parse_config("");
  CHECK_FALSE(none.det_tick_step);
  CHECK(none.tick_step_max_per_batch == 4);

  const BridgeConfig on = parse_config("det_tick_step=1\n");
  CHECK(on.det_tick_step);
  CHECK(on.any());
  CHECK_FALSE(on.det_sim_step);  // the dependency is checked at activation, not switched on

  for (const char* bad : {"det_tick_step=0", "det_tick_step=true", "det_tick_step=2"}) {
    CAPTURE(bad);
    CHECK_FALSE(parse_config(bad).det_tick_step);
  }
  CHECK(parse_config("tick_step_max_per_batch=2").tick_step_max_per_batch == 2);
  CHECK(parse_config("tick_step_max_per_batch=64").tick_step_max_per_batch == 64);
  for (const char* bad :
       {"tick_step_max_per_batch=0", "tick_step_max_per_batch=65", "tick_step_max_per_batch=x"}) {
    CAPTURE(bad);
    CHECK(parse_config(bad).tick_step_max_per_batch == 4);
  }
  // The cap alone switches nothing on.
  CHECK_FALSE(parse_config("tick_step_max_per_batch=4").any());
}

TEST_CASE("determinism hook switches are off by default and independent", "[config][determinism]") {
  const BridgeConfig none = parse_config("");
  CHECK_FALSE(none.det_script_pool);
  CHECK_FALSE(none.det_sim_step);
  CHECK_FALSE(none.det_free_id_sort);
  CHECK_FALSE(none.det_getlocaltime);
  CHECK_FALSE(none.any());

  for (const char* key :
       {"det_script_pool", "det_sim_step", "det_free_id_sort", "det_getlocaltime"}) {
    CAPTURE(key);
    const BridgeConfig one = parse_config(std::string(key) + "=1\n");
    CHECK(one.any());
    CHECK(one.det_script_pool == (std::string_view(key) == "det_script_pool"));
    CHECK(one.det_sim_step == (std::string_view(key) == "det_sim_step"));
    CHECK(one.det_free_id_sort == (std::string_view(key) == "det_free_id_sort"));
    CHECK(one.det_getlocaltime == (std::string_view(key) == "det_getlocaltime"));

    for (const char* bad : {"=0", "=true", "=2", "="}) {
      const BridgeConfig off = parse_config(std::string(key) + bad);
      CHECK_FALSE(off.any());
    }
  }
}

TEST_CASE("menu_tile and probe_menu switches are off by default and independent",
          "[config][menu_tile]") {
  const BridgeConfig none = parse_config("");
  CHECK_FALSE(none.menu_tile);
  CHECK_FALSE(none.probe_menu);
  CHECK_FALSE(none.any());

  const BridgeConfig tile = parse_config("menu_tile=1\n");
  CHECK(tile.menu_tile);
  CHECK_FALSE(tile.probe_menu);
  CHECK(tile.any());

  const BridgeConfig probe = parse_config("probe_menu=1\n");
  CHECK_FALSE(probe.menu_tile);
  CHECK(probe.probe_menu);
  CHECK(probe.any());

  const BridgeConfig both = parse_config("menu_tile=1\nprobe_menu=1\n");
  CHECK(both.menu_tile);
  CHECK(both.probe_menu);
  CHECK(both.any());

  for (const char* bad : {"menu_tile=0", "menu_tile=true", "menu_tile=2", "probe_menu=0",
                          "probe_menu=yes", "menu_tile_extra=1"}) {
    CAPTURE(bad);
    CHECK_FALSE(parse_config(bad).any());
  }
}

TEST_CASE("world_sums is an opt-in experiment (D-112)", "[config][world_sums]") {
  CHECK_FALSE(parse_config("").world_sums);
  CHECK_FALSE(parse_config("lua_bridge=1").world_sums);
  CHECK(parse_config("world_sums=1").world_sums);
  CHECK(parse_config("world_sums=1").any());
  CHECK_FALSE(parse_config("world_sums=yes").world_sums);
  CHECK_FALSE(parse_config("world_sums=0").world_sums);
}

TEST_CASE("auto_jobs is an opt-in switch of the test automation (D-122)", "[config][auto_jobs]") {
  CHECK_FALSE(parse_config("").auto_jobs);
  CHECK_FALSE(parse_config("lua_bridge=1").auto_jobs);
  CHECK(parse_config("auto_jobs=1").auto_jobs);
  CHECK(parse_config("auto_jobs=1").any());
  CHECK_FALSE(parse_config("auto_jobs=yes").auto_jobs);
  CHECK_FALSE(parse_config("auto_jobs=0").auto_jobs);
}

TEST_CASE("unpause_to_start is an opt-in switch (D-165)", "[config][unpause]") {
  CHECK_FALSE(parse_config("").unpause_to_start);
  CHECK_FALSE(parse_config("lua_bridge=1").unpause_to_start);
  CHECK(parse_config("unpause_to_start=1").unpause_to_start);
  CHECK(parse_config("unpause_to_start=1").any());
  CHECK_FALSE(parse_config("unpause_to_start=yes").unpause_to_start);
  CHECK_FALSE(parse_config("unpause_to_start=0").unpause_to_start);
}
