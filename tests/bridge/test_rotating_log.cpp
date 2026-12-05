// The log file of the bridge: kept open, bounded, rotated to `<path>.1`.
#include <windows.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include "mf3/bridge/rotating_log.hpp"

namespace {

namespace fs = std::filesystem;

std::string read_all(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Removes its directory at scope end. Declare it BEFORE the RotatingLog, so the log (and its open
// handle) is gone first: with libstdc++ (mingw) remove_all fails with "directory not empty" while
// a handle to a file inside is still open; MSVC STL deletes with POSIX semantics and does not.
struct TempDirectory {
  fs::path path;
  explicit TempDirectory(fs::path p) : path(std::move(p)) {}
  TempDirectory(const TempDirectory&) = delete;
  TempDirectory& operator=(const TempDirectory&) = delete;
  ~TempDirectory() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

fs::path fresh_directory() {
  std::array<wchar_t, MAX_PATH + 1> temp{};
  GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
  const fs::path directory =
      fs::path(temp.data()) / ("mf3_rotating_log_" + std::to_string(GetCurrentProcessId()));
  fs::remove_all(directory);
  fs::create_directories(directory);
  return directory;
}

}  // namespace

TEST_CASE("every line gets the prefix and a missing last line end is added", "[rotating_log]") {
  const TempDirectory temp(fresh_directory());
  const fs::path& directory = temp.path;
  const fs::path path = directory / "commands.log";
  mf3::bridge::RotatingLog log;
  log.configure(path.c_str(), 1024);

  log.append("P ", "one\ntwo\n");
  log.append("P ", "three");

  CHECK(read_all(path) == "P one\nP two\nP three\n");
  CHECK(log.size() == 20);
}

TEST_CASE("the file never grows past its limit: the old one becomes .1", "[rotating_log]") {
  const TempDirectory temp(fresh_directory());
  const fs::path& directory = temp.path;
  const fs::path path = directory / "commands.log";
  mf3::bridge::RotatingLog log;
  log.configure(path.c_str(), 100);

  for (int i = 0; i < 20; ++i)
    log.append("", std::to_string(1000 + i) + std::string(18, 'x') + "\n");

  const std::string current = read_all(path);
  const std::string previous = read_all(directory / "commands.log.1");
  CHECK(current.size() <= 100);
  CHECK(previous.size() <= 100);
  CHECK(!current.empty());
  CHECK(!previous.empty());
  // The newest line is in the current file, and the files hold whole lines only.
  CHECK(current.ends_with("1019" + std::string(18, 'x') + "\n"));
  CHECK(current.size() % 23 == 0);
  CHECK(previous.size() % 23 == 0);
  CHECK(log.size() == current.size());
}

TEST_CASE("an existing file is continued", "[rotating_log]") {
  const TempDirectory temp(fresh_directory());
  const fs::path& directory = temp.path;
  const fs::path path = directory / "commands.log";
  {
    std::ofstream out(path, std::ios::binary);
    out << "old\n";
  }
  mf3::bridge::RotatingLog log;
  log.configure(path.c_str(), 1024);

  log.append("", "new\n");

  CHECK(read_all(path) == "old\nnew\n");
  CHECK(log.size() == 8);
}

TEST_CASE("two logs in one folder (one file per process) both keep their lines", "[rotating_log]") {
  const fs::path directory = fresh_directory();
  mf3::bridge::RotatingLog first;
  mf3::bridge::RotatingLog second;
  first.configure((directory / "commands_1.log").c_str(), 1024);
  second.configure((directory / "commands_2.log").c_str(), 1024);

  first.append("A ", "one\n");
  second.append("B ", "two\n");
  first.append("A ", "three\n");

  CHECK(read_all(directory / "commands_1.log") == "A one\nA three\n");
  CHECK(read_all(directory / "commands_2.log") == "B two\n");
  fs::remove_all(directory);
}

TEST_CASE("without a usable path nothing is written", "[rotating_log]") {
  mf3::bridge::RotatingLog log;
  log.append("", "lost\n");
  log.configure(L"", 100);
  log.append("", "lost\n");

  CHECK(log.size() == 0);
}

// D-52: two game instances share %APPDATA%\Transport Fever 3\mf3\commands.log; each has its own
// RotatingLog (own handle), both must land their lines, and no line may be torn.
TEST_CASE("two loggers on the same file both write, whole lines", "[rotating_log]") {
  const TempDirectory temp(fresh_directory());
  const fs::path path = temp.path / "commands.log";
  mf3::bridge::RotatingLog first;
  mf3::bridge::RotatingLog second;
  first.configure(path.c_str(), 1 << 20);
  second.configure(path.c_str(), 1 << 20);

  for (int i = 0; i < 50; ++i) {
    first.append("pid=1 ", "a" + std::to_string(i) + "\nb" + std::to_string(i) + "\n");
    second.append("pid=2 ", "c" + std::to_string(i));
  }

  const std::string text = read_all(path);
  std::size_t from_first = 0;
  std::size_t from_second = 0;
  std::size_t begin = 0;
  while (begin < text.size()) {
    const std::size_t end = text.find('\n', begin);
    REQUIRE(end != std::string::npos);
    const std::string line = text.substr(begin, end - begin);
    if (line.rfind("pid=1 a", 0) == 0 || line.rfind("pid=1 b", 0) == 0) {
      ++from_first;
    } else if (line.rfind("pid=2 c", 0) == 0) {
      ++from_second;
    } else {
      FAIL("torn or unknown line: " << line);
    }
    begin = end + 1;
  }
  CHECK(from_first == 100);
  CHECK(from_second == 50);
}
