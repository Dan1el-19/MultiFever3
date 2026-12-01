#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>

#include "mf3/modscan/lua_scan.hpp"

using namespace mf3::modscan;
namespace fs = std::filesystem;

namespace {

class TempDir {
 public:
  TempDir() {
    static std::atomic<unsigned> counter{0};
    path_ = fs::temp_directory_path() /
            ("mf3_modscan_test_" + std::to_string(counter++) + "_" +
             std::to_string(static_cast<unsigned long long>(
                 fs::file_time_type::clock::now().time_since_epoch().count())));
    fs::create_directories(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  [[nodiscard]] const fs::path& path() const { return path_; }
  void write(const std::string& rel, const std::string& content) const {
    const fs::path p = path_ / rel;
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << content;
  }

 private:
  fs::path path_;
};

}  // namespace

TEST_CASE("directory scan finds Lua files recursively in a stable order", "[modscan]") {
  const TempDir d;
  d.write("b/mod.lua", "io.open()\n");
  d.write("a/res/x.lua", "os.getenv('A')\nlocal ok = os.time()\n");
  d.write("a/notes.txt", "io.open()\n");  // not Lua
  d.write("a/UPPER.LUA", "loadfile('z')\n");
  d.write("clean.lua", "local x = 1\n");

  const auto r = scan_directory(d.path());
  REQUIRE(r.root_ok);
  REQUIRE(r.skipped.empty());
  REQUIRE(r.files_scanned == 4);
  REQUIRE(r.findings.size() == 3);
  REQUIRE(r.findings[0].file == "a/UPPER.LUA");
  REQUIRE(r.findings[1].file == "a/res/x.lua");
  REQUIRE(r.findings[1].symbol == "os.getenv");
  REQUIRE(r.findings[2].file == "b/mod.lua");
}

TEST_CASE("directory scan of a single file and of bad roots", "[modscan]") {
  const TempDir d;
  d.write("one.lua", "io.read()\n");
  d.write("data.json", "{}");

  const auto one = scan_directory(d.path() / "one.lua");
  REQUIRE(one.root_ok);
  REQUIRE(one.files_scanned == 1);
  REQUIRE(one.findings.size() == 1);
  REQUIRE(one.findings[0].file == "one.lua");

  const auto not_lua = scan_directory(d.path() / "data.json");
  REQUIRE(not_lua.root_ok);
  REQUIRE(not_lua.files_scanned == 0);

  REQUIRE_FALSE(scan_directory(d.path() / "missing").root_ok);
}

TEST_CASE("a too large file is skipped, not scanned", "[modscan]") {
  const TempDir d;
  d.write("big.lua", std::string(kMaxScanFileBytes + 1, ' ') + "io.open()");
  d.write("ok.lua", "io.open()");
  const auto r = scan_directory(d.path());
  REQUIRE(r.files_scanned == 1);
  REQUIRE(r.skipped == std::vector<std::string>{"big.lua"});
  REQUIRE(r.findings.size() == 1);
  REQUIRE(r.findings[0].file == "ok.lua");
}
