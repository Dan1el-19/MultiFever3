#include "mf3/core/sync/save_provider.hpp"

#include <string>
#include <string_view>

namespace mf3::core {

bool is_valid_save_stem(std::string_view stem) noexcept {
  if (stem.empty() || stem.size() > kMaxSaveStemLength) {
    return false;
  }
  for (const char ch : stem) {
    const bool ascii_alnum =
        (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
    if (!ascii_alnum && ch != '_' && ch != '-') {
      return false;
    }
  }
  return true;
}

std::string format_resync_save_stem(std::uint32_t pid, std::uint64_t transfer_id) {
  return "mf3_resync_" + std::to_string(pid) + "_" + std::to_string(transfer_id);
}

}  // namespace mf3::core
