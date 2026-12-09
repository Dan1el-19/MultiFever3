#include <catch2/catch_test_macros.hpp>

#include "mf3/bridge/menu_mod_sync.hpp"
#include "package_fixture.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
using mf3::test::FoldSha;
using mf3::test::PackageDir;

namespace {

const FoldSha kSha;
const WholeFileHasher kHasher(kSha);

void settle(HashingPackageIndex& index, const std::vector<std::string>& ids) {
  for (int round = 0; round < 3; ++round) {
    for (const std::string& id : ids) {
      (void)index.lookup_any(id);
      (void)index.lookup(id, ModKind::MpSelf);
    }
    while (index.pump()) {
    }
  }
}

}  // namespace

TEST_CASE("hex: round trip and rejection", "[menumodsync]") {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(i * 7 + 1);
  }
  const std::string text = to_hex(h);
  REQUIRE(text.size() == 64);
  REQUIRE(text.substr(0, 4) == "0108");
  REQUIRE(from_hex(text) == h);
  REQUIRE_FALSE(from_hex(text.substr(1)).has_value());
  std::string upper = text;
  upper[2] = 'A';
  upper[3] = 'B';
  REQUIRE_FALSE(from_hex("0108" + std::string(60, 'G')).has_value());
  REQUIRE_FALSE(from_hex(std::string(64, 'A')).has_value());
  REQUIRE(from_hex(std::string(64, '0')) == Hash256{});
}

TEST_CASE("lobby.hashes: pending, ready, unavailable and ambiguous", "[menumodsync]") {
  const PackageDir d;
  d.package("modhub", "1", "h_1", "one");
  d.package("modhub", "2", "h_2", "two");
  d.package("user/mods", "dup", "dup_1", "u");
  d.package("modhub", "3", "dup_1", "m");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());

  const LobbyHashesRequest req{{"h_1", "h_2", "dup_1", "gone_1", "h_1"}, {}};
  LobbyHashesReply first = handle_lobby_hashes(kSha, index, req);
  REQUIRE(first.pending);
  REQUIRE(first.hashes.empty());

  settle(index, {"h_1", "h_2", "dup_1", "gone_1"});
  const LobbyHashesReply second = handle_lobby_hashes(kSha, index, req);
  REQUIRE_FALSE(second.pending);
  REQUIRE(second.hashes.size() == 2);  // h_1 once although asked twice
  REQUIRE(second.hashes[0].first == "h_1");
  REQUIRE(second.hashes[0].second.size() == 64);
  REQUIRE(second.hashes[0].second != second.hashes[1].second);
  REQUIRE(second.unavailable == std::vector<std::string>{"dup_1", "gone_1"});
  REQUIRE(second.mp_self.empty());
}

TEST_CASE("lobby.hashes: ready ids are returned while others are still pending", "[menumodsync]") {
  const PackageDir d;
  d.package("modhub", "1", "a_1", "one");
  d.package("modhub", "2", "b_1", "two");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"a_1"});  // only a_1 was asked for, so only a_1 is hashed
  const LobbyHashesReply r = handle_lobby_hashes(kSha, index, {{"a_1", "b_1"}, {}});
  REQUIRE(r.pending);
  REQUIRE(r.hashes.size() == 1);
  REQUIRE(r.hashes[0].first == "a_1");
}

TEST_CASE("lobby.hashes: the MF3 digest equals the one the host puts in its manifest",
          "[menumodsync]") {
  const PackageDir d;
  d.package("user/mods", "bridge", "mf3_bridge_1", "bridge code", 3);
  d.package("user/mods", "ui", "mf3_ui_1", "ui code", 2);
  d.package("user/mods", "menu", "mf3_menu_1", "menu code", 5);
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"mf3_bridge_1", "mf3_ui_1", "mf3_menu_1"});

  // host: the save lists the three MF3 mods (and nothing else)
  HostManifestRequest request;
  request.mp_version = "0.2";
  for (const char* id : {"mf3_menu_1", "mf3_bridge_1", "mf3_ui_1"}) {
    request.mods.push_back(HostMod{id, ModKind::MpSelf, ""});
  }
  const BuildOutcome built = build_host_manifest(kSha, index, request);
  REQUIRE(built.ok());

  // join: the same three ids, in any order
  const LobbyHashesReply reply =
      handle_lobby_hashes(kSha, index, {{}, {"mf3_ui_1", "mf3_bridge_1", "mf3_menu_1"}});
  REQUIRE_FALSE(reply.pending);
  REQUIRE(reply.mp_self == to_hex(built.manifest.mp_digest));

  // a join that hashes one MF3 mod more than the host's save lists gets a different digest, which
  // is why the menu passes only the ids of the manifest's mp_self entries
  const LobbyHashesReply fewer =
      handle_lobby_hashes(kSha, index, {{}, {"mf3_ui_1", "mf3_bridge_1"}});
  REQUIRE(fewer.mp_self != reply.mp_self);
}

TEST_CASE("lobby.hashes: a missing MF3 mod gives no digest and is listed", "[menumodsync]") {
  const PackageDir d;
  d.package("user/mods", "bridge", "mf3_bridge_1", "x");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"mf3_bridge_1", "mf3_ui_1"});
  const LobbyHashesReply r = handle_lobby_hashes(kSha, index, {{}, {"mf3_bridge_1", "mf3_ui_1"}});
  REQUIRE_FALSE(r.pending);
  REQUIRE(r.mp_self.empty());
  REQUIRE(r.unavailable == std::vector<std::string>{"mf3_ui_1"});
}

TEST_CASE("menu manifest to host request", "[menumodsync]") {
  MenuManifest menu;
  menu.mp_version = "0.2";
  menu.mods = {{"b_1", "builtin", "BuiltInMods", "B", "", 1, 0, 0, 0, ""},
               {"h_1", "modhub", "mod.io", "H", "42", 2, 0, 0, 0, ""},
               {"mf3_ui_1", "mp_self", "UserMods", "", "", 3, 0, 0, 0, ""},
               {"l_1", "local", "StagingArea", "", "", 4, 0, 0, 0, ""}};
  menu.dlcs = {"dlc_a"};
  menu.mod_params = {{"h_1", {{"speed", 3}, {"", 1}}}};

  const auto req = to_host_request(menu);
  REQUIRE(req.has_value());
  REQUIRE(req->mp_version == "0.2");
  REQUIRE(req->mods.size() == 4);
  REQUIRE(req->mods[0].kind == ModKind::BuiltIn);
  REQUIRE(req->mods[1].kind == ModKind::ModHub);
  REQUIRE(req->mods[1].modhub_mod_id == "42");
  REQUIRE(req->mods[2].kind == ModKind::MpSelf);
  REQUIRE(req->mods[3].kind == ModKind::Local);
  REQUIRE(req->dlcs == std::vector<std::string>{"dlc_a"});
  REQUIRE(req->mod_params.size() == 1);
  REQUIRE(req->mod_params[0].values.size() == 2);
  REQUIRE(req->mod_params[0].values[0].first.empty());  // sorted by key: "" first
}

TEST_CASE("menu manifest to host request: bad input", "[menumodsync]") {
  const auto bad = [](MenuMod m) {
    MenuManifest menu;
    menu.mods.push_back(std::move(m));
    return to_host_request(menu);
  };
  REQUIRE_FALSE(bad({"x_1", "dlc", "", "", "", 1, 0, 0, 0, ""}).has_value());
  REQUIRE_FALSE(bad({"x_1", "weird", "", "", "", 1, 0, 0, 0, ""}).has_value());
  REQUIRE_FALSE(bad({"", "builtin", "", "", "", 1, 0, 0, 0, ""}).has_value());
  MenuManifest dup;
  dup.mod_params = {{"m", {{"k", 1}, {"k", 2}}}};
  REQUIRE_FALSE(to_host_request(dup).has_value());
  MenuManifest empty_dlc;
  empty_dlc.dlcs = {""};
  REQUIRE_FALSE(to_host_request(empty_dlc).has_value());
}

TEST_CASE("host path: menu manifest, index, core build, back to the menu", "[menumodsync]") {
  const PackageDir d;
  d.package("game/mods/release", "tycoon", "tycoon_1", "t");
  d.package("modhub", "42", "h_1", "hub", 7);
  d.package("user/mods", "ui", "mf3_ui_1", "ui");
  d.package("game/dlcs", "pack", "dlc_a", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());

  MenuManifest menu;
  menu.mp_version = "0.2";
  menu.mods = {{"tycoon_1", "builtin", "BuiltInMods", "T", "", 1, 0, 0, 0, ""},
               {"h_1", "modhub", "mod.io", "H", "42", 2, 0, 0, 0, ""},
               {"mf3_ui_1", "mp_self", "UserMods", "", "", 3, 0, 0, 0, ""}};
  menu.dlcs = {"dlc_a"};
  menu.mod_params = {{"h_1", {{"speed", 3}}}};
  const auto req = to_host_request(menu);
  REQUIRE(req.has_value());

  BuildOutcome out = build_host_manifest(kSha, index, *req);
  REQUIRE(out.pending);
  for (int i = 0; i < 4 && !out.ok(); ++i) {
    while (index.pump()) {
    }
    out = build_host_manifest(kSha, index, *req);
  }
  REQUIRE(out.ok());

  const MenuManifest back = to_menu_manifest(out.manifest, 9);
  REQUIRE(back.rev == 9);
  REQUIRE(back.mp_version == "0.2");
  REQUIRE(back.mp_content_hash == to_hex(out.manifest.mp_digest));
  REQUIRE(back.mp_content_hash.size() == 64);
  REQUIRE(back.mods.size() == 3);
  REQUIRE(back.mods[0].mod_id == "tycoon_1");
  REQUIRE(back.mods[0].kind == "builtin");
  REQUIRE(back.mods[0].order == 1);
  REQUIRE(back.mods[0].content_hash.size() == 64);
  REQUIRE(back.mods[1].modhub_mod_id == "42");
  REQUIRE(back.mods[1].source == "mod.io");
  REQUIRE(back.mods[1].revision == 7);
  REQUIRE(back.mods[1].file_count == 2);
  REQUIRE(back.mods[1].size > 0);
  REQUIRE(back.mods[2].kind == "mp_self");
  REQUIRE(back.mods[0].modhub_mod_id.empty());
  REQUIRE(back.dlcs == std::vector<std::string>{"dlc_a"});
  REQUIRE(back.mod_params.size() == 1);
  REQUIRE(back.mod_params[0].second[0].second == 3);

  // the hashes the menu would compare against equal what lobby.hashes answers on the same machine
  const LobbyHashesReply reply =
      handle_lobby_hashes(kSha, index, {{"tycoon_1", "h_1"}, {"mf3_ui_1"}});
  REQUIRE(reply.hashes[0].second == back.mods[0].content_hash);
  REQUIRE(reply.hashes[1].second == back.mods[1].content_hash);
  REQUIRE(reply.mp_self == back.mp_content_hash);
}

TEST_CASE("mod status from the menu", "[menumodsync]") {
  MenuModStatus s;
  s.state = "FAILED";
  s.completed = 1;
  s.total = 3;
  s.active = "h_1";
  s.errors = {"HASH_MISMATCH", "LOAD_FAILED", "MODHUB_NOT_LOGGED_IN"};
  const auto r = to_sync_status(s);
  REQUIRE(r.has_value());
  REQUIRE(r->status.state == SyncState::Failed);
  REQUIRE(r->status.completed == 1);
  REQUIRE(r->status.total == 3);
  REQUIRE(r->status.active_mod == "h_1");
  REQUIRE(r->status.issues.size() == 2);
  REQUIRE(r->status.issues[0].code == SyncError::HashMismatch);
  REQUIRE(r->status.issues[1].code == SyncError::ModhubNotLoggedIn);
  REQUIRE(r->unmapped == std::vector<std::string>{"LOAD_FAILED"});

  for (const char* name : {"CHECKING", "DOWNLOADING", "VERIFYING", "READY"}) {
    MenuModStatus ok;
    ok.state = name;
    REQUIRE(to_sync_status(ok).has_value());
  }
  MenuModStatus unknown;
  unknown.state = "WHATEVER";
  REQUIRE_FALSE(to_sync_status(unknown).has_value());
}

TEST_CASE("every SyncError name is mapped back from the menu", "[menumodsync]") {
  for (std::uint8_t c = static_cast<std::uint8_t>(SyncError::ProtocolMismatch);
       c <= static_cast<std::uint8_t>(SyncError::RestartRequired); ++c) {
    MenuModStatus s;
    s.state = "FAILED";
    s.errors = {std::string(to_string(static_cast<SyncError>(c)))};
    const auto r = to_sync_status(s);
    REQUIRE(r.has_value());
    REQUIRE(r->unmapped.empty());
    REQUIRE(r->status.issues.size() == 1);
    REQUIRE(static_cast<std::uint8_t>(r->status.issues[0].code) == c);
  }
}
