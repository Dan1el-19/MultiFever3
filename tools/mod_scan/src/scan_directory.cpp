#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include "mf3/modscan/lua_scan.hpp"

namespace mf3::modscan {

namespace {

namespace fs = std::filesystem;

bool has_lua_extension(const fs::path& p) {
  std::string ext = p.extension().string();
  std::ranges::transform(ext, ext.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext == ".lua";
}

}  // namespace

DirectoryScan scan_directory(const fs::path& root) {
  DirectoryScan result;
  std::error_code ec;
  const fs::file_status st = fs::status(root, ec);
  if (ec || !fs::exists(st)) {
    result.root_ok = false;
    return result;
  }

  std::vector<std::pair<std::string, fs::path>> files;  // label, path
  if (fs::is_regular_file(st)) {
    if (has_lua_extension(root)) {
      files.emplace_back(root.filename().generic_string(), root);
    }
  } else if (fs::is_directory(st)) {
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
      result.skipped.emplace_back(".");
    } else {
      for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) {
          result.skipped.emplace_back(".");  // the iterator is unusable after an error
          break;
        }
        std::error_code fec;
        if (it->is_regular_file(fec) && !fec && has_lua_extension(it->path())) {
          files.emplace_back(it->path().lexically_relative(root).generic_string(), it->path());
        }
      }
    }
  } else {
    result.root_ok = false;
    return result;
  }
  std::ranges::sort(files, [](const auto& a, const auto& b) { return a.first < b.first; });

  for (const auto& [label, path] : files) {
    std::error_code sec;
    const std::uintmax_t size = fs::file_size(path, sec);
    if (sec || size > kMaxScanFileBytes) {
      result.skipped.emplace_back(label);
      continue;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      result.skipped.emplace_back(label);
      continue;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
      result.skipped.emplace_back(label);
      continue;
    }
    auto found = scan_source(label, text);
    result.findings.insert(result.findings.end(), std::make_move_iterator(found.begin()),
                           std::make_move_iterator(found.end()));
    ++result.files_scanned;
  }
  return result;
}

}  // namespace mf3::modscan
