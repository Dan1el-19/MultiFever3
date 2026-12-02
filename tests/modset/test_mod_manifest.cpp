#include <catch2/catch_test_macros.hpp>
#include <memory>

#include "../support/buffered_sha256_stream.hpp"
#include "mf3/core/modset/mod_manifest.hpp"

using namespace mf3::core;

namespace {

Hash256 filled(std::uint8_t v) {
  Hash256 h{};
  h.fill(v);
  return h;
}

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

PackageEntry pkg(std::string id, std::uint32_t rev = 1, std::uint8_t seed = 1) {
  PackageEntry p;
  p.id = std::move(id);
  p.revision = rev;
  p.files.push_back({"mod.json", 100U + seed, filled(seed)});
  p.files.push_back(
      {"content/mod.script.lua", 200U + seed, filled(static_cast<std::uint8_t>(seed + 1))});
  return p;
}

ModSetManifest base() {
  ModSetManifest m;
  m.mods = {pkg("alpha", 1, 1), pkg("beta", 2, 5)};
  m.dlcs = {pkg("dlc_one", 1, 9), pkg("dlc_two", 1, 11)};
  return m;
}

Hash256 hash_of(const ModSetManifest& m) {
  const FakeSha sha;
  const auto h = mod_manifest_hash(sha, m);
  REQUIRE(h.has_value());
  return *h;
}

}  // namespace

TEST_CASE("manifest hash is stable for the same manifest", "[modset]") {
  REQUIRE(hash_of(base()) == hash_of(base()));
}

TEST_CASE("load order of mods is part of the digest", "[modset]") {
  auto swapped = base();
  std::swap(swapped.mods[0], swapped.mods[1]);
  REQUIRE(hash_of(base()) != hash_of(swapped));
}

TEST_CASE("order of DLC and of files does not matter", "[modset]") {
  auto m = base();
  std::swap(m.dlcs[0], m.dlcs[1]);
  std::swap(m.mods[0].files[0], m.mods[0].files[1]);
  REQUIRE(hash_of(base()) == hash_of(m));
}

TEST_CASE("every field is covered", "[modset]") {
  const Hash256 ref = hash_of(base());
  SECTION("revision") {
    auto m = base();
    m.mods[1].revision = 3;
    REQUIRE(hash_of(m) != ref);
  }
  SECTION("params") {
    auto m = base();
    m.mods[0].params_sha256 = filled(7);
    REQUIRE(hash_of(m) != ref);
  }
  SECTION("file content, size and name") {
    auto c = base();
    c.mods[0].files[0].content_sha256 = filled(0x40);
    REQUIRE(hash_of(c) != ref);
    auto s = base();
    s.mods[0].files[0].size += 1;
    REQUIRE(hash_of(s) != ref);
    auto n = base();
    n.mods[0].files[0].path = "other.json";
    REQUIRE(hash_of(n) != ref);
  }
  SECTION("mod id") {
    auto m = base();
    m.mods[0].id = "alpha2";
    REQUIRE(hash_of(m) != ref);
  }
  SECTION("an added or removed mod") {
    auto added = base();
    added.mods.push_back(pkg("gamma"));
    REQUIRE(hash_of(added) != ref);
    auto removed = base();
    removed.mods.pop_back();
    REQUIRE(hash_of(removed) != ref);
  }
  SECTION("an added or removed DLC") {
    auto added = base();
    added.dlcs.push_back(pkg("dlc_three"));
    REQUIRE(hash_of(added) != ref);
    auto removed = base();
    removed.dlcs.pop_back();
    REQUIRE(hash_of(removed) != ref);
  }
  SECTION("DLC content") {
    auto m = base();
    m.dlcs[0].files[1].content_sha256 = filled(0x55);
    REQUIRE(hash_of(m) != ref);
  }
}

TEST_CASE("a package is not interchangeable between mods and DLC", "[modset]") {
  ModSetManifest as_mod;
  as_mod.mods = {pkg("x")};
  ModSetManifest as_dlc;
  as_dlc.dlcs = {pkg("x")};
  REQUIRE(hash_of(as_mod) != hash_of(as_dlc));
}

TEST_CASE("an empty manifest is valid", "[modset]") {
  const ModSetManifest empty;
  REQUIRE(mod_manifest_hash(FakeSha{}, empty).has_value());
  REQUIRE(hash_of(empty) != hash_of(base()));
}

TEST_CASE("the canonical bytes are frozen (golden)", "[modset]") {
  ModSetManifest m;
  PackageEntry mod;
  mod.id = "ab";
  mod.revision = 0x01020304U;
  mod.files.push_back({"b.lua", 5, filled(0xBB)});
  mod.files.push_back({"a.lua", 0x0102030405060708ULL, filled(0xAA)});
  m.mods = {mod};
  PackageEntry dlc;
  dlc.id = "d";
  m.dlcs = {dlc};

  const auto bytes = canonical_mod_manifest(m);
  REQUIRE(bytes.has_value());

  Bytes expected = {'M', 'F', '3', 'M', 'S', 'E', 'T', 0,  // magic
                    2,   0,   0,   0,                      // format
                    1,   0,   0,   0,                      // mod count
                    2,   0,   'a', 'b',                    // id
                    4,   3,   2,   1,                      // revision
                    0,   0,   0,   0,   0,   0,   0,   0,  // params (zero)
                    0,   0,   0,   0,   0,   0,   0,   0, 0, 0, 0, 0, 0, 0,
                    0,   0,   0,   0,   0,   0,   0,   0, 0, 0, 2, 0, 0, 0,  // file count
                    5,   0,   'a', '.', 'l', 'u', 'a',                       // sorted: a.lua first
                    8,   7,   6,   5,   4,   3,   2,   1};
  expected.insert(expected.end(), 32, 0xAA);
  const Bytes tail1 = {5, 0, 'b', '.', 'l', 'u', 'a', 5, 0, 0, 0, 0, 0, 0, 0};
  expected.insert(expected.end(), tail1.begin(), tail1.end());
  expected.insert(expected.end(), 32, 0xBB);
  const Bytes dlc_part = {1, 0, 0,   0,   // dlc count
                          1, 0, 'd',      // id
                          0, 0, 0,   0};  // revision
  expected.insert(expected.end(), dlc_part.begin(), dlc_part.end());
  expected.insert(expected.end(), 32, 0);  // params
  const Bytes no_files = {0, 0, 0, 0};
  expected.insert(expected.end(), no_files.begin(), no_files.end());
  REQUIRE(*bytes == expected);
}

TEST_CASE("invalid manifests are rejected", "[modset]") {
  const FakeSha sha;
  SECTION("duplicate mod id") {
    auto m = base();
    m.mods.push_back(pkg("alpha"));
    REQUIRE(mod_manifest_hash(sha, m).error() == Errc::BadValue);
  }
  SECTION("duplicate DLC id") {
    auto m = base();
    m.dlcs.push_back(pkg("dlc_one"));
    REQUIRE(mod_manifest_hash(sha, m).error() == Errc::BadValue);
  }
  SECTION("empty id") {
    auto m = base();
    m.mods[0].id.clear();
    REQUIRE(mod_manifest_hash(sha, m).error() == Errc::BadValue);
    auto d = base();
    d.dlcs[0].id.clear();
    REQUIRE(mod_manifest_hash(sha, d).error() == Errc::BadValue);
  }
  SECTION("duplicate file path") {
    auto m = base();
    m.mods[0].files.push_back(m.mods[0].files[0]);
    REQUIRE(mod_manifest_hash(sha, m).error() == Errc::BadValue);
  }
  SECTION("malformed file path") {
    for (const char* bad : {"", "/abs.lua", "dir/", "a//b.lua", "./a.lua", "a/../b.lua", "..",
                            "a\\b.lua", "C:/a.lua", "a:b.lua"}) {
      auto m = base();
      m.mods[0].files[0].path = bad;
      REQUIRE(mod_manifest_hash(sha, m).error() == Errc::BadValue);
    }
  }
  SECTION("id too long for a string field") {
    auto m = base();
    m.mods[0].id.assign(70000, 'x');
    REQUIRE(mod_manifest_hash(sha, m).error() == Errc::TooLarge);
  }
}

TEST_CASE("package path validation", "[modset]") {
  REQUIRE(is_valid_package_path("mod.json"));
  REQUIRE(is_valid_package_path("content/res/config/a.lua"));
  REQUIRE(is_valid_package_path("..a/.b"));
  REQUIRE_FALSE(is_valid_package_path("a/./b"));
  REQUIRE_FALSE(is_valid_package_path("a/b/"));
}
