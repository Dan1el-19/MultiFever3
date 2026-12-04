// End-to-end SyncDriver + LockstepHost/LockstepClient + GameSaveProvider resync tests
// (including B1: host reloads its own captured save before SESSION_START, and strict
// ordering: poll() -> take_events() -> apply world_session_nonce -> observe() -> advance_tick()).

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "fakes.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "mf3/sync/command_gate.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/peer_ports.hpp"
#include "mf3/sync/sync_driver.hpp"
#include "sha256_portable.hpp"

using namespace mf3::sync;
using namespace mf3::sync::test;
using namespace mf3::net;
using namespace mf3::bridge;
using mf3::core::CmdKind;
using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;
using mf3::core::Result;
using mf3::core::WorldNonce;
using mf3::test::PortableSha256;

namespace {

Hash256 hash_of(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 13U + i);
  }
  return h;
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const char* name) {
    static std::atomic<std::uint64_t> seq{0};
    // Another test process (ctest -j) must not use the same directory (and delete it).
    static const std::uint64_t process_token = std::random_device{}();
    path = std::filesystem::temp_directory_path() /
           ("mf3_sync_resync_test_" + std::string(name) + "_" + std::to_string(process_token) +
            "_" + std::to_string(++seq));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct WorldSnapshot {
  std::uint64_t sim_steps = 0;
  std::int64_t balance = 0;
  std::uint64_t entities = 0;
  std::uint64_t cmd_hash = 0;
};

void write_world_file(const std::filesystem::path& p, const FakeGame& g) {
  WorldSnapshot snap{
      .sim_steps = g.sim_steps,
      .balance = g.balance,
      .entities = g.entities,
      .cmd_hash = g.cmd_hash,
  };
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  REQUIRE(out.is_open());
  out.write(reinterpret_cast<const char*>(&snap), sizeof(snap));
  // Pad to ~8 KiB so zstd compression + chunk streaming are exercised meaningfully.
  std::vector<char> pad(8192, static_cast<char>(snap.sim_steps & 0xFFU));
  out.write(pad.data(), static_cast<std::streamsize>(pad.size()));
  REQUIRE(out.good());
}

bool read_world_file(const std::filesystem::path& p, FakeGame& g) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return false;
  WorldSnapshot snap{};
  in.read(reinterpret_cast<char*>(&snap), sizeof(snap));
  if (!in) return false;
  g.sim_steps = snap.sim_steps;
  g.balance = snap.balance;
  g.entities = snap.entities;
  g.cmd_hash = snap.cmd_hash;
  g.requested = 0;
  g.wait = 0;
  g.corrupt = false;
  g.skew = 0;
  return true;
}

// Simulates TF3's async app.saveGame / app.loadGame on disk for one peer.
class FakeGameSaveDriver final : public IGameSaveDriver {
 public:
  explicit FakeGameSaveDriver(FakeGame& game) : game_(game) {}

  int save_polls = 2;
  int load_polls = 2;
  int fail_first_n_saves = 0;
  bool fail_load = false;
  bool tamper_file_on_load = false;

  int saves_started = 0;
  int loads_started = 0;
  int host_loads_completed = 0;
  int client_loads_completed = 0;

  Result<void> start_save(const SaveRequest& req) override {
    ++saves_started;
    saves_[req.transfer_id] = SaveOp{.req = req, .polls_left = save_polls};
    return {};
  }

  Result<GameOpState> poll_save(std::uint64_t transfer_id) override {
    const auto it = saves_.find(transfer_id);
    if (it == saves_.end()) return fail(Errc::NotFound);
    if (it->second.polls_left > 0) {
      --it->second.polls_left;
      return GameOpState::Pending;
    }
    if (!it->second.finished) {
      it->second.finished = true;
      if (fail_first_n_saves > 0) {
        --fail_first_n_saves;
        it->second.state = GameOpState::Failed;
      } else {
        write_world_file(it->second.req.save_path, game_);
        it->second.state = GameOpState::Succeeded;
      }
    }
    return it->second.state;
  }

  void cancel_save(std::uint64_t transfer_id) noexcept override { saves_.erase(transfer_id); }

  Result<void> start_load(const LoadRequest& req) override {
    ++loads_started;
    loads_[req.transfer_id] = LoadOp{.req = req, .polls_left = load_polls};
    return {};
  }

  Result<GameOpState> poll_load(std::uint64_t transfer_id) override {
    const auto it = loads_.find(transfer_id);
    if (it == loads_.end()) return fail(Errc::NotFound);
    if (it->second.polls_left > 0) {
      --it->second.polls_left;
      return GameOpState::Pending;
    }
    if (!it->second.finished) {
      it->second.finished = true;
      if (fail_load || !read_world_file(it->second.req.save_path, game_)) {
        it->second.state = GameOpState::Failed;
      } else {
        if (tamper_file_on_load) {
          std::ofstream bad(it->second.req.save_path, std::ios::binary | std::ios::in);
          const char x = '!';
          bad.seekp(0);
          bad.write(&x, 1);
        }
        if (it->second.req.is_host) {
          ++host_loads_completed;
        } else {
          ++client_loads_completed;
        }
        it->second.state = GameOpState::Succeeded;
      }
    }
    return it->second.state;
  }

  void cancel_load(std::uint64_t transfer_id) noexcept override { loads_.erase(transfer_id); }

 private:
  struct SaveOp {
    SaveRequest req;
    int polls_left = 0;
    bool finished = false;
    GameOpState state = GameOpState::Pending;
  };
  struct LoadOp {
    LoadRequest req;
    int polls_left = 0;
    bool finished = false;
    GameOpState state = GameOpState::Pending;
  };

  FakeGame& game_;
  std::map<std::uint64_t, SaveOp> saves_;
  std::map<std::uint64_t, LoadOp> loads_;
};

struct ResyncRig {
  TempDir host_dir{"host"};
  TempDir client_dir{"client"};
  PortableSha256 sha;
  InMemoryNetwork net;

  FakeGame h_game;
  FakeEncoder h_enc;
  CommandGate h_gate{h_enc, nullptr};
  FakeGameSaveDriver h_save_drv{h_game};
  std::vector<WorldNonce> h_nonces;
  std::unique_ptr<GameSaveProvider> h_provider;
  std::unique_ptr<LockstepHost> host;
  std::unique_ptr<SyncDriver> h_driver;
  std::vector<SyncEvent> h_events;

  FakeGame c_game;
  FakeEncoder c_enc;
  CommandGate c_gate{c_enc, nullptr};
  FakeGameSaveDriver c_save_drv{c_game};
  std::vector<WorldNonce> c_nonces;
  std::unique_ptr<GameSaveProvider> c_provider;
  std::unique_ptr<LockstepClient> client;
  std::unique_ptr<SyncDriver> c_driver;
  std::vector<SyncEvent> c_events;

  // Tracks whether host applied HostResyncCompleted nonce strictly before the next advance_tick().
  WorldNonce host_applied_nonce = 77;
  bool host_tick_before_nonce = false;
  bool saw_host_resync_completed = false;
  bool saw_client_resync_completed = false;
  std::uint64_t next_addr = 0x20000;

  ResyncRig() {
    SaveProviderConfig hpc;
    hpc.save_dir = host_dir.path;
    hpc.process_id = 1001;
    hpc.on_world_nonce = [this](WorldNonce n) { h_nonces.push_back(n); };
    h_provider = std::make_unique<GameSaveProvider>(sha, h_save_drv, std::move(hpc));

    SaveProviderConfig cpc;
    cpc.save_dir = client_dir.path;
    cpc.process_id = 2002;
    cpc.on_world_nonce = [this](WorldNonce n) { c_nonces.push_back(n); };
    c_provider = std::make_unique<GameSaveProvider>(sha, c_save_drv, std::move(cpc));

    HostConfig hc;
    hc.game_build = 40444;
    hc.mf3_version = 0x00010000U;
    hc.hook_set_sha256 = hash_of(1);
    hc.mod_set_sha256 = hash_of(2);
    hc.save_sha256 = hash_of(3);
    hc.world_session_nonce = 77;
    hc.input_delay_ticks = 2;
    hc.max_lead_ticks = 6;
    hc.state_sum_interval_ticks = 5;
    hc.tick_rate_hz = 5;
    hc.auto_resync_on_desync = true;
    hc.resync_retry_delay_ms = 50;

    ClientConfig cc;
    cc.game_build = 40444;
    cc.mf3_version = 0x00010000U;
    cc.hook_set_sha256 = hash_of(1);
    cc.mod_set_sha256 = hash_of(2);
    cc.save_sha256 = hash_of(3);
    cc.player_name = "Bob";

    host = std::make_unique<LockstepHost>(hc, h_provider.get(), &sha);
    auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 10});
    client = std::make_unique<LockstepClient>(std::move(cs), cc, c_provider.get(), &sha);
    REQUIRE(host->accept_connection(std::move(hs), net.now_ms()).has_value());
    REQUIRE(client->start(net.now_ms()).has_value());

    h_driver = std::make_unique<SyncDriver>(
        std::make_unique<HostPort>(*host, hc.default_company_id, hc.tick_rate_hz,
                                   hc.state_sum_interval_ticks, /*resync_enabled=*/true),
        h_gate, h_game, h_game, h_game);
    c_driver =
        std::make_unique<SyncDriver>(std::make_unique<ClientPort>(*client, /*resync_enabled=*/true),
                                     c_gate, c_game, c_game, c_game);

    for (int i = 0; i < 40 && client->state() != ClientState::LoadingSave; ++i) {
      step(10, false);
    }
    REQUIRE(client->state() == ClientState::LoadingSave);
    REQUIRE(client->notify_save_loaded(hc.save_sha256, true).has_value());
    for (int i = 0; i < 40 && client->state() != ClientState::Running; ++i) {
      step(10, false);
    }
    REQUIRE(client->state() == ClientState::Running);
    h_driver->begin();
    c_driver->begin();
  }

  ~ResyncRig() {
    // Destroy sessions before providers (docs/SAVE_PROVIDER.md §2 pkt 7).
    h_driver.reset();
    c_driver.reset();
    host.reset();
    client.reset();
    h_provider.reset();
    c_provider.reset();
  }

  void step(mf3::net::TimeMs ms, bool drivers = true) {
    net.advance_by(ms);
    const auto now = net.now_ms();
    const auto prev_tick = h_driver ? h_driver->last_completed_tick() : std::nullopt;
    if (drivers) {
      h_driver->pump(now);
      // Verify host did not advance ticks with a new nonce before take_events() applied it!
      if (host->nonce() != host_applied_nonce && h_driver->last_completed_tick() != prev_tick) {
        host_tick_before_nonce = true;
      }
    } else {
      host->poll(now);
    }
    // Required host order (docs/SAVE_PROVIDER.md §2 pkt 5):
    // poll() -> take_events() -> apply world_session_nonce -> observe() -> next pump advance_tick.
    for (const auto& ev : host->take_events()) {
      if (const auto* done = std::get_if<HostResyncCompleted>(&ev)) {
        host_applied_nonce = done->new_world_session_nonce;
        saw_host_resync_completed = true;
      }
      h_driver->observe(ev);
    }
    if (drivers) {
      c_driver->pump(now);
    } else {
      client->poll(now);
    }
    for (const auto& ev : client->take_events()) {
      if (std::holds_alternative<ClientResyncCompleted>(ev)) {
        saw_client_resync_completed = true;
      }
      c_driver->observe(ev);
    }
    if (drivers) {
      for (auto& e : h_driver->take_events()) h_events.push_back(std::move(e));
      for (auto& e : c_driver->take_events()) c_events.push_back(std::move(e));
    }
  }

  void pump_for(int iterations, mf3::net::TimeMs dt = 25) {
    for (int i = 0; i < iterations; ++i) {
      step(dt, true);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  void pump_until_aligned(mf3::core::Tick min_tick, int max_steps = 200) {
    for (int i = 0; i < max_steps; ++i) {
      if (h_driver->last_completed_tick().has_value() &&
          h_driver->last_completed_tick() == c_driver->last_completed_tick() &&
          *h_driver->last_completed_tick() >= min_tick) {
        return;
      }
      step(15, true);
    }
  }

  Verdict host_build(std::uint8_t variant, std::uint64_t token) {
    const std::uint64_t addr = next_addr;
    next_addr += 0x1000;
    put_command(addr, 24);
    h_enc.prepared[addr] = EncodedCommand{
        .kind = CmdKind::ApiCmd, .data = {1, variant}, .bbox = {}, .local_token = token};
    return h_gate.on_add(mf3::bridge::AddCall{.command = addr}, fake_read);
  }
};

}  // namespace

TEST_CASE("SyncDriver full resync with GameSaveProvider reloads host (B1) and resumes lockstep",
          "[sync][resync]") {
  ResyncRig rig;

  // Run normal lockstep first.
  REQUIRE(rig.host_build(1, 101) == Verdict::Suppress);
  rig.pump_for(30, 50);
  REQUIRE(rig.h_game.same_world_as(rig.c_game));
  REQUIRE(rig.h_driver->state() == SyncState::Running);
  REQUIRE(rig.c_driver->state() == SyncState::Running);

  // Provoke divergence on the client, then submit a command so the next STATE_SUM diverges.
  rig.c_game.skew = 9999;
  REQUIRE(rig.host_build(2, 102) == Verdict::Suppress);

  bool saw_resyncing = false;
  bool rejected_during_resync = false;
  for (int i = 0; i < 400 && !(rig.saw_host_resync_completed && rig.saw_client_resync_completed);
       ++i) {
    rig.step(25, true);
    if (rig.h_driver->state() == SyncState::Resyncing) {
      saw_resyncing = true;
      if (!rejected_during_resync) {
        // Player action during resync must be rejected locally (never silently dropped).
        REQUIRE(rig.host_build(3, 555) == Verdict::Suppress);
        rejected_during_resync = true;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  REQUIRE(saw_resyncing);
  REQUIRE(rig.saw_host_resync_completed);
  REQUIRE(rig.saw_client_resync_completed);
  CHECK_FALSE(rig.host_tick_before_nonce);

  // B1: host reloaded its own captured save before SESSION_START.
  CHECK(rig.h_save_drv.saves_started == 1);
  CHECK(rig.h_save_drv.host_loads_completed == 1);
  CHECK(rig.c_save_drv.client_loads_completed == 1);
  REQUIRE_FALSE(rig.h_nonces.empty());
  REQUIRE_FALSE(rig.c_nonces.empty());
  CHECK(rig.h_nonces.back() == rig.host->nonce());
  CHECK(rig.c_nonces.back() == rig.client->nonce());
  CHECK(rig.host->nonce() == rig.client->nonce());
  CHECK(rig.host->nonce() != 77);

  // Command queued during resync received a local CommandRejected(OutOfOrder) for token 555.
  bool found_555 = false;
  for (const auto& ev : rig.h_events) {
    if (const auto* r = std::get_if<CommandRejected>(&ev); r != nullptr && r->local_token == 555) {
      CHECK_FALSE(r->by_host);
      CHECK(r->local_error == Errc::OutOfOrder);
      found_555 = true;
    }
  }
  CHECK(found_555);

  // Both drivers resumed Running and continue matching STATE_SUM in the new epoch.
  REQUIRE(rig.h_driver->state() == SyncState::Running);
  REQUIRE(rig.c_driver->state() == SyncState::Running);
  REQUIRE(rig.host_build(4, 200) == Verdict::Suppress);
  rig.pump_until_aligned(10);
  CHECK(rig.h_driver->state() == SyncState::Running);
  CHECK(rig.c_driver->state() == SyncState::Running);
  REQUIRE(rig.h_driver->last_completed_tick().has_value());
  CHECK(rig.h_driver->last_completed_tick() == rig.c_driver->last_completed_tick());
  CHECK(rig.h_game.same_world_as(rig.c_game));
  CHECK(rig.h_provider->active_snapshot_count() == 0);
}

TEST_CASE("SyncDriver recovers when host capture fails once and retries with new transfer_id",
          "[sync][resync]") {
  ResyncRig rig;
  rig.h_save_drv.fail_first_n_saves = 1;

  rig.c_game.skew = 4242;
  REQUIRE(rig.host_build(1, 10) == Verdict::Suppress);

  for (int i = 0; i < 400 && !(rig.saw_host_resync_completed && rig.saw_client_resync_completed);
       ++i) {
    rig.step(25, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  REQUIRE(rig.saw_host_resync_completed);
  REQUIRE(rig.saw_client_resync_completed);
  CHECK(rig.h_save_drv.saves_started == 2);
  CHECK(rig.h_save_drv.host_loads_completed == 1);
  rig.pump_until_aligned(5);
  CHECK(rig.h_driver->state() == SyncState::Running);
  CHECK(rig.c_driver->state() == SyncState::Running);
  REQUIRE(rig.h_driver->last_completed_tick().has_value());
  CHECK(rig.h_driver->last_completed_tick() == rig.c_driver->last_completed_tick());
  CHECK(rig.h_game.same_world_as(rig.c_game));
}

TEST_CASE("SyncDriver halts cleanly when host B1 load fails", "[sync][resync]") {
  ResyncRig rig;
  rig.h_save_drv.fail_load = true;

  rig.c_game.skew = 7777;
  REQUIRE(rig.host_build(1, 11) == Verdict::Suppress);

  for (int i = 0; i < 300 && rig.h_driver->state() != SyncState::Halted; ++i) {
    rig.step(25, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  CHECK(rig.h_driver->state() == SyncState::Halted);
  CHECK(rig.host->halted());
  // Pump a few more times so client receives RESYNC_ABORT + DISCONNECT.
  rig.pump_for(20, 25);
  CHECK(rig.c_driver->state() == SyncState::Halted);
  CHECK(rig.h_provider->active_snapshot_count() == 0);
}
