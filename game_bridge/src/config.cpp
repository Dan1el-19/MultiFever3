#include "mf3/bridge/config.hpp"

namespace mf3::bridge {
namespace {

constexpr std::string_view kBlanks = " \t\r";

std::string_view trim(std::string_view text) noexcept {
  const auto first = text.find_first_not_of(kBlanks);
  if (first == std::string_view::npos) return {};
  return text.substr(first, text.find_last_not_of(kBlanks) - first + 1);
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
    }
  }
  return config;
}

}  // namespace mf3::bridge
