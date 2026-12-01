#pragma once

// Static scan of the Lua files of mods for things that can make the simulation differ
// between the machines of a session: the io library, os functions other than
// time/clock/date, loading code from files, and files of the user's profile. The
// result is a WARNING at session start, never a block (decision of the owner). The
// scan is a heuristic over tokens (comments and strings are skipped); it does not
// follow aliases (`local f = os.getenv`, `local o = os` is reported as a bare `os`),
// does not know local variables that shadow a name, and cannot see code that is
// built at run time. Portable: no game or Windows headers.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace mf3::modscan {

enum class Rule : std::uint8_t {
  IoLibrary,      // MF3-S001: io (or _G.io, _ENV.io)
  OsFunction,     // MF3-S002: os.<name> other than time, clock, date; bare os
  LoadFromFile,   // MF3-S003: loadfile, dofile, package.loadlib
  UserdataFiles,  // MF3-S004: loadUserdata, saveUserdata, getAllUserdata
};

[[nodiscard]] const char* rule_id(Rule r) noexcept;       // "MF3-S001" ...
[[nodiscard]] const char* rule_message(Rule r) noexcept;  // one line, English

struct Finding {
  Rule rule = Rule::IoLibrary;
  std::string file;          // label given by the caller (a relative path for a directory scan)
  std::uint32_t line = 0;    // 1-based
  std::uint32_t column = 0;  // 1-based, in bytes
  std::string symbol;        // e.g. "io.open", "os.getenv", "loadfile"
};

// Scans one Lua source. `file` is only copied into the findings. Findings are in
// source order. A UTF-8 BOM and a first line starting with '#' are tolerated.
[[nodiscard]] std::vector<Finding> scan_source(std::string_view file, std::string_view text);

// "file:line:col: warning MF3-S002: message [symbol]"
[[nodiscard]] std::string format_finding(const Finding& f);

// A file larger than this is not read (listed in DirectoryScan::skipped).
constexpr std::size_t kMaxScanFileBytes = 16U * 1024U * 1024U;

struct DirectoryScan {
  std::vector<Finding> findings;     // files in bytewise path order, findings in source order
  std::vector<std::string> skipped;  // unreadable or too large files
  std::size_t files_scanned = 0;
  bool root_ok = true;  // false when the root does not exist
};

// Scans every `*.lua` below `root` (or `root` itself when it is a `.lua` file). Labels are
// paths relative to `root` with '/' separators (the file name for a single file).
[[nodiscard]] DirectoryScan scan_directory(const std::filesystem::path& root);

}  // namespace mf3::modscan
