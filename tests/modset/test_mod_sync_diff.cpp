#include <catch2/catch_test_macros.hpp>

#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/modset/mod_sync_codec.hpp"
#include "mod_sync_fixture.hpp"

using namespace mf3::core;
using mf3::test::FakeSha;
using mf3::test::filled;
using mf3::test::MapIndex;
using mf3::test::package;

namespace {

// The host: three MF3 mods are one MpSelf entry here, plus a built-in mod, two Mod Hub mods and a
// DLC.
void fill_host_disk(MapIndex& index) {
  index.add(package("mf3_bridge_1", 1, 1));
  index.add(package("urbangames_no_costs_1", 1, 2));
  index.add(package("alpha_1", 4, 3));
  index.add(package("beta_1", 2, 4));
  index.add(package("urbangames_preorder_pack", 1, 5));
}

HostManifestRequest host_request() {
  HostManifestRequest r;
  r.mp_version = "0.1.0";
  r.mods = {HostMod{"mf3_bridge_1", ModKind::MpSelf, ""},
            HostMod{"urbangames_no_costs_1", ModKind::BuiltIn, ""},
            HostMod{"alpha_1", ModKind::ModHub, "1000001"},
            HostMod{"beta_1", ModKind::ModHub, "1000002"}};
  r.dlcs = {"urbangames_preorder_pack"};
  r.mod_params = {SyncModParams{"alpha_1", {{"speed", 2}}}};
  return r;
}

ModSyncManifest host_manifest() {
  const FakeSha sha;
  MapIndex index;
  fill_host_disk(index);
  const BuildOutcome out = build_host_manifest(sha, index, host_request());
  REQUIRE(out.ok());
  return out.manifest;
}

// A join whose installation equals the host's.
LocalInventory matching_join(const ModSyncManifest& m) {
  LocalInventory l;
  l.modhub_logged_in = true;
  l.mp_version = m.mp_version;
  l.mp_digest = m.mp_digest;
  for (const SyncMod& mod : m.mods) {
    l.mods.push_back(LocalMod{mod.id,
                              mod.kind == ModKind::ModHub    ? "mod.io"
                              : mod.kind == ModKind::BuiltIn ? "BuiltInMods"
                                                             : "UserMods",
                              mod.revision, mod.content_hash});
  }
  for (const SyncDlc& d : m.dlcs) {
    l.dlcs.push_back(d.id);
  }
  return l;
}

LocalMod* find(LocalInventory& l, const std::string& id) {
  for (LocalMod& m : l.mods) {
    if (m.id == id) {
      return &m;
    }
  }
  return nullptr;
}

const DiffEntry* entry(const ModSyncDiff& d, const std::string& id) {
  for (const DiffEntry& e : d.entries) {
    if (e.id == id) {
      return &e;
    }
  }
  return nullptr;
}

bool has_issue(const ModSyncDiff& d, SyncError code, const std::string& id = "") {
  for (const SyncIssue& i : d.issues) {
    if (i.code == code && i.mod_id == id) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST_CASE("diff: an identical installation is ready", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  const ModSyncDiff d = diff_manifest(m, matching_join(m));
  CHECK(d.ready);
  CHECK(d.issues.empty());
  CHECK(d.downloads.empty());
  CHECK_FALSE(d.pending);
  REQUIRE(d.entries.size() == 1 + 1 + 4);  // MF3, one DLC, four mods
  for (const DiffEntry& e : d.entries) {
    CHECK((e.state == EntryState::Match || e.state == EntryState::DlcOk));
  }
}

TEST_CASE("diff: a missing Mod Hub mod is a download, and needs a Mod Hub login", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  std::erase_if(l.mods, [](const LocalMod& x) { return x.id == "beta_1"; });

  ModSyncDiff d = diff_manifest(m, l);
  CHECK_FALSE(d.ready);
  CHECK(d.issues.empty());
  REQUIRE(d.downloads.size() == 1);
  CHECK(d.downloads[0].id == "beta_1");
  CHECK(d.downloads[0].modhub_mod_id == 1000002U);
  CHECK(d.downloads[0].total_size == 104U + 204U);
  CHECK(entry(d, "beta_1")->state == EntryState::MissingModHub);

  l.modhub_logged_in = false;
  d = diff_manifest(m, l);
  REQUIRE(d.issues.size() == 1);
  CHECK(d.issues[0].code == SyncError::ModhubNotLoggedIn);
  CHECK(d.issues[0].count == 1);
}

TEST_CASE("diff: downloads keep the load order of the host", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  l.mods.clear();
  l.mods.push_back(LocalMod{"mf3_bridge_1", "UserMods", 1, m.mods[0].content_hash});
  l.mods.push_back(LocalMod{"urbangames_no_costs_1", "BuiltInMods", 1, m.mods[1].content_hash});
  const ModSyncDiff d = diff_manifest(m, l);
  REQUIRE(d.downloads.size() == 2);
  CHECK(d.downloads[0].id == "alpha_1");
  CHECK(d.downloads[1].id == "beta_1");
}

TEST_CASE("diff: different content is blocked, unless this lobby just downloaded it", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  find(l, "alpha_1")->content_hash = filled(77);

  ModSyncDiff d = diff_manifest(m, l);
  CHECK_FALSE(d.ready);
  CHECK(entry(d, "alpha_1")->state == EntryState::HashMismatch);
  CHECK(has_issue(d, SyncError::HashMismatch, "alpha_1"));

  DiffOptions options;
  options.downloaded = {"alpha_1"};
  d = diff_manifest(m, l, options);
  CHECK(entry(d, "alpha_1")->state == EntryState::HostOutdatedMod);
  CHECK(has_issue(d, SyncError::HostOutdatedMod, "alpha_1"));
}

TEST_CASE("diff: a local copy of a Mod Hub mod shadows it", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  for (const char* source : {"StagingArea", "UserMods"}) {
    LocalInventory l = matching_join(m);
    find(l, "beta_1")->source = source;
    const ModSyncDiff d = diff_manifest(m, l);
    CHECK(entry(d, "beta_1")->state == EntryState::StagingOverride);
    CHECK(has_issue(d, SyncError::StagingOverride, "beta_1"));
    CHECK_FALSE(d.ready);
  }
}

TEST_CASE("diff: a hash that is not computed yet is pending", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  find(l, "alpha_1")->content_hash.reset();
  ModSyncDiff d = diff_manifest(m, l);
  CHECK(d.pending);
  CHECK_FALSE(d.ready);
  CHECK(d.issues.empty());
  CHECK(entry(d, "alpha_1")->state == EntryState::Pending);

  find(l, "alpha_1")->content_hash = m.mods[2].content_hash;
  CHECK(diff_manifest(m, l).ready);

  l.mp_digest.reset();
  d = diff_manifest(m, l);
  CHECK(d.pending);
  CHECK(entry(d, "mf3")->state == EntryState::Pending);
}

TEST_CASE("diff: built-in mods and DLC cannot be downloaded", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  std::erase_if(l.mods, [](const LocalMod& x) { return x.id == "urbangames_no_costs_1"; });
  l.dlcs.clear();
  const ModSyncDiff d = diff_manifest(m, l);
  CHECK(entry(d, "urbangames_no_costs_1")->state == EntryState::MissingBuiltIn);
  CHECK(has_issue(d, SyncError::MissingBuiltIn, "urbangames_no_costs_1"));
  CHECK(entry(d, "urbangames_preorder_pack")->state == EntryState::MissingDlc);
  CHECK(has_issue(d, SyncError::MissingDlc, "urbangames_preorder_pack"));
  CHECK(d.downloads.empty());
}

TEST_CASE("diff: a different MF3 build is a mismatch", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  l.mp_version = "0.2.0";
  ModSyncDiff d = diff_manifest(m, l);
  CHECK(entry(d, "mf3")->state == EntryState::MpModMismatch);
  CHECK(has_issue(d, SyncError::MpModMismatch));

  l = matching_join(m);
  l.mp_digest = filled(5);
  CHECK(has_issue(diff_manifest(m, l), SyncError::MpModMismatch));

  l = matching_join(m);
  std::erase_if(l.mods, [](const LocalMod& x) { return x.id == "mf3_bridge_1"; });
  d = diff_manifest(m, l);
  CHECK(has_issue(d, SyncError::MpModMismatch, "mf3_bridge_1"));
}

TEST_CASE("diff: another protocol version stops before anything else", "[modsync]") {
  ModSyncManifest m = host_manifest();
  m.protocol_version = 2;
  const ModSyncDiff d = diff_manifest(m, matching_join(m));
  REQUIRE(d.issues.size() == 1);
  CHECK(d.issues[0].code == SyncError::ProtocolMismatch);
  CHECK(d.entries.empty());
  CHECK_FALSE(d.ready);
}

TEST_CASE("diff: a local mod in the manifest is refused (v1)", "[modsync]") {
  ModSyncManifest m = host_manifest();
  SyncMod local;
  local.id = "my_local_1";
  local.kind = ModKind::Local;
  m.mods.push_back(local);
  const ModSyncDiff d = diff_manifest(m, matching_join(m));
  CHECK(entry(d, "my_local_1")->state == EntryState::LocalUnsupported);
  CHECK(has_issue(d, SyncError::LocalUnsupported, "my_local_1"));
  CHECK_FALSE(d.ready);
}

TEST_CASE("diff: mods installed only on the join do not matter", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  l.mods.push_back(LocalMod{"private_ui_mod_1", "UserMods", 1, filled(8)});
  l.dlcs.push_back("another_dlc");
  CHECK(diff_manifest(m, l).ready);
}

TEST_CASE("host manifest -> bytes -> join diff: the whole path with mocks", "[modsync]") {
  const FakeSha sha;
  const ModSyncManifest sent = host_manifest();
  const auto bytes = encode_manifest(sent);
  REQUIRE(bytes.has_value());
  const auto received = decode_manifest(*bytes);
  REQUIRE(received.has_value());

  // The join misses beta_1 and has an old alpha_1.
  LocalInventory l = matching_join(*received);
  std::erase_if(l.mods, [](const LocalMod& x) { return x.id == "beta_1"; });
  find(l, "alpha_1")->content_hash = filled(60);
  find(l, "alpha_1")->revision = 3;
  ModSyncDiff d = diff_manifest(*received, l);
  CHECK(status_for(d, {}).state == SyncState::Failed);  // alpha_1 differs

  // The player updates alpha_1 from Mod Hub (the same content as the host has) and the downloader
  // installs beta_1; after both installs the diff is repeated.
  l = matching_join(*received);
  d = diff_manifest(*received, l, DiffOptions{{"alpha_1", "beta_1"}});
  CHECK(d.ready);
  CHECK(status_for(d, {}).state == SyncState::Ready);

  // The host copy is the old one: after the download the content still differs.
  LocalInventory l2 = matching_join(*received);
  const auto summary = summarize_package(sha, package("alpha_1", 5, 40));
  find(l2, "alpha_1")->content_hash = summary->content_hash;
  d = diff_manifest(*received, l2, DiffOptions{{"alpha_1"}});
  CHECK(has_issue(d, SyncError::HostOutdatedMod, "alpha_1"));
}

TEST_CASE("status mapping", "[modsync]") {
  const ModSyncManifest m = host_manifest();
  LocalInventory l = matching_join(m);
  std::erase_if(l.mods, [](const LocalMod& x) { return x.id == "beta_1"; });
  const ModSyncDiff d = diff_manifest(m, l);

  ModSyncStatus s = status_for(d, {});
  CHECK(s.state == SyncState::Checking);  // a download is queued but has not started

  DownloadProgress running;
  running.running = true;
  running.completed = 0;
  running.total = 1;
  running.active_mod = "beta_1";
  s = status_for(d, running);
  CHECK(s.state == SyncState::Downloading);
  CHECK(s.active_mod == "beta_1");
  CHECK(s.total == 1);

  DownloadProgress verifying;
  verifying.verifying = true;
  CHECK(status_for(d, verifying).state == SyncState::Verifying);

  DownloadProgress failed;
  failed.failures.push_back(SyncIssue{SyncError::ModhubUnavailable, "beta_1", 0});
  s = status_for(d, failed);
  CHECK(s.state == SyncState::Failed);
  CHECK(s.issues.size() == 1);

  const ModSyncDiff ready = diff_manifest(m, matching_join(m));
  CHECK(status_for(ready, {}).state == SyncState::Ready);
}
