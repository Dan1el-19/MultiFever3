// NetMenuLobby (game_bridge/include/mf3/bridge/menu_lobby_net.hpp): the IMenuLobbyNet of the
// main-menu tile over the lobby phase of net/. Host and joins run on the in-memory transport with
// a virtual clock (pump_once); one case runs the pump threads over loopback TCP.

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "mem_lobby_transport.hpp"
#include "mf3/bridge/menu_lobby_net.hpp"
#include "mf3/core/modset/mod_sync_codec.hpp"
#include "mf3/net/memory_transport.hpp"
#include "package_fixture.hpp"

using namespace mf3::bridge;
using mf3::bridge::test::MemNet;
using mf3::bridge::test::MemTransport;
using mf3::core::Hash256;
using mf3::core::ModSyncManifest;
using mf3::core::ModSyncStatus;
using mf3::core::SyncState;
using mf3::net::TimeMs;

namespace {

Hash256 make_hash(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 7U + i);
  }
  return h;
}

ModSyncManifest make_manifest() {
  ModSyncManifest m;
  m.mp_version = "0.1.0";
  m.mp_digest = make_hash(0x5A);
  m.mods = {mf3::core::SyncMod{.id = "alpha_1",
                               .kind = mf3::core::ModKind::ModHub,
                               .modhub_mod_id = 6422905,
                               .revision = 4,
                               .total_size = 1234,
                               .file_count = 2,
                               .content_hash = make_hash(2)}};
  return m;
}

ModSyncStatus status(SyncState state, std::uint32_t done = 0, std::uint32_t total = 0) {
  ModSyncStatus s;
  s.state = state;
  s.completed = done;
  s.total = total;
  return s;
}

mf3::net::HostConfig host_base() {
  mf3::net::HostConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.world_session_nonce = 1001;
  return cfg;
}

mf3::net::ClientConfig client_base() {
  mf3::net::ClientConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xDD);  // other mods than the host
  return cfg;
}

constexpr std::uint16_t kPort = 27150;
const mf3::test::FoldSha kFoldSha;
const Hash256 kSaveHash = make_hash(0xC3);

struct Rig {
  MemNet mem;
  std::map<std::string, std::optional<Hash256>> host_saves{{"Lakeside", kSaveHash}};
  std::unique_ptr<NetMenuLobby> host;
  std::vector<std::unique_ptr<NetMenuLobby>> joins;

  Rig() { host = make(host_saves); }

  std::unique_ptr<NetMenuLobby> make(std::map<std::string, std::optional<Hash256>>& saves,
                                     IMenuSaveSink* sink = nullptr) {
    NetMenuLobby::Options o;
    o.lobby_save_sink = sink;
    o.lobby_save_sha256 = sink != nullptr ? &kFoldSha : nullptr;
    o.host_config = host_base();
    o.client_config = client_base();
    o.save_sha256 = [&saves](const std::string& name) -> std::optional<Hash256> {
      const auto it = saves.find(name);
      return it == saves.end() ? std::nullopt : it->second;
    };
    o.clock = [this] { return mem.net.now_ms(); };
    o.run_thread = false;
    return std::make_unique<NetMenuLobby>(std::make_unique<MemTransport>(mem), std::move(o));
  }

  NetMenuLobby& add_join(std::map<std::string, std::optional<Hash256>>& saves,
                         IMenuSaveSink* sink = nullptr) {
    joins.push_back(make(saves, sink));
    return *joins.back();
  }

  void pump(TimeMs step = 10) {
    mem.net.advance_by(step);
    host->pump_once(mem.net.now_ms());
    for (auto& j : joins) {
      j->pump_once(mem.net.now_ms());
    }
  }
  void pump_for(TimeMs total, TimeMs step = 10) {
    for (TimeMs t = 0; t < total; t += step) {
      pump(step);
    }
  }
  template <class Pred>
  bool pump_until(Pred pred, int max_steps = 300) {
    for (int i = 0; i < max_steps; ++i) {
      if (pred()) {
        return true;
      }
      pump();
    }
    return pred();
  }

  void open_host() {
    IMenuLobbyNet::HostParams p;
    p.name = "Ann";
    p.port = kPort;
    p.save_name = "Lakeside";
    REQUIRE_FALSE(host->host(p, make_manifest()).has_value());
    CHECK(host->state().phase == "hosting");
    REQUIRE(pump_until([&] { return host->state().phase == "lobby"; }));
  }
};

const IMenuLobbyNet::Player* find_player(const IMenuLobbyNet::State& st, const std::string& name) {
  for (const auto& p : st.players) {
    if (p.name == name) {
      return &p;
    }
  }
  return nullptr;
}

std::map<std::string, std::optional<Hash256>> matching_saves() { return {{"Lakeside", kSaveHash}}; }

}  // namespace

TEST_CASE("a join enters the lobby and sees the host's manifest, save and players",
          "[menulobbynet]") {
  Rig rig;
  rig.open_host();
  auto saves = matching_saves();
  NetMenuLobby& bob = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "127.0.0.1", kPort).has_value());
  CHECK(bob.state().phase == "connecting");
  CHECK(bob.state().role == "join");
  REQUIRE(rig.pump_until([&] {
    const auto st = bob.state();
    return st.phase == "lobby" && st.save_match == "match" && st.players.size() == 2;
  }));

  const auto st = bob.state();
  REQUIRE(st.manifest.has_value());
  CHECK(*mf3::core::encode_manifest(*st.manifest) == *mf3::core::encode_manifest(make_manifest()));
  CHECK(st.manifest_rev >= 1);
  CHECK(st.save_name == "Lakeside");
  CHECK(st.players[0].name == "Ann");
  CHECK_FALSE(st.players[0].self);
  CHECK(st.players[1].name == "Bob");
  CHECK(st.players[1].self);
  CHECK_FALSE(st.players[1].mod_status.has_value());  // the menu fills its own status

  const auto hs = rig.host->state();
  CHECK(hs.role == "host");
  CHECK(hs.save_name == "Lakeside");
  REQUIRE(hs.players.size() == 2);
  CHECK(hs.players[0].self);
  CHECK(hs.players[0].name == "Ann");
  CHECK(hs.players[1].name == "Bob");
  CHECK_FALSE(hs.players[1].ready);
}

TEST_CASE("a join whose local save differs sees a mismatch", "[menulobbynet]") {
  Rig rig;
  rig.open_host();
  std::map<std::string, std::optional<Hash256>> saves{{"Lakeside", make_hash(0x01)}};
  NetMenuLobby& bob = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return !bob.state().save_match.empty(); }));
  CHECK(bob.state().save_match == "mismatch");

  std::map<std::string, std::optional<Hash256>> none;
  NetMenuLobby& cid = rig.add_join(none);
  REQUIRE_FALSE(cid.join("Cid", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return !cid.state().save_match.empty(); }));
  CHECK(cid.state().save_match == "mismatch");
}

TEST_CASE("statuses and ready marks gate the start", "[menulobbynet]") {
  Rig rig;
  rig.open_host();
  auto saves = matching_saves();
  NetMenuLobby& bob = rig.add_join(saves);
  NetMenuLobby& cid = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  // A status reported before the lobby is entered is sent once it is.
  bob.report_mod_status(status(SyncState::Downloading, 1, 3));
  REQUIRE_FALSE(cid.join("Cid", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] {
    const auto st = rig.host->state();
    const auto* b = find_player(st, "Bob");
    return b != nullptr && b->mod_status.has_value() && find_player(st, "Cid") != nullptr;
  }));
  CHECK(find_player(rig.host->state(), "Bob")->mod_status->state == SyncState::Downloading);

  // Cid sees Bob's status through LOBBY_STATE.
  REQUIRE(rig.pump_until([&] {
    const auto st = cid.state();
    const auto* b = find_player(st, "Bob");
    return b != nullptr && b->mod_status && b->mod_status->completed == 1;
  }));

  auto err = rig.host->start();
  REQUIRE(err.has_value());
  CHECK(err->code == "NOT_READY");

  bob.set_ready(true);
  cid.set_ready(true);
  rig.pump_for(300);
  CHECK(find_player(rig.host->state(), "Bob")->ready);
  err = rig.host->start();
  REQUIRE(err.has_value());  // marked ready, but the mods are not
  CHECK(err->code == "NOT_READY");
  CHECK(err->detail == "mods");

  bob.report_mod_status(status(SyncState::Ready));
  cid.report_mod_status(status(SyncState::Ready));
  rig.pump_for(300);

  // The host's own mark reaches the joins.
  rig.host->set_ready(true);
  REQUIRE(rig.pump_until([&] { return cid.state().players.at(0).ready; }));

  CHECK_FALSE(rig.host->start().has_value());
  CHECK(rig.host->state().phase == "loading");
  CHECK(rig.host->state().start_requested);
  REQUIRE(
      rig.pump_until([&] { return bob.state().start_requested && cid.state().start_requested; }));
  CHECK(bob.state().phase == "loading");
}

TEST_CASE("loaded worlds open the session on both sides, then it can be handed over",
          "[menulobbynet]") {
  Rig rig;
  rig.open_host();
  auto saves = matching_saves();
  NetMenuLobby& bob = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return bob.state().save_match == "match"; }));
  bob.report_mod_status(status(SyncState::Ready));
  bob.set_ready(true);
  rig.pump_for(300);
  REQUIRE_FALSE(rig.host->start().has_value());
  REQUIRE(rig.pump_until([&] { return bob.state().start_requested; }));
  CHECK(rig.host->take_host() == nullptr);  // not started yet

  bob.loaded();
  REQUIRE(rig.pump_until([&] { return bob.state().session_start; }));
  CHECK(bob.state().phase == "started");
  REQUIRE(rig.pump_until([&] { return find_player(rig.host->state(), "Bob")->loaded; }));
  CHECK_FALSE(rig.host->state().session_start);  // the host's own world is not loaded yet

  rig.host->loaded();
  CHECK(rig.host->state().session_start);
  CHECK(rig.host->state().phase == "started");

  auto host = rig.host->take_host();
  REQUIRE(host != nullptr);
  CHECK(host->active_client_count() == 1);
  CHECK(rig.host->take_host() == nullptr);
  CHECK(rig.host->take_client() == nullptr);
  auto client = bob.take_client();
  REQUIRE(client != nullptr);
  CHECK(client->state() == mf3::net::ClientState::Running);
}

TEST_CASE("a join that loaded another save is refused by the host", "[menulobbynet]") {
  Rig rig;
  rig.open_host();
  std::map<std::string, std::optional<Hash256>> saves{{"Lakeside", make_hash(0x01)}};
  NetMenuLobby& bob = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return bob.state().save_match == "mismatch"; }));
  bob.report_mod_status(status(SyncState::Ready));
  bob.set_ready(true);
  rig.pump_for(300);
  REQUIRE_FALSE(rig.host->start().has_value());
  REQUIRE(rig.pump_until([&] { return bob.state().start_requested; }));
  bob.loaded();
  REQUIRE(rig.pump_until([&] { return bob.state().phase == "closed"; }));
  REQUIRE(bob.state().error.has_value());
  CHECK(bob.state().error->code == "disconnected");
  REQUIRE(rig.pump_until([&] { return rig.host->state().players.size() == 1; }));
}

TEST_CASE("leaving ends the lobby for the other side", "[menulobbynet]") {
  SECTION("the host leaves") {
    Rig rig;
    rig.open_host();
    auto saves = matching_saves();
    NetMenuLobby& bob = rig.add_join(saves);
    REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
    REQUIRE(rig.pump_until([&] { return bob.state().phase == "lobby"; }));
    rig.host->leave();
    CHECK(rig.host->state().phase == "idle");
    CHECK(rig.host->host_port() == 0);
    REQUIRE(rig.pump_until([&] { return bob.state().phase == "closed"; }));
    REQUIRE(bob.state().error.has_value());
    CHECK(bob.state().error->code == "disconnected");
    CHECK(bob.state().error->detail.starts_with("HOST_SHUTDOWN"));
    bob.leave();
    CHECK(bob.state().phase == "idle");
    CHECK_FALSE(bob.state().error.has_value());
  }
  SECTION("a join leaves") {
    Rig rig;
    rig.open_host();
    auto saves = matching_saves();
    NetMenuLobby& bob = rig.add_join(saves);
    REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
    REQUIRE(rig.pump_until([&] { return rig.host->state().players.size() == 2; }));
    bob.leave();
    REQUIRE(rig.pump_until([&] { return rig.host->state().players.size() == 1; }));
    CHECK(rig.host->state().phase == "lobby");
  }
}

TEST_CASE("errors of host and join are reported in the menu's vocabulary", "[menulobbynet]") {
  IMenuLobbyNet::HostParams p;
  p.name = "Ann";
  p.port = kPort;
  p.save_name = "Lakeside";

  SECTION("the port is taken") {
    Rig rig;
    rig.mem.refuse_bind = true;
    const auto err = rig.host->host(p, make_manifest());
    REQUIRE(err.has_value());
    CHECK(err->code == "port_in_use");
    CHECK(rig.host->state().phase == "idle");
  }
  SECTION("the save cannot be hashed") {
    Rig rig;
    rig.host_saves["Lakeside"] = std::nullopt;
    REQUIRE_FALSE(rig.host->host(p, make_manifest()).has_value());
    REQUIRE(rig.pump_until([&] { return rig.host->state().phase == "closed"; }));
    CHECK(rig.host->state().error->code == "save_unreadable");
    // A closed session does not block the next attempt.
    rig.host_saves["Lakeside"] = kSaveHash;
    REQUIRE_FALSE(rig.host->host(p, make_manifest()).has_value());
    REQUIRE(rig.pump_until([&] { return rig.host->state().phase == "lobby"; }));
    CHECK_FALSE(rig.host->state().error.has_value());
  }
  SECTION("nobody listens") {
    Rig rig;
    auto saves = matching_saves();
    NetMenuLobby& bob = rig.add_join(saves);
    REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
    REQUIRE(rig.pump_until([&] { return bob.state().phase == "closed"; }));
    CHECK(bob.state().error->code == "connect_failed");
  }
  SECTION("a session is already open") {
    Rig rig;
    rig.open_host();
    const auto err = rig.host->host(p, make_manifest());
    REQUIRE(err.has_value());
    CHECK(err->code == "busy");
    const auto err2 = rig.host->join("Ann", "host", kPort);
    REQUIRE(err2.has_value());
    CHECK(err2->code == "busy");
  }
  SECTION("bad requests") {
    Rig rig;
    CHECK(rig.host->join("", "host", kPort)->code == "bad_request");
    CHECK(rig.host->join("Bob", "", kPort)->code == "bad_request");
    CHECK(rig.host->join("Bob", "host", 0)->code == "bad_request");
    IMenuLobbyNet::HostParams no_save = p;
    no_save.save_name.clear();
    CHECK(rig.host->host(no_save, make_manifest())->code == "bad_request");
    CHECK(rig.host->start()->code == "NOT_READY");
  }
  SECTION("start with nobody in the lobby") {
    Rig rig;
    rig.open_host();
    const auto err = rig.host->start();
    REQUIRE(err.has_value());
    CHECK(err->code == "NOT_READY");
  }
}

TEST_CASE("the pump threads run a lobby over loopback TCP", "[menulobbynet][tcp]") {
  std::map<std::string, std::optional<Hash256>> saves{{"Lakeside", kSaveHash}};
  const auto options = [&saves] {
    NetMenuLobby::Options o;
    o.host_config = host_base();
    o.client_config = client_base();
    o.save_sha256 = [&saves](const std::string& name) -> std::optional<Hash256> {
      const auto it = saves.find(name);
      return it == saves.end() ? std::nullopt : it->second;
    };
    o.pump_interval_ms = 5;
    return o;
  };
  NetMenuLobby host(make_tcp_lobby_transport(), options());
  NetMenuLobby bob(make_tcp_lobby_transport(2000), options());

  IMenuLobbyNet::HostParams p;
  p.name = "Ann";
  p.port = 0;  // any free port
  p.save_name = "Lakeside";
  REQUIRE_FALSE(host.host(p, make_manifest()).has_value());
  const std::uint16_t port = host.host_port();
  REQUIRE(port != 0);

  const auto wait_for = [](auto pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      if (pred()) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return pred();
  };
  REQUIRE(wait_for([&] { return host.state().phase == "lobby"; }));
  REQUIRE_FALSE(bob.join("Bob", "127.0.0.1", port).has_value());
  REQUIRE(wait_for([&] {
    const auto st = bob.state();
    return st.phase == "lobby" && st.save_match == "match" && st.players.size() == 2;
  }));
  bob.report_mod_status(status(SyncState::Ready));
  bob.set_ready(true);
  REQUIRE(wait_for([&] {
    const auto st = host.state();
    return st.players.size() == 2 && st.players[1].ready && st.players[1].mod_status &&
           st.players[1].mod_status->state == SyncState::Ready;
  }));
  REQUIRE_FALSE(host.start().has_value());
  REQUIRE(wait_for([&] { return bob.state().start_requested; }));
  bob.loaded();
  host.loaded();
  REQUIRE(wait_for([&] { return bob.state().session_start && host.state().session_start; }));
}

TEST_CASE("a join requests a differing save once and retries on request", "[menulobbynet]") {
  Rig rig;  // the host has no save source: every request is refused
  rig.open_host();
  mf3::test::PackageDir dir;
  FolderLobbySaveSink sink(dir.path() / "save");
  std::map<std::string, std::optional<Hash256>> saves{{"Lakeside", make_hash(0x01)}};
  NetMenuLobby& bob = rig.add_join(saves, &sink);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return bob.state().save_transfer.state == "failed"; }));
  auto st = bob.state();
  CHECK(st.save_match == "mismatch");
  CHECK(st.save_transfer.error == "unavailable");
  CHECK(st.save_stored_name.empty());
  rig.pump_for(500);
  CHECK(bob.state().save_transfer.state == "failed");  // no automatic second request

  REQUIRE_FALSE(bob.fetch_save().has_value());
  CHECK(bob.state().save_transfer.state == "requested");
  const auto busy = bob.fetch_save();
  REQUIRE(busy.has_value());
  CHECK(busy->code == "busy");
  REQUIRE(rig.pump_until([&] { return bob.state().save_transfer.state == "failed"; }));
  CHECK_FALSE(std::filesystem::exists(dir.path() / "save" / "Lakeside.sav"));

  // A host without the transfer is never asked by a lobby that has no sink.
  std::map<std::string, std::optional<Hash256>> other{{"Lakeside", make_hash(0x02)}};
  NetMenuLobby& cid = rig.add_join(other);
  REQUIRE_FALSE(cid.join("Cid", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return cid.state().save_match == "mismatch"; }));
  rig.pump_for(200);
  CHECK(cid.state().save_transfer.state.empty());
  REQUIRE(cid.fetch_save().has_value());
}

TEST_CASE("the host kicks a join from the lobby", "[menulobbynet]") {
  Rig rig;
  rig.open_host();
  auto saves = matching_saves();
  NetMenuLobby& bob = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return rig.host->state().players.size() == 2; }));
  const auto hs = rig.host->state();
  CHECK(hs.players[0].id == 0);  // the host itself
  const std::uint32_t bob_id = hs.players[1].id;
  REQUIRE(bob_id != 0);

  const auto from_join = bob.kick(bob_id);
  REQUIRE(from_join.has_value());
  CHECK(from_join->code == "bad_request");
  const auto unknown = rig.host->kick(bob_id + 100);
  REQUIRE(unknown.has_value());
  CHECK(unknown->detail == "player");

  REQUIRE_FALSE(rig.host->kick(bob_id).has_value());
  CHECK(rig.host->state().players.size() == 1);
  REQUIRE(rig.pump_until([&] { return bob.state().phase == "closed"; }));
  REQUIRE(bob.state().error.has_value());
  CHECK(bob.state().error->code == "disconnected");
  CHECK(bob.state().error->detail.starts_with("KICKED"));
  CHECK(rig.host->state().phase == "lobby");
  CHECK(rig.host->kick(bob_id).has_value());  // gone
}

TEST_CASE("the host selects another save in the open lobby", "[menulobbynet][lobbychange]") {
  Rig rig;
  const Hash256 harbor = make_hash(0xE1);
  rig.host_saves["Harbor"] = harbor;
  rig.open_host();
  auto saves = matching_saves();
  saves["Harbor"] = harbor;
  NetMenuLobby& bob = rig.add_join(saves);
  REQUIRE_FALSE(bob.join("Bob", "host", kPort).has_value());
  REQUIRE(rig.pump_until([&] { return bob.state().save_match == "match"; }));
  bob.report_mod_status(status(SyncState::Ready));
  bob.set_ready(true);
  rig.host->set_ready(true);
  REQUIRE(rig.pump_until([&] { return find_player(rig.host->state(), "Bob")->ready; }));
  const std::uint32_t rev_before = bob.state().manifest_rev;

  // Refused outside a hosted lobby and without a name.
  CHECK(bob.change_save("Harbor", make_manifest()).has_value());
  CHECK(rig.host->change_save("", make_manifest()).has_value());

  ModSyncManifest manifest = make_manifest();
  manifest.mods.front().revision = 5;
  REQUIRE_FALSE(rig.host->change_save("Harbor", manifest).has_value());
  auto hs = rig.host->state();
  CHECK(hs.save_changing);
  CHECK(hs.save_name == "Lakeside");  // until the new save is hashed
  CHECK_FALSE(hs.players[0].ready);
  const auto refused = rig.host->start();
  REQUIRE(refused.has_value());
  CHECK(refused->detail == "save change");

  REQUIRE(rig.pump_until([&] {
    const auto st = bob.state();
    return st.save_name == "Harbor" && st.save_match == "match" && st.manifest_rev != rev_before;
  }));
  hs = rig.host->state();
  CHECK_FALSE(hs.save_changing);
  CHECK_FALSE(hs.save_change_error.has_value());
  CHECK(hs.save_name == "Harbor");
  REQUIRE(hs.manifest.has_value());
  CHECK(hs.manifest->mods.front().revision == 5);
  const auto* bob_row = find_player(hs, "Bob");
  REQUIRE(bob_row != nullptr);
  CHECK_FALSE(bob_row->ready);
  CHECK_FALSE(bob_row->mod_status.has_value());
  const auto bs = bob.state();
  REQUIRE(bs.manifest.has_value());
  CHECK(bs.manifest->mods.front().revision == 5);
  CHECK_FALSE(bs.players[1].ready);  // the join's own mark was cleared too
  rig.pump_for(200);
  CHECK_FALSE(find_player(rig.host->state(), "Bob")->ready);

  // A save the host cannot read keeps the selected one.
  REQUIRE_FALSE(rig.host->change_save("Missing", make_manifest()).has_value());
  REQUIRE(rig.pump_until([&] { return !rig.host->state().save_changing; }));
  hs = rig.host->state();
  REQUIRE(hs.save_change_error.has_value());
  CHECK(hs.save_change_error->code == "save_unreadable");
  CHECK(hs.save_name == "Harbor");
  CHECK(hs.phase == "lobby");
}
