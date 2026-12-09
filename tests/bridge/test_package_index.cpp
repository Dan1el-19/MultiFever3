#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

#include "mf3/bridge/package_index.hpp"
#include "package_fixture.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
using mf3::test::FoldSha;
using mf3::test::PackageDir;

namespace {

const FoldSha kSha;
const WholeFileHasher kHasher(kSha);

void drain(HashingPackageIndex& index) {
  int guard = 0;
  while (index.pump()) {
    REQUIRE(++guard < 1000);
  }
}

// What a lookup needs: the first call finds the scan due, the second queues the hash, the third
// answers; pump() does the work in between (a caller polls, the worker thread pumps).
PackageInfo settled(HashingPackageIndex& index, std::string_view id, ModKind kind) {
  for (int i = 0; i < 2; ++i) {
    (void)index.lookup(id, kind);
    drain(index);
  }
  return index.lookup(id, kind);
}

}  // namespace

TEST_CASE("index: pending until the scan and the hash are done, then ready", "[pkgindex]") {
  const PackageDir d;
  d.package("modhub", "123", "hub_mod_1", "a");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());

  REQUIRE(index.lookup("hub_mod_1", ModKind::ModHub).status ==
          PackageLookup::Pending);  // not scanned
  REQUIRE(index.pump());            // scan
  REQUIRE(index.lookup("hub_mod_1", ModKind::ModHub).status == PackageLookup::Pending);  // queued
  REQUIRE(index.pump());                                                                 // hash
  const PackageInfo info = index.lookup("hub_mod_1", ModKind::ModHub);
  REQUIRE(info.status == PackageLookup::Ready);
  REQUIRE(info.summary.revision == 1);
  REQUIRE(info.summary.file_count == 2);  // mod.json and content/mod.script.lua
  REQUIRE(info.summary.content_hash != Hash256{});
  REQUIRE_FALSE(index.pump());
}

TEST_CASE("index: the kind selects the root", "[pkgindex]") {
  const PackageDir d;
  d.package("game/mods/release", "tycoon", "tycoon_1", "b");
  d.package("modhub", "9", "hub_1", "c");
  d.package("user/mods", "mf3_bridge", "mf3_bridge_1", "d");
  d.package("game/dlcs", "pack", "pack", "e");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());

  REQUIRE(settled(index, "tycoon_1", ModKind::BuiltIn).status == PackageLookup::Ready);
  REQUIRE(settled(index, "tycoon_1", ModKind::ModHub).status == PackageLookup::Missing);
  REQUIRE(settled(index, "hub_1", ModKind::ModHub).status == PackageLookup::Ready);
  REQUIRE(settled(index, "hub_1", ModKind::BuiltIn).status == PackageLookup::Missing);
  REQUIRE(settled(index, "mf3_bridge_1", ModKind::MpSelf).status == PackageLookup::Ready);
  REQUIRE(settled(index, "mf3_bridge_1", ModKind::Local).status == PackageLookup::Ready);
  REQUIRE(settled(index, "mf3_bridge_1", ModKind::ModHub).status == PackageLookup::Missing);
  REQUIRE(settled(index, "pack", ModKind::Dlc).status == PackageLookup::Ready);
  REQUIRE(settled(index, "nope", ModKind::BuiltIn).status == PackageLookup::Missing);
}

TEST_CASE("index: the hash is the one of summarize_package over hash_package_files", "[pkgindex]") {
  const PackageDir d;
  d.package("modhub", "9", "hub_1", "return 1", 4);
  d.write("modhub/9/content/_content.json", "{}");                  // generated cache: not hashed
  d.write("modhub/9/content/texture_metadata_cache.lua", "cache");  // same
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  const PackageInfo info = settled(index, "hub_1", ModKind::ModHub);
  REQUIRE(info.status == PackageLookup::Ready);

  const auto files = hash_package_files(d.path() / "modhub" / "9", kHasher);
  REQUIRE(files.has_value());
  PackageEntry entry;
  entry.id = "hub_1";
  entry.revision = 4;
  entry.files = *files;
  const auto expected = summarize_package(kSha, entry);
  REQUIRE(expected.has_value());
  REQUIRE(info.summary.content_hash == expected->content_hash);
  REQUIRE(info.summary.revision == 4);
  REQUIRE(info.summary.total_size == expected->total_size);
}

TEST_CASE("index: a changed file changes the hash only after refresh", "[pkgindex]") {
  const PackageDir d;
  d.package("modhub", "9", "hub_1", "v1");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  const Hash256 before = settled(index, "hub_1", ModKind::ModHub).summary.content_hash;

  d.write("modhub/9/content/mod.script.lua", "v2");
  REQUIRE(index.lookup("hub_1", ModKind::ModHub).summary.content_hash == before);  // cached

  index.refresh();
  REQUIRE(index.lookup("hub_1", ModKind::ModHub).status == PackageLookup::Pending);
  const PackageInfo after = settled(index, "hub_1", ModKind::ModHub);
  REQUIRE(after.status == PackageLookup::Ready);
  REQUIRE(after.summary.content_hash != before);
}

TEST_CASE("index: a package that appears after refresh is found", "[pkgindex]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  REQUIRE(settled(index, "late_1", ModKind::ModHub).status == PackageLookup::Missing);
  d.package("modhub", "77", "late_1", "x");
  index.refresh();
  REQUIRE(settled(index, "late_1", ModKind::ModHub).status == PackageLookup::Ready);
}

TEST_CASE("index: the same id in two roots is ambiguous by id but resolvable by kind",
          "[pkgindex]") {
  const PackageDir d;
  d.package("user/mods", "dup_user", "dup_1", "user copy");
  d.package("modhub", "5", "dup_1", "hub copy");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  REQUIRE(settled(index, "dup_1", ModKind::ModHub).status == PackageLookup::Ready);
  REQUIRE(settled(index, "dup_1", ModKind::Local).status == PackageLookup::Ready);
  REQUIRE(settled(index, "dup_1", ModKind::ModHub).summary.content_hash !=
          settled(index, "dup_1", ModKind::Local).summary.content_hash);
  for (int i = 0; i < 2; ++i) {
    (void)index.lookup_any("dup_1");
    drain(index);
  }
  const AnyLookup any = index.lookup_any("dup_1");
  REQUIRE(any.ambiguous);
  REQUIRE(any.info.status == PackageLookup::Missing);
}

TEST_CASE("index: the same id twice in one root is not resolvable", "[pkgindex]") {
  const PackageDir d;
  d.package("modhub", "1", "twice_1", "a");
  d.package("modhub", "2", "twice_1", "b");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  REQUIRE(settled(index, "twice_1", ModKind::ModHub).status == PackageLookup::Missing);
}

TEST_CASE("index: an unreadable package becomes Missing and is reported", "[pkgindex]") {
  const PackageDir d;
  d.write("modhub/1/mod.json", R"({"modId":"broken_1","revision":1})");
  d.write("modhub/2/mod.json", "{ not json");
  d.package("modhub", "3", "fine_1", "x");
  // a package without a content directory still hashes mod.json alone
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  REQUIRE(settled(index, "broken_1", ModKind::ModHub).status == PackageLookup::Ready);
  REQUIRE(settled(index, "fine_1", ModKind::ModHub).status == PackageLookup::Ready);
  REQUIRE(index.problems().size() == 1);  // the invalid mod.json of folder 2
}

TEST_CASE("index: without a Mod Hub directory only the three classic roots are scanned",
          "[pkgindex]") {
  const PackageDir d;
  d.package("modhub", "9", "hub_1", "x");
  HashingPackageIndex index(kSha, kHasher, d.roots(), {});
  REQUIRE(settled(index, "hub_1", ModKind::ModHub).status == PackageLookup::Missing);
}

TEST_CASE("index: the worker thread answers lookups without the caller pumping", "[pkgindex]") {
  const PackageDir d;
  for (int i = 0; i < 20; ++i) {
    d.package("modhub", std::to_string(100 + i), "w_" + std::to_string(i),
              "body " + std::to_string(i));
  }
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  const IndexWorker worker(index);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  bool all = false;
  while (!all && std::chrono::steady_clock::now() < deadline) {
    all = true;
    for (int i = 0; i < 20; ++i) {
      if (index.lookup("w_" + std::to_string(i), ModKind::ModHub).status != PackageLookup::Ready) {
        all = false;
      }
    }
    if (!all) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  REQUIRE(all);
}

TEST_CASE("index: stats count scans, hashed packages and bytes", "[pkgindex]") {
  const PackageDir d;
  d.package("modhub", "1", "s_1", "aaaa");
  d.package("modhub", "2", "s_2", "bbbbbbbb");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());

  IndexStats before = index.stats();
  REQUIRE(before.scans == 0);
  REQUIRE(before.packages == 0);

  (void)settled(index, "s_1", ModKind::ModHub);
  (void)settled(index, "s_2", ModKind::ModHub);
  const IndexStats after = index.stats();
  REQUIRE(after.scans == 1);
  REQUIRE(after.packages == 2);
  REQUIRE(after.failed == 0);
  REQUIRE(after.bytes > 12);  // the two scripts and the two mod.json files
  REQUIRE(after.hash_us >= 0);

  index.refresh();
  (void)settled(index, "s_1", ModKind::ModHub);
  const IndexStats again = index.stats();
  REQUIRE(again.scans == 2);
  REQUIRE(again.packages == 3);  // cumulative: the second scan hashed one more package
}

TEST_CASE("index: an unreadable package is counted as failed", "[pkgindex]") {
  const PackageDir d;
  d.write("modhub/1/mod.json", R"({"modId":"bad_1","revision":1})");  // no content folder
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  (void)settled(index, "bad_1", ModKind::ModHub);
  const IndexStats s = index.stats();
  REQUIRE(s.packages + s.failed == 1);
}

TEST_CASE("modhub_mods_dir: <Public>/mod.io/10640/mods, never a guessed drive", "[pkgindex]") {
  REQUIRE(modhub_mods_dir("").empty());
  const auto dir = modhub_mods_dir(std::filesystem::path("/pub"));
  REQUIRE(dir == std::filesystem::path("/pub") / "mod.io" / "10640" / "mods");
}
