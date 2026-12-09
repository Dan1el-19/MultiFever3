#include <catch2/catch_test_macros.hpp>

#include "mf3/core/modset/mod_sync.hpp"
#include "mod_sync_fixture.hpp"

using namespace mf3::core;
using mf3::test::FakeSha;
using mf3::test::filled;
using mf3::test::MapIndex;
using mf3::test::package;

namespace {

HostMod hub(std::string id, std::string hub_id) {
  return HostMod{std::move(id), ModKind::ModHub, std::move(hub_id)};
}

void fill_installed(MapIndex& index) {
  index.add(package("mf3_bridge_1", 1, 1));
  index.add(package("urbangames_no_costs_1", 1, 2));
  index.add(package("budok_capacity_1", 3, 3));
  index.add(package("zeta_trains_1", 1, 4));
  index.add(package("urbangames_deluxe_upgrade_pack", 1, 5));
  index.add(package("urbangames_preorder_pack", 2, 6));
}

HostManifestRequest request() {
  HostManifestRequest r;
  r.mp_version = "0.1.0";
  r.mods = {
      HostMod{"mf3_bridge_1", ModKind::MpSelf, ""},
      HostMod{"urbangames_no_costs_1", ModKind::BuiltIn, "BuiltInMods,release/urbangames_no_costs"},
      hub("zeta_trains_1", "7000001"), hub("budok_capacity_1", "6422905")};
  r.dlcs = {"urbangames_preorder_pack", "urbangames_deluxe_upgrade_pack"};
  r.mod_params = {SyncModParams{"budok_capacity_1", {{"monorailCapacity", 16}, {"busCapacity", 3}}},
                  SyncModParams{"", {{"map.size", 2}}}};
  return r;
}

}  // namespace

TEST_CASE("package summary: file order does not matter, content does", "[modsync]") {
  const FakeSha sha;
  PackageEntry a = package("a", 1, 1);
  PackageEntry b = a;
  std::swap(b.files[0], b.files[1]);
  const auto sa = summarize_package(sha, a);
  const auto sb = summarize_package(sha, b);
  REQUIRE(sa.has_value());
  REQUIRE(sb.has_value());
  CHECK(sa->content_hash == sb->content_hash);
  CHECK(sa->file_count == 2);
  CHECK(sa->total_size == 101U + 201U);
  CHECK(sa->revision == 1);

  PackageEntry changed = a;
  changed.files[1].content_sha256 = filled(99);
  CHECK(summarize_package(sha, changed)->content_hash != sa->content_hash);

  PackageEntry resized = a;
  resized.files[0].size += 1;
  CHECK(summarize_package(sha, resized)->content_hash != sa->content_hash);

  PackageEntry renamed = a;
  renamed.files[0].path = "mod2.json";
  CHECK(summarize_package(sha, renamed)->content_hash != sa->content_hash);
}

TEST_CASE("package summary: the mod id and the revision are not part of the content hash",
          "[modsync]") {
  const FakeSha sha;
  PackageEntry a = package("a", 1, 1);
  PackageEntry b = package("b", 7, 1);
  CHECK(summarize_package(sha, a)->content_hash == summarize_package(sha, b)->content_hash);
  CHECK(summarize_package(sha, b)->revision == 7);
}

TEST_CASE("package summary: invalid and duplicate paths are rejected", "[modsync]") {
  const FakeSha sha;
  PackageEntry bad = package("a", 1, 1);
  bad.files.push_back({"../evil", 1, filled(1)});
  REQUIRE_FALSE(summarize_package(sha, bad).has_value());
  CHECK(summarize_package(sha, bad).error() == Errc::BadValue);

  PackageEntry dup = package("a", 1, 1);
  dup.files.push_back(dup.files[0]);
  CHECK(summarize_package(sha, dup).error() == Errc::BadValue);
}

TEST_CASE("modhub id parsing", "[modsync]") {
  CHECK(parse_modhub_id("6422905") == 6422905U);
  CHECK(parse_modhub_id("9223372036854775807") == 9223372036854775807ULL);
  CHECK_FALSE(parse_modhub_id("").has_value());
  CHECK_FALSE(parse_modhub_id("0").has_value());
  CHECK_FALSE(parse_modhub_id("007").has_value());
  CHECK_FALSE(parse_modhub_id("-5").has_value());
  CHECK_FALSE(parse_modhub_id("12a").has_value());
  CHECK_FALSE(parse_modhub_id("9223372036854775808").has_value());
  CHECK_FALSE(parse_modhub_id("99999999999999999999").has_value());
  CHECK_FALSE(parse_modhub_id("BuiltInMods,release/x").has_value());
}

TEST_CASE("host build: load order is kept, the rest is canonical", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  const BuildOutcome out = build_host_manifest(sha, index, request());
  REQUIRE(out.ok());
  const ModSyncManifest& m = out.manifest;

  REQUIRE(m.mods.size() == 4);
  CHECK(m.mods[0].id == "mf3_bridge_1");
  CHECK(m.mods[1].id == "urbangames_no_costs_1");
  CHECK(m.mods[2].id == "zeta_trains_1");  // not alphabetical: the load order of the save
  CHECK(m.mods[3].id == "budok_capacity_1");
  CHECK(m.mods[2].kind == ModKind::ModHub);
  CHECK(m.mods[2].modhub_mod_id == 7000001U);
  CHECK(m.mods[1].modhub_mod_id == 0);  // the game's composite string of a built-in mod is ignored
  CHECK(m.mods[3].revision == 3);
  CHECK(m.mods[3].file_count == 2);
  CHECK(m.mods[3].total_size == 103U + 203U);

  REQUIRE(m.dlcs.size() == 2);
  CHECK(m.dlcs[0].id == "urbangames_deluxe_upgrade_pack");
  CHECK(m.dlcs[1].id == "urbangames_preorder_pack");
  CHECK(m.dlcs[1].revision == 2);

  REQUIRE(m.mod_params.size() == 2);
  CHECK(m.mod_params[0].mod_id.empty());  // the base game key sorts first
  CHECK(m.mod_params[1].values[0].first == "busCapacity");
  CHECK(m.mod_params[1].values[1].second == 16);

  CHECK(m.mp_version == "0.1.0");
  CHECK(m.mp_digest == mp_self_digest(sha, m.mods));
  CHECK(validate_manifest(m).has_value());
}

TEST_CASE("host build is deterministic and follows the content", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  const BuildOutcome a = build_host_manifest(sha, index, request());
  const BuildOutcome b = build_host_manifest(sha, index, request());
  REQUIRE(a.ok());
  CHECK(a.manifest.mods[2].content_hash == b.manifest.mods[2].content_hash);

  index.add(package("zeta_trains_1", 1, 44));  // a file of a mod changed
  const BuildOutcome c = build_host_manifest(sha, index, request());
  REQUIRE(c.ok());
  CHECK(c.manifest.mods[2].content_hash != a.manifest.mods[2].content_hash);
  CHECK(c.manifest.mods[3].content_hash == a.manifest.mods[3].content_hash);
}

TEST_CASE("the MF3 digest covers only the MpSelf mods and ignores their position", "[modsync]") {
  const FakeSha sha;
  SyncMod a;
  a.id = "mf3_a";
  a.kind = ModKind::MpSelf;
  a.content_hash = filled(1);
  SyncMod b = a;
  b.id = "mf3_b";
  b.content_hash = filled(2);
  SyncMod other;
  other.id = "other";
  other.kind = ModKind::ModHub;
  other.content_hash = filled(3);

  const std::vector<SyncMod> one = {a, other, b};
  const std::vector<SyncMod> two = {b, a};
  CHECK(mp_self_digest(sha, one) == mp_self_digest(sha, two));

  SyncMod changed = b;
  changed.content_hash = filled(9);
  const std::vector<SyncMod> three = {a, changed};
  CHECK(mp_self_digest(sha, one) != mp_self_digest(sha, three));
}

TEST_CASE("host build: a local mod blocks the lobby (v1)", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  index.add(package("my_local_mod_1", 1, 8));
  HostManifestRequest r = request();
  r.mods.push_back(HostMod{"my_local_mod_1", ModKind::Local, ""});
  const BuildOutcome out = build_host_manifest(sha, index, r);
  CHECK_FALSE(out.ok());
  REQUIRE(out.blockers.size() == 1);
  CHECK(out.blockers[0].code == SyncError::HostUnsupportedLocalMod);
  CHECK(out.blockers[0].mod_id == "my_local_mod_1");
}

TEST_CASE("host build: every blocker is reported, not only the first", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  index.add(package("l1", 1, 8));
  index.add(package("l2", 1, 9));
  HostManifestRequest r = request();
  r.mods.push_back(HostMod{"l1", ModKind::Local, ""});
  r.mods.push_back(HostMod{"l2", ModKind::Local, ""});
  r.mods.push_back(hub("not_installed", "123"));
  r.dlcs.push_back("dlc_not_installed");
  const BuildOutcome out = build_host_manifest(sha, index, r);
  REQUIRE(out.blockers.size() == 4);
  CHECK(out.blockers[0] == SyncIssue{SyncError::HostUnsupportedLocalMod, "l1", 0});
  CHECK(out.blockers[1] == SyncIssue{SyncError::HostUnsupportedLocalMod, "l2", 0});
  CHECK(out.blockers[2] == SyncIssue{SyncError::HostModMissing, "not_installed", 0});
  CHECK(out.blockers[3] == SyncIssue{SyncError::HostModMissing, "dlc_not_installed", 0});
}

TEST_CASE("host build: invalid input", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  const auto build_with = [&](const HostMod& extra) {
    HostManifestRequest r = request();
    r.mods.push_back(extra);
    return build_host_manifest(sha, index, r);
  };
  CHECK(build_with(hub("budok_capacity_1", "6422905")).blockers[0].code ==
        SyncError::ManifestInvalid);  // duplicate id
  CHECK(build_with(hub("zeta_trains_2", "notanumber")).blockers[0].code ==
        SyncError::ManifestInvalid);
  CHECK(build_with(hub("zeta_trains_2", "")).blockers[0].code == SyncError::ManifestInvalid);
  CHECK(build_with(HostMod{"", ModKind::BuiltIn, ""}).blockers[0].code ==
        SyncError::ManifestInvalid);
  CHECK(build_with(HostMod{"urbangames_preorder_pack", ModKind::Dlc, ""}).blockers[0].code ==
        SyncError::ManifestInvalid);

  HostManifestRequest dup_dlc = request();
  dup_dlc.dlcs.push_back("urbangames_preorder_pack");
  CHECK(build_host_manifest(sha, index, dup_dlc).blockers[0].code == SyncError::ManifestInvalid);
}

TEST_CASE("host build: a hash that is not ready yet is pending, not an error", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  index.set_pending("zeta_trains_1", true);
  BuildOutcome out = build_host_manifest(sha, index, request());
  CHECK(out.pending);
  CHECK(out.blockers.empty());
  CHECK_FALSE(out.ok());

  index.set_pending("zeta_trains_1", false);
  out = build_host_manifest(sha, index, request());
  CHECK(out.ok());
}

TEST_CASE("host build: a zero hash from the index is refused", "[modsync]") {
  class ZeroIndex final : public IPackageIndex {
   public:
    [[nodiscard]] PackageInfo lookup(std::string_view, ModKind) const override {
      PackageInfo p;
      p.status = PackageLookup::Ready;  // content_hash stays all zero
      return p;
    }
  };
  const FakeSha sha;
  const ZeroIndex index;
  HostManifestRequest r;
  r.mods = {hub("a", "1")};
  const BuildOutcome out = build_host_manifest(sha, index, r);
  REQUIRE(out.blockers.size() == 1);
  CHECK(out.blockers[0].code == SyncError::ManifestInvalid);
}

TEST_CASE("validate_manifest rules", "[modsync]") {
  const FakeSha sha;
  MapIndex index;
  fill_installed(index);
  const ModSyncManifest good = build_host_manifest(sha, index, request()).manifest;
  REQUIRE(validate_manifest(good).has_value());

  const auto bad = [&](auto&& mutate) {
    ModSyncManifest m = good;
    mutate(m);
    return validate_manifest(m).has_value();
  };
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mods[1].id = m.mods[0].id; }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mods[0].id.clear(); }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mods[2].modhub_mod_id = 0; }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mods[1].modhub_mod_id = 5; }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mods[1].kind = ModKind::Dlc; }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mods[1].content_hash = Hash256{}; }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { std::swap(m.dlcs[0], m.dlcs[1]); }));
  CHECK_FALSE(
      bad([](ModSyncManifest& m) { m.mod_params[1].values.push_back(m.mod_params[1].values[0]); }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { std::swap(m.mod_params[0], m.mod_params[1]); }));
  CHECK_FALSE(bad([](ModSyncManifest& m) { m.mp_version.assign(300, 'x'); }));
  CHECK(bad([](ModSyncManifest& m) {
    m.mods[1].kind = ModKind::Local;
    m.mods[1].content_hash = Hash256{};
  }));
}
