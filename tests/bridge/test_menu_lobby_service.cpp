// MenuLobbyService (game_bridge/include/mf3/bridge/menu_lobby_service.hpp): the `lobby.*` routes,
// the package index and the network adapter of the main-menu lobby in one object, as the bridge
// creates it for `sync=menu` (D-127). Two services run on the in-memory transport without threads.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "mem_lobby_transport.hpp"
#include "mf3/bridge/menu_ipc.hpp"
#include "mf3/bridge/menu_lobby_service.hpp"
#include "package_fixture.hpp"

using namespace mf3::bridge;
using mf3::test::FoldSha;
using mf3::test::PackageDir;
namespace ipc = mf3::bridge::ipc;

namespace {

const FoldSha kSha;
const WholeFileHasher kHasher(kSha);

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

// One player's machine: its install, its saves and its service.
struct Machine {
  PackageDir dir;
  std::unique_ptr<MenuLobbyService> service;

  // An empty `save_content`: no "My save.sav" on this machine.
  Machine(mf3::bridge::test::MemNet& mem, const std::string& save_content) {
    dir.package("modhub", "111", "h_1", "one");
    dir.package("game/dlcs", "pack", "dlc_1", "dlc");
    if (!save_content.empty()) {
      dir.write("save/My save.sav", save_content);
    }
    MenuLobbyService::Options o;
    o.sha = &kSha;
    o.hasher = &kHasher;
    o.roots = dir.roots();
    o.modhub_dir = dir.modhub();
    o.save_dir = dir.path() / "save";
    o.host_config.game_build = 40444;
    o.client_config.game_build = 40444;
    o.transport = std::make_unique<mf3::bridge::test::MemTransport>(mem);
    o.run_threads = false;
    o.clock = [&mem] { return mem.net.now_ms(); };
    service = std::make_unique<MenuLobbyService>(std::move(o));
  }

  ipc::Reply call(std::string_view body) {
    auto reply = ipc::decode_reply(service->handle(body));
    REQUIRE(reply.ok());
    return reply.value();
  }
};

std::string field(const ipc::Value& v, std::string_view key) {
  const ipc::Value* f = v.find(key);
  if (f == nullptr || !f->as_string()) return {};
  return std::string(*f->as_string());
}

}  // namespace

TEST_CASE("menu save names map to plain .sav files in the save folder", "[menulobbyservice]") {
  const std::filesystem::path dir = "saves";
  CHECK(menu_save_file(dir, "My save") == dir / "My save.sav");
  CHECK(menu_save_file(dir, "Lakeside.sav") == dir / "Lakeside.sav");
  CHECK(menu_save_file(dir, "a.sav.sav") == dir / "a.sav.sav");
  CHECK(menu_save_file(dir, ".sav") == dir / ".sav.sav");
  CHECK_FALSE(menu_save_file(dir, ""));
  CHECK_FALSE(menu_save_file(dir, "."));
  CHECK_FALSE(menu_save_file(dir, ".."));
  CHECK_FALSE(menu_save_file(dir, "../other"));
  CHECK_FALSE(menu_save_file(dir, "sub\\file"));
  CHECK_FALSE(menu_save_file(dir, "C:file"));
  CHECK_FALSE(menu_save_file(dir, std::string("a\nb")));
  CHECK_FALSE(menu_save_file(dir, std::string(256, 'x')));
  CHECK(menu_save_file(dir, std::string(255, 'x')));
  CHECK_FALSE(menu_save_file({}, "My save"));
}

TEST_CASE("the save hash of a menu name is the hash of its file", "[menulobbyservice]") {
  const PackageDir d;
  d.write("save/Lakeside.sav", "world bytes");
  const auto hash = menu_save_sha256(kHasher, d.path() / "save", "Lakeside");
  REQUIRE(hash);
  const std::string text = "world bytes";
  CHECK(*hash ==
        kSha.compute(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())));
  CHECK_FALSE(menu_save_sha256(kHasher, d.path() / "save", "Missing"));
  CHECK_FALSE(menu_save_sha256(kHasher, d.path() / "save", "../save/Lakeside"));
}

TEST_CASE("two services run a lobby from the menu's requests to the started session",
          "[menulobbyservice]") {
  mf3::bridge::test::MemNet mem;
  Machine ann(mem, "same world");
  Machine bob(mem, "same world");
  const auto pump = [&](int steps) {
    for (int s = 0; s < steps; ++s) {
      mem.net.advance_by(10);
      ann.service->pump_once(mem.net.now_ms());
      bob.service->pump_once(mem.net.now_ms());
    }
  };

  // The host request is retried by the menu while hashes are pending.
  ipc::Reply host = ann.call(kHostBody);
  for (int i = 0; i < 10 && !host.ok; ++i) {
    pump(1);
    host = ann.call(kHostBody);
  }
  REQUIRE(host.ok);
  CHECK_FALSE(ann.service->session_pending());
  for (int i = 0; i < 100 && field(ann.call("lobby.snapshot").fields, "phase") != "lobby"; ++i) {
    pump(1);
  }
  REQUIRE(field(ann.call("lobby.snapshot").fields, "phase") == "lobby");

  REQUIRE(bob.call("lobby.join\nname=s:Bob\naddress=s:host\nport=i:27150").ok);
  bool matched = false;
  for (int i = 0; i < 200 && !matched; ++i) {
    pump(1);
    const ipc::Reply snap = bob.call("lobby.snapshot");
    const ipc::Value* save = snap.fields.find("save");
    matched = save != nullptr && field(*save, "match") == "match";
  }
  REQUIRE(matched);  // Bob's "My save.sav" hashes like Ann's

  REQUIRE(bob.call("lobby.mod_status\nstate=s:READY").ok);
  REQUIRE(bob.call("lobby.ready\nready=b:true").ok);
  pump(30);
  REQUIRE(ann.call("lobby.ready\nready=b:true").ok);
  pump(30);
  const ipc::Reply start = ann.call("lobby.start");
  INFO(start.code);
  REQUIRE(start.ok);
  for (int i = 0; i < 100 && !bob.service->session_pending(); ++i) pump(1);
  REQUIRE(bob.service->session_pending());
  REQUIRE(ann.service->session_pending());
  CHECK(ann.service->take_started_session().empty());  // not started before the worlds load

  REQUIRE(bob.call("lobby.loaded").ok);
  pump(50);
  REQUIRE(ann.call("lobby.loaded").ok);
  pump(5);
  MenuSession host_session = ann.service->take_started_session();
  REQUIRE(host_session.host != nullptr);
  MenuSession join_session = bob.service->take_started_session();
  REQUIRE(join_session.client != nullptr);
  CHECK(join_session.client->state() == mf3::net::ClientState::Running);
  CHECK_FALSE(ann.service->session_pending());
  CHECK_FALSE(bob.service->session_pending());
}

TEST_CASE("a join without the host's save downloads it into its save folder",
          "[menulobbyservice]") {
  mf3::bridge::test::MemNet mem;
  Machine ann(mem, "the host world");
  Machine bob(mem, "another world");  // same name, other content
  Machine cid(mem, "");               // no such save
  const auto pump = [&](int steps) {
    for (int s = 0; s < steps; ++s) {
      mem.net.advance_by(10);
      ann.service->pump_once(mem.net.now_ms());
      bob.service->pump_once(mem.net.now_ms());
      cid.service->pump_once(mem.net.now_ms());
    }
  };
  ipc::Reply host = ann.call(kHostBody);
  for (int i = 0; i < 10 && !host.ok; ++i) {
    pump(1);
    host = ann.call(kHostBody);
  }
  REQUIRE(host.ok);
  for (int i = 0; i < 100 && field(ann.call("lobby.snapshot").fields, "phase") != "lobby"; ++i) {
    pump(1);
  }
  REQUIRE(bob.call("lobby.join\nname=s:Bob\naddress=s:host\nport=i:27150").ok);
  REQUIRE(cid.call("lobby.join\nname=s:Cid\naddress=s:host\nport=i:27150").ok);

  const auto save_of = [](Machine& m) {
    const ipc::Reply snap = m.call("lobby.snapshot");
    const ipc::Value* save = snap.fields.find("save");
    return save != nullptr ? *save : ipc::Value{};
  };
  bool done = false;
  bool saw_transfer = false;
  for (int i = 0; i < 400 && !done; ++i) {
    pump(1);
    const ipc::Value bs = save_of(bob);
    saw_transfer = saw_transfer || bs.find("transfer") != nullptr;
    done = field(bs, "match") == "match" && field(save_of(cid), "match") == "match";
  }
  REQUIRE(done);
  CHECK(saw_transfer);

  // Bob keeps his own world and loads the copy; Cid gets the host's name.
  const ipc::Value bs = save_of(bob);
  CHECK(field(bs, "name") == "My save");
  CHECK(field(bs, "stored") == "My save (mf3)");
  REQUIRE(bs.find("transfer") != nullptr);
  CHECK(field(*bs.find("transfer"), "state") == "done");
  const auto slurp = [](const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  CHECK(slurp(bob.dir.path() / "save" / "My save.sav") == "another world");
  CHECK(slurp(bob.dir.path() / "save" / "My save (mf3).sav") == "the host world");
  CHECK(field(save_of(cid), "stored").empty());
  CHECK(slurp(cid.dir.path() / "save" / "My save.sav") == "the host world");

  // Nothing left to fetch.
  const ipc::Reply again = bob.call("lobby.fetch_save");
  CHECK_FALSE(again.ok);
  CHECK(again.code == "bad_request");
}
