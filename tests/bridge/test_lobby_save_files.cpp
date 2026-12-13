// FileLobbySaveSource and FolderLobbySaveSink
// (game_bridge/include/mf3/bridge/lobby_save_files.hpp): the save folder side of the save transfer
// in the lobby (D-128, D-129), on a temporary folder.

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "mf3/bridge/lobby_save_files.hpp"
#include "package_fixture.hpp"

using namespace mf3::bridge;
using mf3::core::Errc;
using mf3::core::Hash256;
using mf3::test::PackageDir;

namespace {

Hash256 tag(std::uint8_t t) {
  Hash256 h{};
  h.fill(t);
  return h;
}

std::string slurp(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::span<const std::uint8_t> bytes(const std::string& s) {
  return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()};  // NOLINT
}

// Writes `content` through the sink under `name` and commits it.
void store(FolderLobbySaveSink& sink, const std::string& name, const std::string& content) {
  sink.set_save_name(name);
  auto file = sink.begin(tag(1), content.size());
  REQUIRE(file.has_value());
  REQUIRE((*file)->write(bytes(content)).has_value());
  REQUIRE((*file)->commit().has_value());
}

}  // namespace

TEST_CASE("the save source reads its file only under its own hash", "[lobbysavefiles]") {
  PackageDir dir;
  dir.write("save/Lakeside.sav", "world bytes");
  FileLobbySaveSource source(dir.path() / "save" / "Lakeside.sav", tag(7));

  CHECK(source.open(tag(8)).error() == Errc::NotFound);
  auto opened = source.open(tag(7));
  REQUIRE(opened.has_value());
  CHECK(opened->uncompressed_bytes == 11);
  std::array<std::uint8_t, 4> buf{};
  std::string got;
  for (;;) {
    auto n = opened->reader->read(buf);
    REQUIRE(n.has_value());
    if (*n == 0) break;
    got.append(reinterpret_cast<const char*>(buf.data()), *n);  // NOLINT
  }
  CHECK(got == "world bytes");

  FileLobbySaveSource missing(dir.path() / "save" / "Gone.sav", tag(7));
  CHECK(missing.open(tag(7)).error() == Errc::NotFound);
}

TEST_CASE("a received save gets the host's name when the folder has none", "[lobbysavefiles]") {
  PackageDir dir;
  FolderLobbySaveSink sink(dir.path() / "save");  // created on the first save
  CHECK_FALSE(sink.saved_name().has_value());
  store(sink, "Lakeside", "host world");
  REQUIRE(sink.saved_name().has_value());
  CHECK(*sink.saved_name() == "Lakeside");
  CHECK(slurp(dir.path() / "save" / "Lakeside.sav") == "host world");
  CHECK_FALSE(std::filesystem::exists(dir.path() / "save" / "Lakeside.sav.mf3part"));
}

TEST_CASE("a received save never replaces a save of the same name", "[lobbysavefiles]") {
  PackageDir dir;
  dir.write("save/Lakeside.sav", "my own world");
  FolderLobbySaveSink sink(dir.path() / "save");
  store(sink, "Lakeside", "host world");
  CHECK(*sink.saved_name() == "Lakeside (mf3)");
  store(sink, "Lakeside.sav", "host world 2");
  CHECK(*sink.saved_name() == "Lakeside (mf3 2)");

  CHECK(slurp(dir.path() / "save" / "Lakeside.sav") == "my own world");
  CHECK(slurp(dir.path() / "save" / "Lakeside (mf3).sav") == "host world");
  CHECK(slurp(dir.path() / "save" / "Lakeside (mf3 2).sav") == "host world 2");
}

TEST_CASE("an aborted or dropped save leaves nothing behind", "[lobbysavefiles]") {
  PackageDir dir;
  FolderLobbySaveSink sink(dir.path() / "save");
  sink.set_save_name("Lakeside");
  const std::filesystem::path part = dir.path() / "save" / "Lakeside.sav.mf3part";
  {
    auto file = sink.begin(tag(1), 4);
    REQUIRE(file.has_value());
    REQUIRE((*file)->write(bytes("half")).has_value());
    CHECK(std::filesystem::exists(part));
    (*file)->abort();
    CHECK_FALSE(std::filesystem::exists(part));
    CHECK((*file)->commit().error() == Errc::OutOfOrder);
  }
  {
    auto file = sink.begin(tag(1), 4);
    REQUIRE(file.has_value());
    REQUIRE((*file)->write(bytes("half")).has_value());
  }  // dropped without commit
  CHECK_FALSE(std::filesystem::exists(part));
  CHECK_FALSE(std::filesystem::exists(dir.path() / "save" / "Lakeside.sav"));
  CHECK_FALSE(sink.saved_name().has_value());
}

TEST_CASE("a save name that is not a plain file name is refused", "[lobbysavefiles]") {
  PackageDir dir;
  FolderLobbySaveSink sink(dir.path() / "save");
  for (const std::string bad : {"", "..", "../escape", "a/b", "a\\b", "c:x"}) {
    sink.set_save_name(bad);
    INFO(bad);
    CHECK_FALSE(sink.begin(tag(1), 1).has_value());
  }
  CHECK_FALSE(std::filesystem::exists(dir.path() / "escape.sav.mf3part"));
}
