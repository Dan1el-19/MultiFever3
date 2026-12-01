// mf3_mod_scan [--strict] <dir|file.lua>...
//
// Prints the warnings of the static scan of mod Lua files (see lua_scan.hpp). Exit
// status: 0 = done (warnings do not fail), 1 = --strict and at least one finding,
// 2 = usage error, missing path or unreadable file.

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "mf3/modscan/lua_scan.hpp"

int main(int argc, char** argv) {
  bool strict = false;
  int paths = 0;
  int status = 0;
  std::size_t total_findings = 0;
  std::size_t total_files = 0;

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--strict") {
      strict = true;
      continue;
    }
    if (arg == "--help" || arg == "-h") {
      std::puts("usage: mf3_mod_scan [--strict] <dir|file.lua>...");
      return 0;
    }
    ++paths;
    const auto scan = mf3::modscan::scan_directory(std::filesystem::path(arg));
    if (!scan.root_ok) {
      std::fprintf(stderr, "error: not found: %s\n", argv[i]);
      status = 2;
      continue;
    }
    // Labels are relative to the directory; a single file is labelled by its name.
    std::error_code ec;
    std::string prefix = std::filesystem::is_directory(arg, ec)
                             ? std::string(arg)
                             : std::filesystem::path(arg).parent_path().generic_string();
    if (!prefix.empty()) {
      prefix += '/';
    }
    for (const auto& f : scan.findings) {
      std::printf("%s%s\n", prefix.c_str(), mf3::modscan::format_finding(f).c_str());
    }
    for (const auto& s : scan.skipped) {
      std::fprintf(stderr, "error: not scanned: %s%s\n", prefix.c_str(), s.c_str());
      status = 2;
    }
    total_findings += scan.findings.size();
    total_files += scan.files_scanned;
  }
  if (paths == 0) {
    std::fputs("usage: mf3_mod_scan [--strict] <dir|file.lua>...\n", stderr);
    return 2;
  }
  std::fprintf(stderr, "%zu file(s) scanned, %zu warning(s)\n", total_files, total_findings);
  if (status == 0 && strict && total_findings != 0) {
    return 1;
  }
  return status;
}
