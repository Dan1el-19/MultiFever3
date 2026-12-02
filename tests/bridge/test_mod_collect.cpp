#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <memory>

#include "../support/buffered_sha256_stream.hpp"
#include "mf3/bridge/mod_collect.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
namespace fs = std::filesystem;

namespace {

// Not a real hash: folds the input into 32 bytes. Enough to check what is hashed.
class FakeSha final : public ISha256 {
 public:
  [[nodiscard]] Hash256 compute(std::span<const std::uint8_t> data) const override {
    Hash256 h{};
    for (std::size_t i = 0; i < data.size(); ++i) {
      h[i % h.size()] = static_cast<std::uint8_t>(h[i % h.size()] * 31U + data[i] + 1U);
    }
    return h;
  }

  [[nodiscard]] std::unique_ptr<ISha256Stream> create_stream() const override {
    return std::make_unique<mf3::test::BufferedSha256Stream>(*this);
  }
};

class TempDir {
 public:
  TempDir() {
    static std::atomic<unsigned> counter{0};
    path_ = fs::temp_directory_path() /
            ("mf3_modcollect_test_" + std::to_string(counter++) + "_" +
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

std::string mod_json(const std::string& id, int revision = 1, bool auto_activate = false) {
  return R"({"modId":")" + id + R"(","revision":)" + std::to_string(revision) +
         (auto_activate ? R"(,"autoActivate":true)" : "") + "}";
}

// game/ and user/ under one temp dir, with the layout of build 40444.
struct Fixture {
  TempDir dir;
  [[nodiscard]] ModRoots roots() const { return {dir.path() / "game", dir.path() / "user"}; }

  void builtin(const std::string& folder, const std::string& id, const std::string& lua) const {
    dir.write("game/mods/release/" + folder + "/mod.json", mod_json(id));
    dir.write("game/mods/release/" + folder + "/content/mod.script.lua", lua);
  }
  void user(const std::string& folder, const std::string& id, const std::string& lua) const {
    dir.write("user/mods/" + folder + "/mod.json", mod_json(id));
    dir.write("user/mods/" + folder + "/content/mod.script.lua", lua);
  }
  void dlc(const std::string& folder, const std::string& id, const std::string& lua) const {
    dir.write("game/dlcs/" + folder + "/mod.json", mod_json(id, 1, true));
    dir.write("game/dlcs/" + folder + "/content/res/a.lua", lua);
  }
};

const FakeSha kSha;
const WholeFileHasher kHasher(kSha);

Hash256 manifest_hash(const Fixture& f, std::vector<ActiveMod> active) {
  const auto installed = discover_installed(f.roots());
  CollectReport report;
  const auto m = build_manifest(installed, active, kHasher, kSha, report);
  REQUIRE(m.has_value());
  const auto h = mod_manifest_hash(kSha, *m);
  REQUIRE(h.has_value());
  return *h;
}

}  // namespace

TEST_CASE("discovery finds the three roots and keys packages by modId", "[modcollect]") {
  const Fixture f;
  f.builtin("urbangames_tycoon", "urbangames_tycoon_1", "x");  // folder != modId
  f.user("my_mod", "my_mod_1", "y");
  f.dlc("pack", "pack", "z");
  f.dir.write("user/mods/texture_cache/data.bin", "cache");  // no mod.json: skipped
  const auto inst = discover_installed(f.roots());
  REQUIRE(inst.problems.empty());
  REQUIRE(inst.packages.size() == 3);
  std::vector<std::string> ids;
  for (const auto& p : inst.packages) {
    ids.push_back(p.mod_id);
  }
  REQUIRE(std::ranges::find(ids, "urbangames_tycoon_1") != ids.end());
  REQUIRE(std::ranges::find(ids, "my_mod_1") != ids.end());
  REQUIRE(std::ranges::find(ids, "pack") != ids.end());
}

TEST_CASE("discovery: missing roots and broken mod.json", "[modcollect]") {
  const TempDir d;
  REQUIRE(discover_installed({d.path() / "nope", d.path() / "nope2"}).packages.empty());
  d.write("user/mods/bad/mod.json", "{ not json");
  d.write("user/mods/good/mod.json", mod_json("good"));
  const auto inst = discover_installed({d.path() / "game", d.path() / "user"});
  REQUIRE(inst.packages.size() == 1);
  REQUIRE(inst.problems.size() == 1);
}

TEST_CASE("which files of a package count", "[modcollect]") {
  REQUIRE(is_hashed_package_file("mod.json"));
  REQUIRE(is_hashed_package_file("content/mod.script.lua"));
  REQUIRE(is_hashed_package_file("content/res/config/x.lua"));
  REQUIRE_FALSE(is_hashed_package_file("_content.json"));
  REQUIRE_FALSE(is_hashed_package_file("texture_metadata_cache.lua"));
  REQUIRE_FALSE(is_hashed_package_file("content/_content.json"));
  REQUIRE_FALSE(is_hashed_package_file("content/sub/texture_metadata_cache.lua"));
  REQUIRE_FALSE(is_hashed_package_file("_metadata/modinfo.json"));
  REQUIRE_FALSE(is_hashed_package_file("maps/x.map"));
  REQUIRE_FALSE(is_hashed_package_file("tealdef/x.d.tl"));
  REQUIRE_FALSE(is_hashed_package_file("contentx/a.lua"));
}

TEST_CASE("manifest: order comes from the active list, DLC from autoActivate", "[modcollect]") {
  const Fixture f;
  f.builtin("a", "mod_a_1", "A");
  f.user("b", "mod_b", "B");
  f.dlc("pack", "pack", "D");
  const auto inst = discover_installed(f.roots());

  CollectReport r1;
  const auto ab = build_manifest(inst, std::vector<ActiveMod>{{"mod_a_1", {}}, {"mod_b", {}}},
                                 kHasher, kSha, r1);
  REQUIRE(ab.has_value());
  REQUIRE(ab->mods.size() == 2);
  REQUIRE(ab->mods[0].id == "mod_a_1");
  REQUIRE(ab->mods[1].id == "mod_b");
  REQUIRE(ab->dlcs.size() == 1);
  REQUIRE(ab->dlcs[0].id == "pack");
  REQUIRE(ab->mods[0].files.size() == 2);
  REQUIRE(ab->mods[0].files[0].path == "content/mod.script.lua");
  REQUIRE(ab->mods[0].files[1].path == "mod.json");
  REQUIRE(ab->mods[0].files[0].size == 1);
  REQUIRE(ab->mods[0].revision == 1);

  CollectReport r2;
  const auto ba = build_manifest(inst, std::vector<ActiveMod>{{"mod_b", {}}, {"mod_a_1", {}}},
                                 kHasher, kSha, r2);
  REQUIRE(ba.has_value());
  REQUIRE(*mod_manifest_hash(kSha, *ab) != *mod_manifest_hash(kSha, *ba));

  CollectReport r3;
  const auto none = build_manifest(inst, std::vector<ActiveMod>{}, kHasher, kSha, r3);
  REQUIRE(none.has_value());
  REQUIRE(none->mods.empty());
  REQUIRE(none->dlcs.size() == 1);  // autoActivate DLC without being listed
}

TEST_CASE("manifest: a DLC listed by the save is a DLC, not a mod", "[modcollect]") {
  const Fixture f;
  f.dlc("pack", "pack", "D");
  f.builtin("a", "mod_a_1", "A");
  const auto inst = discover_installed(f.roots());
  CollectReport r;
  const auto m =
      build_manifest(inst, std::vector<ActiveMod>{{"pack", {}}, {"mod_a_1", {}}}, kHasher, kSha, r);
  REQUIRE(m.has_value());
  REQUIRE(m->mods.size() == 1);
  REQUIRE(m->dlcs.size() == 1);
}

TEST_CASE("manifest: a DLC without autoActivate counts only when listed", "[modcollect]") {
  const Fixture f;
  f.dir.write("game/dlcs/opt/mod.json", mod_json("opt"));
  f.dir.write("game/dlcs/opt/content/a.lua", "x");
  const auto inst = discover_installed(f.roots());
  CollectReport r;
  REQUIRE(build_manifest(inst, std::vector<ActiveMod>{}, kHasher, kSha, r)->dlcs.empty());
  REQUIRE(
      build_manifest(inst, std::vector<ActiveMod>{{"opt", {}}}, kHasher, kSha, r)->dlcs.size() ==
      1);
}

TEST_CASE("the digest follows content and parameters, not caches or folder names", "[modcollect]") {
  const Fixture f;
  f.builtin("a", "mod_a_1", "A");
  f.dlc("pack", "pack", "D");
  const std::vector<ActiveMod> act = {{"mod_a_1", {}}};
  const Hash256 base = manifest_hash(f, act);

  SECTION("generated caches and files outside content/ do not matter") {
    f.dir.write("game/dlcs/pack/_content.json", "changed index");
    f.dir.write("game/dlcs/pack/texture_metadata_cache.lua", "changed");
    f.dir.write("game/dlcs/pack/content/texture_metadata_cache.lua", "changed");
    f.dir.write("game/dlcs/pack/_metadata/modinfo.json", "{}");
    f.dir.write("game/dlcs/pack/maps/m.bin", "m");
    f.dir.write("user/mods/texture_cache/x.bin", "c");
    REQUIRE(manifest_hash(f, act) == base);
  }
  SECTION("content of a mod and of a DLC") {
    f.dir.write("game/mods/release/a/content/mod.script.lua", "A2");
    REQUIRE(manifest_hash(f, act) != base);
  }
  SECTION("content of a DLC") {
    f.dir.write("game/dlcs/pack/content/res/a.lua", "D2");
    REQUIRE(manifest_hash(f, act) != base);
  }
  SECTION("an extra file under content/") {
    f.dir.write("game/mods/release/a/content/extra.lua", "e");
    REQUIRE(manifest_hash(f, act) != base);
  }
  SECTION("mod.json (revision)") {
    f.dir.write("game/mods/release/a/mod.json", mod_json("mod_a_1", 2));
    REQUIRE(manifest_hash(f, act) != base);
  }
  SECTION("parameters of the save") {
    REQUIRE(manifest_hash(f, {{"mod_a_1", {1, 2, 3}}}) != base);
    REQUIRE(manifest_hash(f, {{"mod_a_1", {1, 2, 3}}}) ==
            manifest_hash(f, {{"mod_a_1", {1, 2, 3}}}));
    REQUIRE(manifest_hash(f, {{"mod_a_1", {1, 2, 4}}}) !=
            manifest_hash(f, {{"mod_a_1", {1, 2, 3}}}));
  }
}

TEST_CASE("the same packages in other places give the same digest", "[modcollect]") {
  const Fixture f1;
  const Fixture f2;
  for (const Fixture* f : {&f1, &f2}) {
    f->builtin(f == &f1 ? "x" : "other_folder", "mod_a_1", "A");
    f->dlc("pack", "pack", "D");
  }
  const std::vector<ActiveMod> act = {{"mod_a_1", {}}};
  REQUIRE(manifest_hash(f1, act) == manifest_hash(f2, act));
}

TEST_CASE("manifest: errors name the cause", "[modcollect]") {
  const Fixture f;
  f.builtin("a", "mod_a_1", "A");
  const auto inst = discover_installed(f.roots());

  SECTION("an active mod is not installed") {
    CollectReport r;
    const auto m = build_manifest(inst, std::vector<ActiveMod>{{"missing", {}}}, kHasher, kSha, r);
    REQUIRE(m.error() == Errc::NotFound);
    REQUIRE(r.problems == std::vector<std::string>{"not installed: missing"});
  }
  SECTION("duplicate in the active list") {
    CollectReport r;
    const auto m = build_manifest(inst, std::vector<ActiveMod>{{"mod_a_1", {}}, {"mod_a_1", {}}},
                                  kHasher, kSha, r);
    REQUIRE(m.error() == Errc::BadValue);
    REQUIRE(r.problems.size() == 1);
  }
  SECTION("installed twice") {
    f.user("a_copy", "mod_a_1", "A");
    const auto twice = discover_installed(f.roots());
    CollectReport r;
    const auto m = build_manifest(twice, std::vector<ActiveMod>{{"mod_a_1", {}}}, kHasher, kSha, r);
    REQUIRE(m.error() == Errc::Ambiguous);
    REQUIRE(r.problems.size() == 1);
  }
  SECTION("a DLC installed twice") {
    f.dlc("p1", "pack", "D");
    f.dir.write("user/mods/p2/mod.json", mod_json("pack", 1, true));
    const auto twice = discover_installed(f.roots());
    CollectReport r;
    REQUIRE(build_manifest(twice, std::vector<ActiveMod>{}, kHasher, kSha, r).error() ==
            Errc::Ambiguous);
  }
  SECTION("a file that is too large for the hasher") {
    const WholeFileHasher tiny(kSha, 0);
    CollectReport r;
    const auto m = build_manifest(inst, std::vector<ActiveMod>{{"mod_a_1", {}}}, tiny, kSha, r);
    REQUIRE(m.error() == Errc::TooLarge);
    REQUIRE(r.problems.size() == 1);
  }
}

TEST_CASE("whole file hasher", "[modcollect]") {
  const TempDir d;
  d.write("f.bin", "abc");
  const auto digest = kHasher.hash_file(d.path() / "f.bin");
  REQUIRE(digest.has_value());
  REQUIRE(digest->size == 3);
  const std::vector<std::uint8_t> abc = {'a', 'b', 'c'};
  REQUIRE(digest->sha256 == kSha.compute(abc));
  REQUIRE(kHasher.hash_file(d.path() / "none").error() == Errc::NotFound);
}
