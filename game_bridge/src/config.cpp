#include "mf3/bridge/config.hpp"

namespace mf3::bridge {

bool is_valid_autosave_tag(std::string_view tag) noexcept {
  if (tag.empty() || tag.size() > 16) return false;
  for (const char c : tag) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

namespace {

constexpr std::string_view kBlanks = " \t\r";

std::string_view trim(std::string_view text) noexcept {
  const auto first = text.find_first_not_of(kBlanks);
  if (first == std::string_view::npos) return {};
  return text.substr(first, text.find_last_not_of(kBlanks) - first + 1);
}

// Plain decimal digits only, 1 ..= max; 0 when it is anything else.
std::uint32_t parse_number(std::string_view text, std::uint32_t max) noexcept {
  if (text.empty() || text.size() > 10) return 0;
  std::uint64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return 0;
    value = value * 10 + static_cast<std::uint64_t>(c - '0');
  }
  return value >= 1 && value <= max ? static_cast<std::uint32_t>(value) : 0;
}

SyncMode parse_sync_mode(std::string_view value) noexcept {
  if (value == "loopback") return SyncMode::Loopback;
  if (value == "host") return SyncMode::Host;
  if (value == "join") return SyncMode::Join;
  if (value == "menu") return SyncMode::Menu;
  return SyncMode::Off;
}

// A host name or address: letters, digits and `.:-[]` only (no spaces, no paths).
bool plausible_address(std::string_view value) noexcept {
  if (value.empty() || value.size() > 253) return false;
  for (const char c : value) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    c == '.' || c == ':' || c == '-' || c == '[' || c == ']';
    if (!ok) return false;
  }
  return true;
}

// A file path: no control characters (a newline cannot occur: the line is already split).
bool plausible_path(std::string_view value) noexcept {
  if (value.empty() || value.size() > 1024) return false;
  for (const char c : value) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20U || u == 0x7FU) return false;
  }
  return true;
}

// Mod ids, commas and blanks only; ids are letters, digits and `_-.`.
bool plausible_mod_list(std::string_view value) noexcept {
  if (value.empty() || value.size() > 2048) return false;
  for (const char c : value) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    c == '_' || c == '-' || c == '.' || c == ',' || c == ' ';
    if (!ok) return false;
  }
  return true;
}

}  // namespace

BridgeConfig parse_config(std::string_view text) noexcept {
  BridgeConfig config;
  if (text.size() > kMaxConfigBytes) return config;
  while (!text.empty()) {
    const auto end = text.find('\n');
    const std::string_view line = trim(text.substr(0, end));
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (line.empty() || line.front() == '#' || line.front() == ';') continue;
    const auto equals = line.find('=');
    if (equals == std::string_view::npos) continue;
    const std::string_view key = trim(line.substr(0, equals));
    const bool on = trim(line.substr(equals + 1)) == "1";
    if (key == "log_commands") {
      config.log_commands = on;
    } else if (key == "log_scripts") {
      config.log_scripts = on;
    } else if (key == "reseed") {
      config.reseed = on;
    } else if (key == "sync") {
      config.sync = parse_sync_mode(trim(line.substr(equals + 1)));
    } else if (key == "sync_address") {
      const std::string_view value = trim(line.substr(equals + 1));
      if (plausible_address(value)) config.sync_address = std::string(value);
    } else if (key == "sync_port") {
      if (const auto port = parse_number(trim(line.substr(equals + 1)), 65535); port != 0) {
        config.sync_port = static_cast<std::uint16_t>(port);
      }
    } else if (key == "sync_intercept") {
      config.sync_intercept = on;
    } else if (key == "sync_verify") {
      config.sync_verify = trim(line.substr(equals + 1)) != "0";
    } else if (key == "sync_save") {
      const std::string_view value = trim(line.substr(equals + 1));
      if (plausible_path(value)) config.sync_save = std::string(value);
    } else if (key == "sync_mods") {
      const std::string_view value = trim(line.substr(equals + 1));
      if (plausible_mod_list(value)) config.sync_mods = std::string(value);
    } else if (key == "sync_steps_per_tick") {
      if (const auto n = parse_number(trim(line.substr(equals + 1)), 64); n != 0) {
        config.sync_steps_per_tick = n;
      }
    } else if (key == "sync_input_delay") {
      if (const auto n = parse_number(trim(line.substr(equals + 1)), 32); n != 0) {
        config.sync_input_delay = n;
      }
    } else if (key == "lua_bridge") {
      config.lua_bridge = on;
    } else if (key == "stage_match") {
      const std::string_view value = trim(line.substr(equals + 1));
      config.stage_match = value == "latest" ? StageMatch::Latest : StageMatch::Thread;
    } else if (key == "stage_ttl_ms") {
      if (const auto n = parse_number(trim(line.substr(equals + 1)), 600'000); n != 0) {
        config.stage_ttl_ms = n;
      }
    } else if (key == "build_preview_refuse") {
      config.build_preview_refuse = on;
    } else if (key == "build_wire") {
      config.build_wire = on;
    } else if (key == "build_costs") {
      config.build_costs = on;
    } else if (key == "build_native_forms") {
      config.build_native_forms = on;
    } else if (key == "world_sums") {
      config.world_sums = on;
    } else if (key == "cmd_timing") {
      config.cmd_timing = on;
    } else if (key == "unpause_to_start") {
      config.unpause_to_start = on;
    } else if (key == "auto_jobs") {
      config.auto_jobs = on;
    } else if (key == "resync_provider") {
      config.resync_provider = on;
    } else if (key == "autosave") {
      config.autosave = on;
    } else if (key == "autosave_interval_min") {
      if (const auto n = parse_number(trim(line.substr(equals + 1)), 240); n != 0) {
        config.autosave_interval_min = n;
      }
    } else if (key == "autosave_tag") {
      const std::string_view value = trim(line.substr(equals + 1));
      if (is_valid_autosave_tag(value)) config.autosave_tag = std::string(value);
    } else if (key == "autosave_release_game_save") {
      config.autosave_release_game_save = on;
    } else if (key == "resync_debug") {
      config.resync_debug = on;
    } else if (key == "probe_alloc") {
      config.probe_alloc = on;
    } else if (key == "probe_gametime") {
      config.probe_gametime = on;
    } else if (key == "det_script_pool") {
      config.det_script_pool = on;
    } else if (key == "det_sim_step") {
      config.det_sim_step = on;
    } else if (key == "det_free_id_sort") {
      config.det_free_id_sort = on;
    } else if (key == "det_tick_step") {
      config.det_tick_step = on;
    } else if (key == "tick_step_max_per_batch") {
      if (const auto n = parse_number(trim(line.substr(equals + 1)), 64); n != 0) {
        config.tick_step_max_per_batch = n;
      }
    } else if (key == "det_getlocaltime") {
      config.det_getlocaltime = on;
    } else if (key == "menu_tile") {
      config.menu_tile = on;
    } else if (key == "probe_menu") {
      config.probe_menu = on;
    }
  }
  return config;
}

}  // namespace mf3::bridge
