#include <catch2/catch_test_macros.hpp>

#include "mf3/bridge/menu_routes.hpp"
#include "package_fixture.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
using mf3::test::FoldSha;
using mf3::test::PackageDir;
namespace ipc = mf3::bridge::ipc;

namespace {

const FoldSha kSha;
const WholeFileHasher kHasher(kSha);

void settle(HashingPackageIndex& index, const std::vector<std::string>& ids) {
  for (int round = 0; round < 3; ++round) {
    for (const std::string& id : ids) {
      (void)index.lookup_any(id);
      (void)index.lookup(id, ModKind::MpSelf);
      (void)index.lookup(id, ModKind::ModHub);
      (void)index.lookup(id, ModKind::Dlc);
    }
    while (index.pump()) {
    }
  }
}

class FakeNet final : public IMenuLobbyNet {
 public:
  std::optional<LobbyError> host(const HostParams& p, const ModSyncManifest& m) override {
    ++host_calls;
    host_params = p;
    host_manifest = m;
    if (host_error) {
      return host_error;
    }
    current.phase = "lobby";
    current.role = "host";
    current.save_name = p.save_name;
    current.players = {Player{p.name, false, false, true, -1, std::nullopt, 0}};
    return std::nullopt;
  }
  std::optional<LobbyError> join(const std::string& name, const std::string& address,
                                 std::uint16_t port) override {
    joined = name + "@" + address + ":" + std::to_string(port);
    current.phase = "lobby";
    current.role = "join";
    return std::nullopt;
  }
  void leave() override {
    ++leaves;
    current = State{};
  }
  void set_ready(bool ready) override { ready_flag = ready; }
  std::optional<LobbyError> start() override {
    ++starts;
    return start_error;
  }
  void loaded() override { ++loaded_calls; }
  void report_mod_status(const ModSyncStatus& s) override { reported.push_back(s); }
  std::optional<LobbyError> kick(std::uint32_t id) override {
    kicked.push_back(id);
    return kick_error;
  }
  std::optional<LobbyError> change_save(const std::string& save_name,
                                        const ModSyncManifest& m) override {
    changed.push_back(save_name);
    change_manifest = m;
    return change_error;
  }
  [[nodiscard]] State state() const override { return current; }

  State current;
  std::vector<std::string> changed;
  ModSyncManifest change_manifest;
  std::optional<LobbyError> change_error;
  int host_calls = 0;
  int leaves = 0;
  int starts = 0;
  int loaded_calls = 0;
  bool ready_flag = false;
  std::string joined;
  HostParams host_params;
  ModSyncManifest host_manifest;
  std::optional<LobbyError> host_error;
  std::optional<LobbyError> start_error;
  std::vector<ModSyncStatus> reported;
  std::vector<std::uint32_t> kicked;
  std::optional<LobbyError> kick_error;
};

ipc::Reply call(MenuRoutes& routes, std::string_view body) {
  const std::string text = routes.handle(body);
  auto reply = ipc::decode_reply(text);
  REQUIRE(reply.ok());
  return reply.value();
}

std::string str(const ipc::Value& v, std::string_view key) {
  const ipc::Value* f = v.find(key);
  REQUIRE(f != nullptr);
  REQUIRE(f->as_string().has_value());
  return std::string(*f->as_string());
}

constexpr const char* kHostBody =
    "lobby.host\n"
    "manifest.dlcs.1=s:dlc_1\n"
    "manifest.mods.1.kind=s:modhub\n"
    "manifest.mods.1.mod_id=s:h_1\n"
    "manifest.mods.1.modhub_mod_id=s:111\n"
    "manifest.mods.1.name=s:One\n"
    "manifest.mods.1.order=i:1\n"
    "manifest.mods.1.source=s:mod.io\n"
    "manifest.mp_self.version=s:0.2\n"
    "manifest.rev=i:1\n"
    "name=s:Dan\n"
    "options.auto_resync=b:true\n"
    "options.autosave=b:false\n"
    "port=i:27150\n"
    "save.name=s:My save";

}  // namespace

TEST_CASE("routes: bad bodies and unknown routes are answered with an error", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);

  const ipc::Reply garbage = call(routes, "bad route\n");
  REQUIRE_FALSE(garbage.ok);
  REQUIRE(garbage.code == "bad_request");
  REQUIRE(str(garbage.fields, "detail") == "bad_route");

  const ipc::Reply unknown = call(routes, "lobby.nope");
  REQUIRE(unknown.code == "unknown_route");
  REQUIRE(str(unknown.fields, "detail") == "lobby.nope");

  const ipc::Reply truncated = call(routes, "lobby.hashes\nmods.1=s:%4");
  REQUIRE(truncated.code == "bad_request");
  REQUIRE(str(truncated.fields, "detail") == "bad_escape");
}

TEST_CASE("lobby.hashes: pending first, then hashes, unavailable and the MF3 digest",
          "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "1", "h_1", "one");
  d.package("user/mods", "bridge", "mf3_bridge_1", "bridge code", 3);
  d.package("user/mods", "ui", "mf3_ui_1", "ui code", 2);
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);

  const std::string body =
      "lobby.hashes\nmods.1=s:h_1\nmods.2=s:gone_1\nmp_mods.1=s:mf3_bridge_1\nmp_mods.2=s:mf3_ui_1";
  const ipc::Reply first = call(routes, body);
  REQUIRE(first.ok);
  REQUIRE(first.fields.find("pending")->as_boolean() == true);
  REQUIRE(first.fields.find("mp_self") == nullptr);

  settle(index, {"h_1", "gone_1", "mf3_bridge_1", "mf3_ui_1"});
  const ipc::Reply second = call(routes, body);
  REQUIRE(second.ok);
  REQUIRE(second.fields.find("pending")->as_boolean() == false);
  const ipc::Value* hashes = second.fields.find("hashes");
  REQUIRE(hashes != nullptr);
  REQUIRE(str(*hashes, "h_1").size() == 64);
  const ipc::Value* unavailable = second.fields.find("unavailable");
  REQUIRE(unavailable != nullptr);
  REQUIRE(unavailable->find(std::int64_t{1})->as_string() == "gone_1");
  REQUIRE(unavailable->entries().size() == 1);
  REQUIRE(str(second.fields, "mp_self").size() == 64);
}

TEST_CASE("lobby.refresh_index: a package installed after the scan is found after a rescan",
          "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "1", "h_1", "one");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);
  const std::string body = "lobby.hashes\nmods.1=s:h_1\nmods.2=s:h_2";
  (void)call(routes, body);
  settle(index, {"h_1", "h_2"});

  // A Mod Hub download in the lobby adds h_2 after the scan: still unavailable without a rescan.
  d.package("modhub", "2", "h_2", "two");
  const ipc::Reply stale = call(routes, body);
  REQUIRE(stale.ok);
  REQUIRE(stale.fields.find("unavailable")->find(std::int64_t{1})->as_string() == "h_2");

  const ipc::Reply refreshed = call(routes, "lobby.refresh_index");
  REQUIRE(refreshed.ok);
  REQUIRE(refreshed.fields.find("pending")->as_boolean() == true);
  const ipc::Reply during = call(routes, body);
  REQUIRE(during.fields.find("pending")->as_boolean() == true);
  REQUIRE(during.fields.find("unavailable") == nullptr);

  settle(index, {"h_1", "h_2"});
  const ipc::Reply after = call(routes, body);
  REQUIRE(after.ok);
  REQUIRE(after.fields.find("pending")->as_boolean() == false);
  REQUIRE(after.fields.find("unavailable") == nullptr);
  REQUIRE(str(*after.fields.find("hashes"), "h_2").size() == 64);
  REQUIRE(str(*after.fields.find("hashes"), "h_1").size() == 64);
}

TEST_CASE("lobby.hashes: the digest is present once every MF3 id is ready", "[menuroutes]") {
  const PackageDir d;
  d.package("user/mods", "bridge", "mf3_bridge_1", "bridge code", 3);
  d.package("user/mods", "ui", "mf3_ui_1", "ui code", 2);
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);
  const std::string body = "lobby.hashes\nmp_mods.1=s:mf3_bridge_1\nmp_mods.2=s:mf3_ui_1";
  (void)call(routes, body);
  settle(index, {"mf3_bridge_1", "mf3_ui_1"});
  const ipc::Reply r = call(routes, body);
  REQUIRE(r.ok);
  REQUIRE(str(r.fields, "mp_self").size() == 64);
  REQUIRE(r.fields.find("pending")->as_boolean() == false);
  REQUIRE(r.fields.find("hashes") == nullptr);
}

TEST_CASE("lobby.hashes: malformed id lists are refused", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);
  REQUIRE(call(routes, "lobby.hashes\nmods.1=i:5").code == "bad_request");
  REQUIRE(call(routes, "lobby.hashes\nmods.2=s:a").code == "bad_request");  // gap in the array
  REQUIRE(call(routes, "lobby.hashes\nmods=s:a").code == "bad_request");
  REQUIRE(call(routes, "lobby.hashes\nmods.1=s:").code == "bad_request");  // empty id
  std::string many = "lobby.hashes";
  for (int i = 1; i <= 1025; ++i) {
    many += "\nmods." + std::to_string(i) + "=s:m" + std::to_string(i);
  }
  REQUIRE(call(routes, many).code == "bad_request");
  const ipc::Reply empty = call(routes, "lobby.hashes");
  REQUIRE(empty.ok);
  REQUIRE(empty.fields.find("pending")->as_boolean() == false);
}

TEST_CASE("manifest tables: menu manifest round trips through the channel form", "[menuroutes]") {
  MenuManifest m;
  m.rev = 4;
  m.mp_version = "0.2";
  m.mp_content_hash = std::string(64, 'a');
  m.mods.push_back(
      MenuMod{"h_1", "modhub", "mod.io", "One", "111", 1, 3, 4096, 7, std::string(64, 'b')});
  m.mods.push_back(MenuMod{"mf3_menu_1", "mp_self", "UserMods", "", "", 2, 1, 10, 1, ""});
  m.dlcs = {"dlc_1", "dlc_2"};
  m.mod_params.emplace_back("", std::vector<std::pair<std::string, std::int64_t>>{
                                    {"advancedOptions.cargoIncome", 3}, {"123", 7}});
  m.mod_params.emplace_back("h_1", std::vector<std::pair<std::string, std::int64_t>>{});

  const ipc::Value table = to_value(m);
  const auto body = ipc::encode_reply(table);
  REQUIRE(body.ok());
  const auto back = ipc::decode_reply(body.value());
  REQUIRE(back.ok());
  const ManifestParse parsed = manifest_from_value(back.value().fields);
  REQUIRE(parsed.manifest.has_value());
  const MenuManifest& r = *parsed.manifest;
  REQUIRE(r.rev == 4);
  REQUIRE(r.mp_version == "0.2");
  REQUIRE(r.mp_content_hash == std::string(64, 'a'));
  REQUIRE(r.mods.size() == 2);
  REQUIRE(r.mods[0].mod_id == "h_1");
  REQUIRE(r.mods[0].modhub_mod_id == "111");
  REQUIRE(r.mods[0].size == 4096);
  REQUIRE(r.mods[0].file_count == 7);
  REQUIRE(r.mods[0].content_hash == std::string(64, 'b'));
  REQUIRE(r.mods[1].content_hash.empty());
  REQUIRE(r.dlcs == m.dlcs);
  REQUIRE(r.mod_params.size() == 2);
  REQUIRE(r.mod_params[0].first.empty());
  REQUIRE(r.mod_params[0].second.size() == 2);
  REQUIRE(r.mod_params[1].first == "h_1");
  REQUIRE(r.mod_params[1].second.empty());
}

TEST_CASE("manifest tables: bad fields name their path", "[menuroutes]") {
  const auto parse = [](std::string_view body) {
    const auto req = ipc::decode_request(body);
    REQUIRE(req.ok());
    return manifest_from_value(req.value().fields);
  };
  REQUIRE(parse("m\nmods.1.mod_id=i:5").error == "mods.1.mod_id");
  REQUIRE(parse("m\nmods.1.kind=s:x").error == "mods.1.mod_id");  // mod_id is required first
  REQUIRE(parse("m\nmods.1.mod_id=s:a\nmods.1.order=s:x").error == "mods.1.order");
  REQUIRE(parse("m\nmods.1.mod_id=s:a\nmods.1.size=i:-1").error == "mods.1.size");
  REQUIRE(parse("m\nmods.1.mod_id=s:a\nmods.1.order=i:5000000000").error == "mods.1.order");
  REQUIRE(parse("m\ndlcs.1=i:1").error == "dlcs.1");
  REQUIRE(parse("m\nmod_params.a.k=s:x").error == "mod_params.a.k");
  REQUIRE(parse("m\nmod_params.a.5=i:1").error == "mod_params.a.5");
  REQUIRE(parse("m\nmp_self=s:x").error == "mp_self");
  REQUIRE(parse("m\nrev=i:0").error == "rev");
  REQUIRE(parse("m").manifest.has_value());
}

TEST_CASE("lobby.host: without a network layer the manifest is still checked", "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "111", "h_1", "one");
  d.package("game/dlcs", "pack", "dlc_1", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);
  settle(index, {"h_1", "dlc_1"});
  const ipc::Reply r = call(routes, kHostBody);
  REQUIRE_FALSE(r.ok);
  REQUIRE(r.code == "NET_UNAVAILABLE");
}

TEST_CASE("lobby.host: pending hashes, then the host starts with the complete manifest",
          "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "111", "h_1", "one");
  d.package("game/dlcs", "pack", "dlc_1", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);

  const ipc::Reply first = call(routes, kHostBody);
  REQUIRE(first.ok);
  REQUIRE(str(first.fields, "phase") == "hosting");
  REQUIRE(first.fields.find("manifest_pending")->as_boolean() == true);
  REQUIRE(first.fields.find("manifest") == nullptr);
  REQUIRE(net.host_calls == 0);

  settle(index, {"h_1", "dlc_1"});
  const ipc::Reply second = call(routes, "lobby.snapshot");
  REQUIRE(second.ok);
  REQUIRE(net.host_calls == 1);
  REQUIRE(net.host_params.name == "Dan");
  REQUIRE(net.host_params.port == 27150);
  REQUIRE(net.host_params.save_name == "My save");
  REQUIRE_FALSE(net.host_params.autosave);
  REQUIRE(net.host_params.auto_resync);
  REQUIRE(net.host_manifest.mp_version == "0.2");
  REQUIRE(net.host_manifest.mods.size() == 1);
  REQUIRE(net.host_manifest.mods[0].content_hash != Hash256{});
  REQUIRE(net.host_manifest.dlcs.size() == 1);

  REQUIRE(str(second.fields, "phase") == "lobby");
  REQUIRE(str(second.fields, "role") == "host");
  REQUIRE(second.fields.find("manifest_pending") == nullptr);
  const ipc::Value* manifest = second.fields.find("manifest");
  REQUIRE(manifest != nullptr);
  const ManifestParse parsed = manifest_from_value(*manifest);
  REQUIRE(parsed.manifest.has_value());
  REQUIRE(parsed.manifest->mods[0].content_hash == to_hex(net.host_manifest.mods[0].content_hash));
  REQUIRE(parsed.manifest->mods[0].size > 0);

  (void)call(routes, "lobby.snapshot");
  REQUIRE(net.host_calls == 1);  // the host is started once
}

TEST_CASE("lobby.host: a complete manifest starts the host in the same call", "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "111", "h_1", "one");
  d.package("game/dlcs", "pack", "dlc_1", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"h_1", "dlc_1"});
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  const ipc::Reply r = call(routes, kHostBody);
  REQUIRE(r.ok);
  REQUIRE(net.host_calls == 1);
  REQUIRE(str(r.fields, "phase") == "lobby");
  const ipc::Value* players = r.fields.find("players");
  REQUIRE(players != nullptr);
  REQUIRE(str(*players->find(std::int64_t{1}), "name") == "Dan");
  REQUIRE(players->find(std::int64_t{1})->find("self")->as_boolean() == true);
  REQUIRE(players->find(std::int64_t{1})->find("ping_ms") == nullptr);
  REQUIRE(str(*r.fields.find("save"), "name") == "My save");
}

TEST_CASE("lobby.host: blockers answer with the first code and list all of them", "[menuroutes]") {
  const PackageDir d;  // h_1 is not installed
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"h_1", "dlc_1"});
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  const ipc::Reply r = call(routes, kHostBody);
  REQUIRE_FALSE(r.ok);
  REQUIRE(r.code == "HOST_MOD_MISSING");
  REQUIRE(str(r.fields, "detail") == "h_1");
  REQUIRE(str(*r.fields.find("blockers")->find(std::int64_t{1}), "code") == "HOST_MOD_MISSING");
  REQUIRE(net.host_calls == 0);
  REQUIRE(str(call(routes, "lobby.snapshot").fields, "phase") == "idle");
}

TEST_CASE("lobby.host: a blocker that appears after the first reply ends up in the snapshot",
          "[menuroutes]") {
  const PackageDir d;  // h_1 exists in the index only after the first call has not seen it yet
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  REQUIRE(call(routes, kHostBody).ok);  // pending
  settle(index, {"h_1", "dlc_1"});      // the package is not there
  const ipc::Reply snap = call(routes, "lobby.snapshot");
  REQUIRE(snap.ok);
  REQUIRE(str(snap.fields, "phase") == "idle");
  REQUIRE(str(*snap.fields.find("error"), "code") == "HOST_MOD_MISSING");
  REQUIRE(str(*snap.fields.find("error"), "detail") == "h_1");
  REQUIRE(net.host_calls == 0);
}

TEST_CASE("lobby.host: a refusal of the network layer is returned and forgotten", "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "111", "h_1", "one");
  d.package("game/dlcs", "pack", "dlc_1", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"h_1", "dlc_1"});
  FakeNet net;
  net.host_error = LobbyError{"port_in_use", "27150"};
  MenuRoutes routes(kSha, index, &net);
  const ipc::Reply r = call(routes, kHostBody);
  REQUIRE_FALSE(r.ok);
  REQUIRE(r.code == "port_in_use");
  REQUIRE(str(r.fields, "detail") == "27150");
  net.host_error.reset();
  REQUIRE(str(call(routes, "lobby.snapshot").fields, "phase") == "idle");
  REQUIRE(net.host_calls == 1);  // not retried behind the menu's back
}

TEST_CASE("lobby.host: invalid requests", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  const auto host = [&](const std::string& replace_from, const std::string& replace_to) {
    std::string body = kHostBody;
    const auto at = body.find(replace_from);
    REQUIRE(at != std::string::npos);
    body.replace(at, replace_from.size(), replace_to);
    return call(routes, body);
  };
  REQUIRE(host("port=i:27150", "port=i:0").code == "bad_request");
  REQUIRE(host("port=i:27150", "port=i:70000").code == "bad_request");
  REQUIRE(host("name=s:Dan", "name=i:1").code == "bad_request");
  REQUIRE(host("save.name=s:My save", "save.name=s:").code == "bad_request");
  REQUIRE(host("manifest.mods.1.kind=s:modhub", "manifest.mods.1.kind=s:dlc").code ==
          "MANIFEST_INVALID");
  REQUIRE(host("manifest.mods.1.mod_id=s:h_1", "manifest.mods.1.mod_id=s:").code == "bad_request");
  REQUIRE(net.host_calls == 0);
}

TEST_CASE("lobby.mod_status: typed, forwarded and echoed in the snapshot", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  net.current.phase = "lobby";
  net.current.role = "join";
  net.current.players = {IMenuLobbyNet::Player{"Host", false, false, false, 12, std::nullopt, 0},
                         IMenuLobbyNet::Player{"Me", false, false, true, -1, std::nullopt, 0}};
  MenuRoutes routes(kSha, index, &net);

  const ipc::Reply r =
      call(routes,
           "lobby.mod_status\nactive=s:h_1\ncompleted=i:2\nerrors.1=s:MISSING_DLC\n"
           "errors.2=s:LOAD_FAILED\nstate=s:DOWNLOADING\ntotal=i:5");
  REQUIRE(r.ok);
  REQUIRE(net.reported.size() == 1);
  REQUIRE(net.reported[0].state == SyncState::Downloading);
  REQUIRE(net.reported[0].completed == 2);
  REQUIRE(net.reported[0].total == 5);
  REQUIRE(net.reported[0].active_mod == "h_1");
  REQUIRE(net.reported[0].issues.size() == 1);  // LOAD_FAILED has no SyncError

  const ipc::Value* players = r.fields.find("players");
  REQUIRE(players != nullptr);
  REQUIRE(players->find(std::int64_t{1})->find("mod_status") == nullptr);
  REQUIRE(players->find(std::int64_t{1})->find("ping_ms")->as_integer() == 12);
  const ipc::Value* mine = players->find(std::int64_t{2})->find("mod_status");
  REQUIRE(mine != nullptr);
  REQUIRE(str(*mine, "state") == "DOWNLOADING");
  REQUIRE(mine->find("completed")->as_integer() == 2);
  REQUIRE(str(*mine, "active") == "h_1");
  REQUIRE(mine->find("errors")->find(std::int64_t{1})->as_string() == "MISSING_DLC");
  REQUIRE(mine->find("errors")->find(std::int64_t{2})->as_string() == "LOAD_FAILED");
}

TEST_CASE("lobby.mod_status: bad input and the state of other players", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  ModSyncStatus theirs;
  theirs.state = SyncState::Ready;
  theirs.issues.push_back(SyncIssue{SyncError::HashMismatch, "x_1", 0});
  net.current.phase = "lobby";
  net.current.role = "host";
  net.current.players = {IMenuLobbyNet::Player{"Me", false, false, true, -1, std::nullopt, 0},
                         IMenuLobbyNet::Player{"Them", true, false, false, -1, theirs, 7}};
  MenuRoutes routes(kSha, index, &net);
  REQUIRE(call(routes, "lobby.mod_status\nstate=s:NOPE").code == "bad_request");
  REQUIRE(call(routes, "lobby.mod_status").code == "bad_request");
  REQUIRE(call(routes, "lobby.mod_status\nstate=s:READY\ncompleted=i:-1").code == "bad_request");
  REQUIRE(net.reported.empty());

  const ipc::Reply snap = call(routes, "lobby.snapshot");
  const ipc::Value* them = snap.fields.find("players")->find(std::int64_t{2})->find("mod_status");
  REQUIRE(them != nullptr);
  REQUIRE(str(*them, "state") == "READY");
  REQUIRE(them->find("errors")->find(std::int64_t{1})->as_string() == "HASH_MISMATCH");
  // the host's own row has no id; another player's id is what lobby.kick takes
  REQUIRE(snap.fields.find("players")->find(std::int64_t{1})->find("id") == nullptr);
  REQUIRE(snap.fields.find("players")->find(std::int64_t{2})->find("id")->as_integer() == 7);
}

TEST_CASE("lobby.kick: checked id, forwarded, refusals answered", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  {
    MenuRoutes routes(kSha, index);
    REQUIRE(call(routes, "lobby.kick\nid=i:7").code == "NET_UNAVAILABLE");
  }
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  REQUIRE(call(routes, "lobby.kick").code == "bad_request");
  REQUIRE(call(routes, "lobby.kick\nid=i:0").code == "bad_request");
  REQUIRE(call(routes, "lobby.kick\nid=i:4294967296").code == "bad_request");
  REQUIRE(call(routes, "lobby.kick\nid=s:7").code == "bad_request");
  REQUIRE(net.kicked.empty());
  REQUIRE(call(routes, "lobby.kick\nid=i:7").ok);
  net.kick_error = LobbyError{"bad_request", "player"};
  REQUIRE(call(routes, "lobby.kick\nid=i:8").code == "bad_request");
  REQUIRE(net.kicked == std::vector<std::uint32_t>{7, 8});
}

TEST_CASE("lobby.change_save: the host selects another save in its lobby", "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "111", "h_1", "one");
  d.package("game/dlcs", "pack", "dlc_1", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"h_1", "dlc_1"});
  const std::string change = std::string("lobby.change_save\n") +
                             "manifest.dlcs.1=s:dlc_1\n"
                             "manifest.mods.1.kind=s:modhub\n"
                             "manifest.mods.1.mod_id=s:h_1\n"
                             "manifest.mods.1.modhub_mod_id=s:111\n"
                             "manifest.mods.1.name=s:One\n"
                             "manifest.mods.1.order=i:1\n"
                             "manifest.mods.1.source=s:mod.io\n"
                             "manifest.mp_self.version=s:0.2\n"
                             "manifest.rev=i:1\n"
                             "save.name=s:Harbor";
  {
    MenuRoutes routes(kSha, index);
    REQUIRE(call(routes, change).code == "NET_UNAVAILABLE");
  }
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  const ipc::Reply idle = call(routes, change);
  REQUIRE(idle.code == "bad_request");
  REQUIRE(str(idle.fields, "detail") == "not in a lobby");
  REQUIRE(call(routes, "lobby.change_save\nsave.name=s:Harbor").code == "bad_request");

  REQUIRE(call(routes, kHostBody).ok);
  REQUIRE(net.host_calls == 1);
  const ipc::Reply r = call(routes, change);
  REQUIRE(r.ok);
  REQUIRE(net.changed == std::vector<std::string>{"Harbor"});
  REQUIRE(net.change_manifest.mods.size() == 1);
  REQUIRE(net.change_manifest.mods[0].content_hash != Hash256{});

  // The layer checks the save on its thread, then reports a refusal in the state.
  net.current.save_changing = true;
  ipc::Reply snap = call(routes, "lobby.snapshot");
  REQUIRE(snap.fields.find("save")->find("changing")->as_boolean() == true);
  net.current.save_changing = false;
  net.current.save_change_error = LobbyError{"save_unreadable", "Harbor"};
  snap = call(routes, "lobby.snapshot");
  REQUIRE(snap.fields.find("save")->find("changing") == nullptr);
  REQUIRE(str(*snap.fields.find("save")->find("change_error"), "code") == "save_unreadable");
  net.current.save_change_error.reset();

  net.change_error = LobbyError{"bad_request", "not in a lobby"};
  REQUIRE(call(routes, change).code == "bad_request");
  net.current.start_requested = true;
  REQUIRE(str(call(routes, change).fields, "detail") == "not in a lobby");
  REQUIRE(net.changed.size() == 2);
}

TEST_CASE("lobby.change_save: pending hashes and blockers", "[menuroutes]") {
  const PackageDir d;
  d.package("modhub", "111", "h_1", "one");
  d.package("modhub", "222", "h_2", "two");
  d.package("game/dlcs", "pack", "dlc_1", "dlc");
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  settle(index, {"h_1", "dlc_1"});
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  REQUIRE(call(routes, kHostBody).ok);
  const std::string base = std::string("lobby.change_save\n") +
                           "manifest.mods.1.kind=s:modhub\n"
                           "manifest.mods.1.modhub_mod_id=s:222\n"
                           "manifest.mods.1.name=s:Two\n"
                           "manifest.mods.1.order=i:1\n"
                           "manifest.mods.1.source=s:mod.io\n"
                           "manifest.mp_self.version=s:0.2\n"
                           "manifest.rev=i:1\n";
  const ipc::Reply pending = call(routes, base + "manifest.mods.1.mod_id=s:h_2\nsave.name=s:B");
  REQUIRE(pending.ok);
  REQUIRE(pending.fields.find("save")->find("changing")->as_boolean() == true);
  REQUIRE(net.changed.empty());
  settle(index, {"h_2"});
  (void)call(routes, "lobby.snapshot");
  REQUIRE(net.changed == std::vector<std::string>{"B"});

  const ipc::Reply blocked = call(routes, base + "manifest.mods.1.mod_id=s:h_9\nsave.name=s:C");
  settle(index, {"h_9"});
  const ipc::Reply after = blocked.ok ? call(routes, "lobby.snapshot") : blocked;
  if (blocked.ok) {
    REQUIRE(str(*after.fields.find("save")->find("change_error"), "code") == "HOST_MOD_MISSING");
  } else {
    REQUIRE(blocked.code == "HOST_MOD_MISSING");
  }
  REQUIRE(net.changed.size() == 1);
  REQUIRE(str(call(routes, "lobby.snapshot").fields, "phase") == "lobby");
}

TEST_CASE("lobby.mod_status: without a network layer the status is kept", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  MenuRoutes routes(kSha, index);
  const ipc::Reply r = call(routes, "lobby.mod_status\nstate=s:READY");
  REQUIRE(r.ok);
  REQUIRE(str(r.fields, "phase") == "idle");
}

TEST_CASE("lobby routes that need the network", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  {
    MenuRoutes routes(kSha, index);
    for (const char* body : {"lobby.join\naddress=s:10.0.0.2\nname=s:A\nport=i:27150",
                             "lobby.ready\nready=b:true", "lobby.start", "lobby.loaded"}) {
      const ipc::Reply r = call(routes, body);
      REQUIRE_FALSE(r.ok);
      REQUIRE(r.code == "NET_UNAVAILABLE");
    }
    REQUIRE(call(routes, "lobby.snapshot").ok);
    REQUIRE(call(routes, "lobby.leave").ok);  // nothing to leave, still answered
  }
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  REQUIRE(call(routes, "lobby.join\naddress=s:10.0.0.2\nname=s:A\nport=i:27150").ok);
  REQUIRE(net.joined == "A@10.0.0.2:27150");
  REQUIRE(call(routes, "lobby.join\naddress=s:\nname=s:A\nport=i:27150").code == "bad_request");
  REQUIRE(call(routes, "lobby.join\naddress=s:h\nname=s:A\nport=i:0").code == "bad_request");
  REQUIRE(call(routes, "lobby.ready\nready=b:true").ok);
  REQUIRE(net.ready_flag);
  REQUIRE(call(routes, "lobby.ready").code == "bad_request");
  REQUIRE(call(routes, "lobby.loaded").ok);
  REQUIRE(net.loaded_calls == 1);
  net.start_error = LobbyError{"NOT_READY", "Them"};
  const ipc::Reply refused = call(routes, "lobby.start");
  REQUIRE(refused.code == "NOT_READY");
  REQUIRE(net.starts == 1);
  REQUIRE(call(routes, "lobby.leave").ok);
  REQUIRE(net.leaves == 1);
}

TEST_CASE(
    "lobby.snapshot: a joining player sees the host manifest with the revision of the net layer",
    "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  net.current.phase = "lobby";
  net.current.role = "join";
  net.current.manifest_rev = 3;
  net.current.save_name = "Their save";
  net.current.save_match = "mismatch";
  net.current.start_requested = true;
  ModSyncManifest m;
  m.mp_version = "0.2";
  m.mp_digest[0] = 0xAB;
  SyncMod mod;
  mod.id = "h_1";
  mod.kind = ModKind::ModHub;
  mod.modhub_mod_id = 111;
  mod.revision = 2;
  mod.total_size = 99;
  mod.file_count = 4;
  mod.content_hash[0] = 0x01;
  m.mods.push_back(mod);
  net.current.manifest = m;
  net.current.error = LobbyError{"HASH_MISMATCH", "h_1"};
  MenuRoutes routes(kSha, index, &net);

  const ipc::Reply snap = call(routes, "lobby.snapshot");
  REQUIRE(snap.ok);
  REQUIRE(str(snap.fields, "role") == "join");
  REQUIRE(snap.fields.find("start_requested")->as_boolean() == true);
  REQUIRE(snap.fields.find("session_start")->as_boolean() == false);
  REQUIRE(str(*snap.fields.find("save"), "match") == "mismatch");
  REQUIRE(str(*snap.fields.find("error"), "code") == "HASH_MISMATCH");
  const ManifestParse parsed = manifest_from_value(*snap.fields.find("manifest"));
  REQUIRE(parsed.manifest.has_value());
  REQUIRE(parsed.manifest->rev == 3);
  REQUIRE(parsed.manifest->mp_version == "0.2");
  REQUIRE(parsed.manifest->mp_content_hash.substr(0, 2) == "ab");
  REQUIRE(parsed.manifest->mods[0].modhub_mod_id == "111");
  REQUIRE(parsed.manifest->mods[0].size == 99);
}

TEST_CASE("lobby.leave clears a pending host and the kept status", "[menuroutes]") {
  const PackageDir d;
  HashingPackageIndex index(kSha, kHasher, d.roots(), d.modhub());
  FakeNet net;
  MenuRoutes routes(kSha, index, &net);
  REQUIRE(call(routes, kHostBody).ok);  // pending
  REQUIRE(call(routes, "lobby.mod_status\nstate=s:READY").ok);
  REQUIRE(call(routes, "lobby.leave").ok);
  const ipc::Reply snap = call(routes, "lobby.snapshot");
  REQUIRE(str(snap.fields, "phase") == "idle");
  REQUIRE(snap.fields.find("manifest_pending") == nullptr);
  settle(index, {"h_1", "dlc_1"});
  (void)call(routes, "lobby.snapshot");
  REQUIRE(net.host_calls == 0);
}
