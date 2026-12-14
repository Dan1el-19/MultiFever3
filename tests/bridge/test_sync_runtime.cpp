// The runtime end to end without the game: fake Add arguments in this process's memory, a
// fake original Add, a fake game counter. Loopback (one instance) and host + join over the
// in-memory network (the in-game test of two instances, minus the game).

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>

#include "../support/sha256_portable.hpp"
#include "../support/temp_token.hpp"
#include "fake_add.hpp"
#include "mem_lobby_transport.hpp"
#include "mf3/bridge/flight_dump.hpp"
#include "mf3/bridge/handshake_hashes.hpp"
#include "mf3/bridge/lua_bridge.hpp"
#include "mf3/bridge/menu_lobby_net.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/bridge/sync_runtime.hpp"
#include "mf3/core/cmd/api_cmd.hpp"
#include "mf3/net/memory_transport.hpp"

using namespace mf3::bridge;
using namespace mf3::bridge::test;
using mf3::sync::Verdict;

namespace {

std::uint32_t g_thread = 1;
std::uint32_t current_thread() noexcept { return g_thread; }

struct Env final : ISyncEnv {
  std::optional<std::int64_t> counter = 1000;
  std::optional<std::int64_t> ticks;
  std::optional<std::int64_t> world_entity;
  std::uint64_t update_calls = 0;
  bool has_update_calls = false;
  bool has_world_lifecycle = false;
  bool world_active = false;
  std::uint64_t world_generation = 0;
  std::uint64_t world_stop_count = 0;
  std::vector<std::string> lines;
  std::uint64_t nonce = 0;
  std::optional<std::int64_t> update_count() noexcept override { return counter; }
  WorldSnapshot world_snapshot() noexcept override {
    return WorldSnapshot{
        .update_count = counter,
        .tick_count = ticks,
        .world_entity = world_entity,
        .update_calls = update_calls,
        .has_update_calls = has_update_calls,
        .has_world_lifecycle = has_world_lifecycle,
        .world_active = world_active,
        .world_generation = world_generation,
        .world_stop_count = world_stop_count,
    };
  }
  void log(std::string_view line) noexcept override { lines.emplace_back(line); }
  void world_nonce(std::uint64_t n) noexcept override { nonce = n; }

  [[nodiscard]] bool logged(std::string_view part) const {
    for (const auto& l : lines) {
      if (l.find(part) != std::string::npos) return true;
    }
    return false;
  }
  [[nodiscard]] std::size_t count(std::string_view part) const {
    std::size_t n = 0;
    for (const auto& l : lines) {
      if (l.find(part) != std::string::npos) ++n;
    }
    return n;
  }
};

// One game process: environment, original Add and the runtime.
struct Instance {
  Env env;
  FakeOriginal original;
  std::unique_ptr<SyncRuntime> runtime;
  std::vector<std::unique_ptr<FakeCall>> calls;

  Instance(SyncOptions options) {
    g_thread = 1;
    runtime = std::make_unique<SyncRuntime>(std::move(options), env, original, real_read,
                                            real_write, current_thread);
    runtime->set_ui_thread(1);
  }

  FakeCall& add(std::uint8_t type, std::size_t revisions = 1, std::uint64_t functor = 0x77) {
    calls.push_back(std::make_unique<FakeCall>(type, revisions, true, functor));
    return *calls.back();
  }
};

SyncOptions loopback() {
  SyncOptions o;
  o.mode = mf3::bridge::SyncMode::Loopback;
  o.sum_interval_ticks = 5;
  return o;
}

// Pumps for `ms` of game time in steps of 50 ms; the game advances `per_step` updates per
// step unless paused.
void run(Instance& i, mf3::sync::TimeMs& now, int steps, int per_step = 1, bool game_runs = true) {
  for (int s = 0; s < steps; ++s) {
    now += 50;
    if (game_runs && i.env.counter) *i.env.counter += per_step;
    i.runtime->pump(now);
  }
}

// A world as the game was seen to run it (A2 commands.log, 2026-12-04): while it runs, the
// script update is called every 200 ms, paused or not; in the main menu it is not called.
void world(Instance& game, mf3::sync::TimeMs& now, int steps, bool updating) {
  for (int s = 0; s < steps; ++s) {
    now += 50;
    if (updating && s % 4 == 0) {
      ++game.env.update_calls;
      if (game.env.counter) ++*game.env.counter;
    }
    game.runtime->pump(now);
  }
}

// Loading a world: ONE update call (it publishes the counter), then none for 11 s.
void load_world(Instance& game, mf3::sync::TimeMs& now, std::int64_t counter) {
  game.env.has_update_calls = true;
  game.env.counter = counter;
  ++game.env.update_calls;
  world(game, now, 220, false);
}

SyncOptions lone_host() {
  SyncOptions o;
  o.mode = mf3::bridge::SyncMode::Host;
  o.port = 0;
  return o;
}

}  // namespace

TEST_CASE("nothing happens before a world is there", "[runtime]") {
  Instance game(loopback());
  game.env.counter = std::nullopt;
  mf3::sync::TimeMs now = 0;
  run(game, now, 10);
  CHECK(game.runtime->status().state == RuntimeState::WaitingForWorld);
  FakeCall build(52);
  CHECK(game.runtime->on_add(build.call()) == Verdict::PassToGame);  // pass-through
  CHECK(game.original.calls.empty());
}

TEST_CASE("loopback: a command is suppressed, sequenced and executed at its tick", "[runtime]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  CHECK(game.env.nonce == 1);

  FakeCall& build = game.add(52, 2);
  CHECK(game.runtime->on_add(build.call()) == Verdict::Suppress);
  CHECK(game.original.calls.empty());               // not at the time of the action
  CHECK(FakeCall::get(build.command.data()) == 0);  // the arguments moved into the store
  CHECK(game.runtime->status().pending == 1);

  run(game, now, 40);  // 2 s: input delay 2 ticks of 200 ms
  REQUIRE(game.original.calls.size() == 1);
  CHECK(FakeCall::get(game.original.calls[0].function.data()) == 0x77);  // callback intact
  CHECK(game.original.calls[0].list == build.list);
  CHECK(game.runtime->status().pending == 0);
  CHECK(game.runtime->status().deferred.released == 1);
  CHECK(game.runtime->executor().remote_refused() == 0);
}

TEST_CASE("loopback: commands run in the order they were given", "[runtime]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  for (std::uint64_t id = 1; id <= 5; ++id) {
    FakeCall& c = game.add(24, 1, id);
    CHECK(game.runtime->on_add(c.call()) == Verdict::Suppress);
    run(game, now, 1);
  }
  run(game, now, 60);
  REQUIRE(game.original.calls.size() == 5);
  for (std::uint64_t id = 1; id <= 5; ++id) {
    CHECK(FakeCall::get(game.original.calls[id - 1].function.data()) == id);
  }
}

TEST_CASE("a call from another thread is not player input", "[runtime]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  FakeCall build(52);
  g_thread = 99;  // not the UI thread
  CHECK(game.runtime->on_add(build.call()) == Verdict::PassToGame);
  g_thread = 1;
  CHECK(game.runtime->classifier().other_thread_calls() == 1);
  CHECK(game.runtime->status().gate.passed_simulation == 1);
}

TEST_CASE("pause: ticks go on, the counter stands, commands of a paused tick still run",
          "[runtime][pause]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 8);
  REQUIRE(game.runtime->host() != nullptr);
  const auto stepped_running = game.runtime->clock().stepped_ticks();
  CHECK(stepped_running > 0);

  REQUIRE(game.runtime->host()->set_pause(true).has_value());
  run(game, now, 12);  // the pause takes effect at its tick
  const auto stepped_at_pause = game.runtime->clock().stepped_ticks();
  const auto tick_at_pause = *game.runtime->status().last_tick;

  // The game's counter stands (paused), the session's ticks do not.
  FakeCall& buy = game.add(42, 1, 0x42);
  CHECK(game.runtime->on_add(buy.call()) == Verdict::Suppress);
  run(game, now, 40, 0, /*game_runs=*/false);
  CHECK(*game.runtime->status().last_tick > tick_at_pause + 5);
  CHECK(game.runtime->clock().stepped_ticks() == stepped_at_pause);  // no mapping in a pause
  REQUIRE(game.original.calls.size() == 1);                          // and it ran, in the pause
  CHECK(FakeCall::get(game.original.calls[0].function.data()) == 0x42);
  CHECK(game.runtime->status().state == RuntimeState::Running);

  // Unpaused: the mapping resumes.
  REQUIRE(game.runtime->host()->set_pause(false).has_value());
  run(game, now, 30);
  CHECK(game.runtime->clock().stepped_ticks() > stepped_at_pause);
  CHECK_FALSE(game.runtime->clock().world_changed());
}

TEST_CASE("the tool is closed before the tick: the callback is not called", "[runtime][callback]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  FakeCall& build = game.add(52);
  REQUIRE(game.runtime->on_add(build.call()) == Verdict::Suppress);

  build.control.uses = 0;  // the player changed the tool; its CmdProgress is gone
  run(game, now, 40);
  REQUIRE(game.original.calls.size() == 1);  // the command still ran
  CHECK(game.original.calls[0].function == std::array<std::byte, kFunctionSize>{});
  CHECK(game.runtime->status().deferred.released_no_callback == 1);
}

TEST_CASE("a command the host refuses reaches the callback as a failure", "[runtime][callback]") {
  auto options = loopback();
  options.max_cmd_data_bytes = 4;  // the opaque ticket is 9 bytes: refused
  Instance game(std::move(options));
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  FakeCall& build = game.add(52, 1);
  const auto revision = build.revisions[0];
  REQUIRE(game.runtime->on_add(build.call()) == Verdict::Suppress);

  run(game, now, 10);
  REQUIRE(game.original.calls.size() == 1);  // handed to the game, but spoiled
  REQUIRE(game.original.calls[0].revisions.size() == 1);
  CHECK(game.original.calls[0].revisions[0] != revision);
  CHECK(FakeCall::get(game.original.calls[0].function.data()) == 0x77);
  CHECK(game.runtime->status().deferred.released_failed == 1);
  CHECK(game.env.logged("command rejected"));
  CHECK(game.env.logged("locally error=too large"));
}

TEST_CASE("stop releases pending commands and ends interception", "[runtime]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  FakeCall& a = game.add(52);
  FakeCall& b = game.add(24);
  REQUIRE(game.runtime->on_add(a.call()) == Verdict::Suppress);
  REQUIRE(game.runtime->on_add(b.call()) == Verdict::Suppress);

  game.runtime->stop("test");
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.original.calls.size() == 2);
  FakeCall& c = game.add(52);
  CHECK(game.runtime->on_add(c.call()) == Verdict::PassToGame);  // single player again
  run(game, now, 10);
  CHECK(game.original.calls.size() == 2);  // a stopped runtime does nothing more
}

TEST_CASE("another world ends the session", "[runtime]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  run(game, now, 20);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  game.env.counter = 3;  // a save with a smaller counter was loaded
  run(game, now, 10, 0);
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.logged("world changed"));
}

namespace {

// Host and join runtimes of two game processes on an in-memory link.
struct Pair {
  mf3::net::InMemoryNetwork net;
  std::unique_ptr<Instance> host;
  std::unique_ptr<Instance> join;

  explicit Pair(bool intercept, bool allow_force_desync = false, bool opaque = false) {
    auto [client_stream, host_stream] =
        net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});
    SyncOptions h;
    h.mode = mf3::bridge::SyncMode::Host;
    h.intercept = intercept;
    h.opaque_commands = opaque;
    h.allow_force_desync = allow_force_desync;
    h.sum_interval_ticks = 5;
    h.prepared_stream = std::move(host_stream);
    SyncOptions j;
    j.intercept = intercept;
    j.opaque_commands = opaque;
    j.sum_interval_ticks = 5;
    j.mode = mf3::bridge::SyncMode::Join;
    j.prepared_stream = std::move(client_stream);
    host = std::make_unique<Instance>(std::move(h));
    join = std::make_unique<Instance>(std::move(j));
    join->env.counter = 5000;  // the two games are at different counters
  }

  void run(int steps) {
    for (int s = 0; s < steps; ++s) {
      net.advance_by(50);
      const auto now = net.now_ms();
      if (host->env.counter) ++*host->env.counter;
      if (join->env.counter) ++*join->env.counter;
      host->runtime->pump(now);
      join->runtime->pump(now);
    }
  }
};

}  // namespace

TEST_CASE("two instances: a shadow session ticks, agrees on the sums and leaves the game alone",
          "[runtime][pair]") {
  Pair pair(/*intercept=*/false);
  pair.run(400);  // 20 s

  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);
  const auto host_tick = pair.host->runtime->status().last_tick;
  const auto join_tick = pair.join->runtime->status().last_tick;
  REQUIRE((host_tick && join_tick));
  CHECK(*host_tick > 30);
  CHECK(*join_tick + 10 >= *host_tick);
  // Same lockstep clock on both, whatever the game counters are.
  CHECK(pair.host->runtime->clock().stepped_ticks() > 20);
  CHECK(pair.join->runtime->clock().stepped_ticks() > 20);

  // Shadow: the player's command is not touched.
  FakeCall build(52);
  CHECK(pair.host->runtime->on_add(build.call()) == Verdict::PassToGame);
  CHECK(FakeCall::get(build.command.data()) != 0);
  CHECK_FALSE(pair.host->env.logged("DESYNC"));
  CHECK_FALSE(pair.join->env.logged("DESYNC"));
}

TEST_CASE("two instances: the speed button of a client becomes a session pause",
          "[runtime][pair]") {
  Pair pair(/*intercept=*/true);
  pair.run(60);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);

  FakeCall& pause = pair.join->add(kGameSetSpeedType, 0);
  const std::int32_t zero = 0;
  std::memcpy(pause.data.data(), &zero, sizeof zero);
  CHECK(pair.join->runtime->on_add(pause.call()) == Verdict::Suppress);
  CHECK(pair.join->original.calls.empty());

  pair.run(60);
  CHECK(pair.host->runtime->clock().paused());
  CHECK(pair.join->runtime->clock().paused());
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
}

TEST_CASE("two instances: any other command is refused while the codec is missing",
          "[runtime][pair]") {
  Pair pair(/*intercept=*/true);
  pair.run(60);
  FakeCall build(52);
  CHECK(pair.host->runtime->on_add(build.call()) == Verdict::Suppress);
  CHECK(FakeCall::get(build.command.data()) != 0);  // nothing was taken, nothing ran
  pair.run(10);
  CHECK(pair.host->original.calls.empty());
  CHECK(pair.host->env.logged("suppressed and not sent"));
  CHECK(pair.host->runtime->status().gate.dropped == 1);
}

TEST_CASE("two instances: a command only one side can run ends as a detected desync",
          "[runtime][pair]") {
  Pair pair(/*intercept=*/true, /*allow_force_desync=*/false, /*opaque=*/true);
  pair.run(60);
  FakeCall& build = pair.host->add(52);
  REQUIRE(pair.host->runtime->on_add(build.call()) == Verdict::Suppress);
  pair.run(200);

  // The host ran its own command, the client could not rebuild it: exec digests differ.
  CHECK(pair.host->original.calls.size() == 1);
  CHECK(pair.join->runtime->executor().remote_refused() == 1);
  CHECK((pair.host->env.logged("DESYNC") || pair.host->env.logged("STOPPED")));
  CHECK(pair.host->runtime->status().state == RuntimeState::Stopped);
}

namespace {

struct ResyncTempDir {
  std::filesystem::path path;
  explicit ResyncTempDir(const char* tag) {
    static std::atomic<std::uint64_t> seq{0};
    // Another test process (ctest -j) must not use the same directory.
    path = std::filesystem::temp_directory_path() /
           ("mf3_runtime_resync_test_" + std::string(tag) + "_" + mf3::test::process_token() + "_" +
            std::to_string(++seq));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~ResyncTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct LuaSaveLoop {
  SaveBridgeChannel& ch;
  std::filesystem::path save_dir;
  std::optional<std::int64_t>& counter;
  std::int64_t& saved_u;
  std::uint64_t gen = 0;
  std::string fail_save_detail;  // when set, the save is reported as failed with this detail
  bool write_file = true;        // false: the game reports the save done but wrote no file

  void poll() {
    if (gen == 0) {
      const auto hello = ch.handle_ipc("resync.hello");
      if (hello.starts_with("OK:")) {
        gen = std::stoull(hello.substr(3));
      }
      return;
    }
    const auto reply = ch.handle_ipc("resync.poll:" + std::to_string(gen));
    if (reply.starts_with("SAVE:")) {
      const std::size_t p1 = reply.find(':', 5);
      const std::string tid = reply.substr(5, p1 - 5);
      const std::string name = reply.substr(p1 + 1);
      if (!fail_save_detail.empty()) {
        CHECK(ch.handle_ipc("resync.done:" + tid + ":save:err:" + fail_save_detail) == "OK");
        return;
      }
      if (write_file) {
        std::ofstream out(save_dir / (name + ".sav"), std::ios::binary | std::ios::trunc);
        const std::string payload(4096, 'R');
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
      }
      saved_u = counter.value_or(0);
      if (counter) *counter += 50;
      CHECK(ch.handle_ipc("resync.done:" + tid + ":save:ok:0:" + std::to_string(saved_u) + ":" +
                          std::to_string(saved_u)) == "OK");
    } else if (reply.starts_with("LOAD:")) {
      const std::size_t p1 = reply.find(':', 5);
      const std::size_t p2 = reply.find(':', p1 + 1);
      const std::size_t p3 = reply.find(':', p2 + 1);
      const std::string tid = reply.substr(5, p1 - 5);
      const std::string nonce = reply.substr(p3 + 1);
      // Reloading the saved world rewinds the engine counter back to `saved_u`.
      counter = saved_u;
      CHECK(ch.handle_ipc("resync.load_begin:" + tid + ":" + nonce + ":" + std::to_string(gen)) ==
            "OK");
      const auto hello2 = ch.handle_ipc("resync.hello");
      REQUIRE(hello2.starts_with("OK:"));
      const std::size_t c1 = hello2.find(':', 3);
      REQUIRE(c1 != std::string::npos);
      gen = std::stoull(hello2.substr(3, c1 - 3));
      CHECK(ch.handle_ipc("resync.loaded:" + tid + ":" + nonce + ":" + std::to_string(gen) +
                          ":0:" + std::to_string(saved_u) + ":" + std::to_string(saved_u)) == "OK");
    }
  }
};

struct ResyncPair {
  mf3::net::InMemoryNetwork net;
  ResyncTempDir host_dir{"host"};
  ResyncTempDir join_dir{"join"};
  mf3::test::PortableSha256 sha;
  SaveBridgeChannel host_ch;
  SaveBridgeChannel join_ch;
  std::unique_ptr<GameSaveProvider> host_provider;
  std::unique_ptr<GameSaveProvider> join_provider;
  std::unique_ptr<Instance> host;
  std::unique_ptr<Instance> join;
  std::int64_t saved_u = 1000;
  std::unique_ptr<LuaSaveLoop> host_lua;
  std::unique_ptr<LuaSaveLoop> join_lua;
  std::vector<std::string> provider_lines;

  explicit ResyncPair(mf3::sync::TimeMs cooldown_ms = 0, bool auto_resync = true,
                      bool autosave = false, std::uint32_t autosave_verify_ms = 100,
                      mf3::sync::TimeMs autosave_own_timer_ms = 0,
                      bool release_game_command = false) {
    SaveProviderConfig hc;
    hc.save_dir = host_dir.path;
    hc.process_id = 101;
    hc.log = [this](std::string_view l) { provider_lines.emplace_back(l); };
    host_provider = std::make_unique<GameSaveProvider>(sha, host_ch, std::move(hc));

    SaveProviderConfig jc;
    jc.save_dir = join_dir.path;
    jc.process_id = 202;
    join_provider = std::make_unique<GameSaveProvider>(sha, join_ch, std::move(jc));

    auto [cs, hs] = net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});

    SyncOptions h;
    h.mode = mf3::bridge::SyncMode::Host;
    h.intercept = true;
    h.sum_interval_ticks = 2;
    h.save_provider = host_provider.get();
    h.resync_sha256 = &sha;
    h.save_bridge_channel = &host_ch;
    h.auto_resync_on_desync = auto_resync;
    h.allow_force_desync = true;
    h.manual_resync_cooldown_ms = cooldown_ms;
    h.autosave = autosave;
    h.autosave_config.min_gap_ms = 1000;
    h.autosave_config.own_timer_ms = autosave_own_timer_ms;
    h.autosave_config.release_game_command = release_game_command;
    h.autosave_tag = "hostpc";
    h.autosave_save_dir = host_dir.path;
    h.autosave_verify_timeout_ms = autosave_verify_ms;
    h.prepared_stream = std::move(hs);

    SyncOptions j;
    j.mode = mf3::bridge::SyncMode::Join;
    j.intercept = true;
    j.sum_interval_ticks = 2;
    j.save_provider = join_provider.get();
    j.resync_sha256 = &sha;
    j.save_bridge_channel = &join_ch;
    j.autosave = autosave;
    j.autosave_config.min_gap_ms = 1000;
    j.autosave_config.release_game_command = release_game_command;
    j.autosave_tag = "joinpc";
    j.autosave_save_dir = join_dir.path;
    j.autosave_verify_timeout_ms = autosave_verify_ms;
    j.prepared_stream = std::move(cs);

    host = std::make_unique<Instance>(std::move(h));
    join = std::make_unique<Instance>(std::move(j));
    join->env.counter = 5000;
    host_lua = std::make_unique<LuaSaveLoop>(
        LuaSaveLoop{host_ch, host_dir.path, host->env.counter, saved_u, 0, {}});
    join_lua = std::make_unique<LuaSaveLoop>(
        LuaSaveLoop{join_ch, join_dir.path, join->env.counter, saved_u, 0, {}});
  }

  void run(int steps) {
    for (int s = 0; s < steps; ++s) {
      net.advance_by(20);
      const auto now = net.now_ms();
      if (host->env.counter) ++*host->env.counter;
      if (join->env.counter) ++*join->env.counter;
      host->runtime->pump(now);
      join->runtime->pump(now);
      host_lua->poll();
      join_lua->poll();
      if (host->runtime->host() != nullptr && host->runtime->host()->resync_in_progress()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  }
  // Steps until `done` holds or `max_steps` have run. The save provider reads, hashes and
  // compresses on a worker thread, so a slow or briefly stalled CI runner can need more steps
  // than a fixed count; the step budget (20 ms of simulated time each, below the 30 s transfer
  // stall timeout) still bounds the test.
  template <class Pred>
  bool run_until(Pred done, int max_steps) {
    for (int s = 0; s < max_steps; ++s) {
      if (done()) return true;
      run(1);
    }
    return done();
  }
};

}  // namespace

TEST_CASE("two instances: manual resync.trigger completes full-save reload across counter rewind",
          "[runtime][pair][resync]") {
  ResyncPair pair(/*cooldown_ms=*/5000);
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.host->env.nonce == 1);
  REQUIRE(pair.join->env.nonce == 1);
  const auto tick_before = *pair.host->runtime->status().last_tick;

  // Client cannot initiate manual resync.
  CHECK(pair.join_ch.handle_ipc("resync.trigger:join_try") == "ERR:not_host");
  CHECK(pair.host_ch.handle_ipc("resync.trigger:manual_test") == "OK:queued");
  // Duplicate manual trigger while queued is rejected cleanly.
  CHECK(pair.host_ch.handle_ipc("resync.trigger:dup") == "ERR:already_queued");

  const auto both_completed = [&] {
    return pair.host->env.logged("host resync COMPLETED") &&
           pair.join->env.logged("client resync COMPLETED");
  };
  CHECK(pair.run_until(both_completed, 1000));
  pair.run(20);
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
  CHECK_FALSE(pair.host->env.logged("world changed"));
  CHECK_FALSE(pair.join->env.logged("world changed"));
  CHECK(pair.host->env.logged("host resync COMPLETED"));
  CHECK(pair.join->env.logged("client resync COMPLETED"));

  // World nonces updated identically to new post-resync nonce > 1, and simulation stepped past.
  CHECK(pair.host->env.nonce > 1);
  CHECK(pair.host->env.nonce == pair.join->env.nonce);
  CHECK(*pair.host->runtime->status().last_tick > tick_before);
  CHECK(*pair.join->runtime->status().last_tick > tick_before);
  CHECK(pair.host->runtime->resync_status().find("completed=1") != std::string::npos);

  // Cooldown rejects an immediate repeat trigger, then allows after 5s elapses.
  CHECK(pair.host_ch.handle_ipc("resync.trigger:too_soon") == "ERR:cooldown");
  pair.run(260);  // > 5000ms
  CHECK(pair.host_ch.handle_ipc("resync.trigger:after_cooldown") == "OK:queued");
}

TEST_CASE("two instances: the game's autosave becomes one save per peer at the same tick",
          "[runtime][pair][autosave]") {
  ResyncPair pair(/*cooldown_ms=*/0, /*auto_resync=*/true, /*autosave=*/true);
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);
  CHECK(pair.host->env.logged("synchronised autosave ON"));
  CHECK(pair.join->env.logged("synchronised autosave ON"));

  // The game's timer autosave on both machines (isAutosave = 1); manual saves are not held back.
  FakeCall& host_save = pair.host->add(13, 0);
  host_save.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  FakeCall& join_save = pair.join->add(13, 0);
  join_save.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  FakeCall& manual = pair.host->add(13, 0);
  CHECK(pair.host->runtime->on_add(host_save.call()) == Verdict::Suppress);
  CHECK(pair.join->runtime->on_add(join_save.call()) == Verdict::Suppress);
  CHECK(pair.host->runtime->on_add(manual.call()) == Verdict::PassToGame);
  CHECK(pair.host->original.calls.empty());

  pair.run(150);

  // Both peers wrote slot 1 and said so. The game's own save commands are dropped by default and
  // never run (D-104): running them after our save crashed the host ([GRA] 2026-12-07).
  // Each instance writes under its own tag (D-93), so two games on one PC do not share files.
  CHECK(std::filesystem::exists(pair.host_dir.path / "mf3_autosave_hostpc_1.sav"));
  CHECK(std::filesystem::exists(pair.join_dir.path / "mf3_autosave_joinpc_1.sav"));
  CHECK_FALSE(std::filesystem::exists(pair.host_dir.path / "mf3_autosave_hostpc_2.sav"));
  CHECK(pair.host->env.logged("mf3_autosave_hostpc_1/mf3_autosave_hostpc_2"));
  CHECK(pair.host->env.logged("file check on"));
  CHECK(pair.host->env.logged("autosave saved"));
  CHECK(pair.join->env.logged("autosave saved"));
  CHECK(pair.join->env.logged("autosave skipped reason=client_request"));
  CHECK(pair.host->original.calls.empty());
  CHECK(pair.join->original.calls.empty());
  CHECK(pair.host->env.logged("game command dropped"));
  CHECK(pair.host->runtime->status().pending == 0);
  CHECK(pair.join->runtime->status().pending == 0);
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
  CHECK_FALSE(pair.host->env.logged("DESYNC"));
  CHECK_FALSE(pair.host->env.logged("world changed"));
  CHECK_FALSE(pair.join->env.logged("world changed"));
}

TEST_CASE("two instances: a save the game reports done without a file is FAILED, not saved",
          "[runtime][pair][autosave]") {
  ResyncPair pair(/*cooldown_ms=*/0, /*auto_resync=*/true, /*autosave=*/true,
                  /*autosave_verify_ms=*/0);
  pair.join_lua->write_file = false;  // [GRA] 2026-12-05: the callback said ok, the rename failed
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);

  FakeCall& host_save = pair.host->add(13, 0);
  host_save.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  CHECK(pair.host->runtime->on_add(host_save.call()) == Verdict::Suppress);

  pair.run(150);

  CHECK(pair.host->env.logged("autosave saved"));
  CHECK_FALSE(pair.join->env.logged("autosave saved"));
  CHECK(pair.join->env.logged("autosave FAILED"));
  CHECK(pair.join->env.logged("the game reported the save done but the file is missing"));
  // A failed local save is not a desync, and the session goes on.
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
  CHECK_FALSE(pair.host->env.logged("DESYNC"));
  CHECK_FALSE(pair.join->env.logged("DESYNC"));
}

TEST_CASE("two instances: the log says when the game stops ordering autosaves after a save",
          "[runtime][pair][autosave]") {
  // Experimental release mode: a silent game is a finding there (in the default mode it is
  // expected and the host's timer carries the saves).
  ResyncPair pair(/*cooldown_ms=*/0, /*auto_resync=*/true, /*autosave=*/true,
                  /*autosave_verify_ms=*/100, /*autosave_own_timer_ms=*/0,
                  /*release_game_command=*/true);
  pair.run(60);
  FakeCall& host_save = pair.host->add(13, 0);
  host_save.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  CHECK(pair.host->runtime->on_add(host_save.call()) == Verdict::Suppress);
  pair.run(150);
  CHECK(pair.host->env.logged("autosave saved"));
  CHECK_FALSE(pair.host->env.logged("autosave WARNING"));

  // The game never asks again (the interval of this test is 2 s). 70 s of silence later the
  // periodic status line has counted the request and warned, once.
  pair.run(3500);
  CHECK(pair.host->env.logged("autosave status: game_requests=1 saves_started=1"));
  CHECK(pair.host->env.logged("autosave WARNING: the game has not requested an autosave"));
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
}

TEST_CASE("two instances: the host's own timer saves when the game stops ordering autosaves",
          "[runtime][pair][autosave]") {
  // min gap 1 s, own timer after 3 s of silence (the production ratio is 1.5 x the interval).
  ResyncPair pair(/*cooldown_ms=*/0, /*auto_resync=*/true, /*autosave=*/true,
                  /*autosave_verify_ms=*/100, /*autosave_own_timer_ms=*/3000);
  pair.run(60);
  FakeCall& host_save = pair.host->add(13, 0);
  host_save.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  CHECK(pair.host->runtime->on_add(host_save.call()) == Verdict::Suppress);
  pair.run(150);
  CHECK(pair.host->env.logged("autosave saved reason=none slot=1"));
  CHECK(pair.host->original.calls.empty());  // the game's own command was dropped

  // The game orders nothing more: the host's timer orders slot 2 on both peers.
  pair.run(600);
  CHECK(pair.host->env.logged("autosave saved reason=none slot=2"));
  CHECK(pair.join->env.logged("autosave saved reason=none slot=2"));
  CHECK(std::filesystem::exists(pair.host_dir.path / "mf3_autosave_hostpc_2.sav"));
  CHECK(std::filesystem::exists(pair.join_dir.path / "mf3_autosave_joinpc_2.sav"));
  CHECK(pair.host->original.calls.empty());  // no game command behind a timer order
  CHECK_FALSE(pair.host->env.logged("DESYNC"));
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
}

TEST_CASE("autosave=1 without the pieces it needs stays off and says so", "[runtime][autosave]") {
  SyncOptions o;
  o.mode = mf3::bridge::SyncMode::Host;
  o.intercept = true;
  o.autosave = true;  // no save_bridge_channel
  Instance game(std::move(o));
  mf3::sync::TimeMs now = 0;
  run(game, now, 4);
  CHECK(game.env.logged("autosave=1 needs"));
  FakeCall& save = game.add(13, 0);
  save.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  // Local, as before: no gate in front of a save that the game must be able to run.
  CHECK(game.runtime->on_add(save.call()) == Verdict::PassToGame);
}

TEST_CASE("two instances: resync.force_desync triggers automatic resync and resumes running",
          "[runtime][pair][resync]") {
  ResyncPair pair(/*cooldown_ms=*/0, /*auto_resync=*/true);
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);

  CHECK(pair.host_ch.handle_ipc("resync.force_desync") == "OK:armed");
  CHECK(pair.run_until(
      [&] {
        return pair.host->env.logged("host resync COMPLETED") &&
               pair.join->env.logged("client resync COMPLETED");
      },
      1000));
  pair.run(20);

  CHECK(pair.host->env.logged("DESYNC"));
  CHECK(pair.host->env.logged("host resync COMPLETED"));
  CHECK(pair.join->env.logged("client resync COMPLETED"));
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
  CHECK(pair.host->env.nonce > 1);
  CHECK(pair.host->env.nonce == pair.join->env.nonce);
}

TEST_CASE("resync controls stay disabled when save_provider is absent (off-flag guard)",
          "[runtime][resync]") {
  Pair pair(/*intercept=*/true);
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);

  CHECK(pair.host->runtime->request_manual_resync("test") == "ERR:no_save_provider");
  CHECK(pair.host->runtime->resync_status().find("provider=0") != std::string::npos);

  // Debug gate: off by default, the test hook is refused.
  CHECK(pair.host->runtime->request_force_desync() == "ERR:debug_disabled");
  pair.run(10);
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
}

TEST_CASE("force_desync without save_provider halts cleanly when debug is allowed",
          "[runtime][resync]") {
  Pair pair(/*intercept=*/true, /*allow_force_desync=*/true);
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);

  // Without save_provider, forcing a desync halts cleanly instead of resyncing.
  CHECK(pair.host->runtime->request_force_desync() == "OK:armed");
  pair.run(80);
  CHECK(pair.host->runtime->status().state == RuntimeState::Stopped);
  CHECK_FALSE(pair.host->env.logged("resync STARTED"));
}

TEST_CASE("two instances: sync_intercept=1 routes pause and speed to Lua on identical ticks",
          "[runtime][pair][sim_control]") {
  mf3::net::InMemoryNetwork net;
  auto [cs, hs] = net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});

  LuaBridge host_bridge;
  LuaBridge join_bridge;

  SyncOptions h;
  h.mode = mf3::bridge::SyncMode::Host;
  h.intercept = true;
  h.sum_interval_ticks = 5;
  h.lua_bridge = &host_bridge;
  h.prepared_stream = std::move(hs);

  SyncOptions j;
  j.mode = mf3::bridge::SyncMode::Join;
  j.intercept = true;
  j.sum_interval_ticks = 5;
  j.lua_bridge = &join_bridge;
  j.prepared_stream = std::move(cs);

  Instance host(std::move(h));
  Instance join(std::move(j));

  const auto pump_both = [&](int steps) {
    for (int s = 0; s < steps; ++s) {
      net.advance_by(50);
      const auto now = net.now_ms();
      if (host.env.counter) ++*host.env.counter;
      if (join.env.counter) ++*join.env.counter;
      host.runtime->pump(now);
      join.runtime->pump(now);
    }
  };
  const auto drain_gui_jobs = [](LuaBridge& b) {
    std::vector<mf3::sync::ReplayJob> out;
    while (auto job = b.poll_replay("gui")) {
      out.push_back(*job);
      CHECK(b.ack_replay(job->job_id, true));
    }
    return out;
  };

  pump_both(40);
  REQUIRE(host.runtime->status().state == RuntimeState::Running);
  REQUIRE(join.runtime->status().state == RuntimeState::Running);

  // Initial tick 0 sets {paused=false, speed=1} -> GameSetSpeed(1) delivered identically to both.
  auto host_init = drain_gui_jobs(host_bridge);
  auto join_init = drain_gui_jobs(join_bridge);
  REQUIRE(host_init.size() == 1);
  REQUIRE(join_init.size() == 1);
  CHECK(host_init[0].tick == 0);
  CHECK(join_init[0].tick == 0);
  CHECK(host_init[0].cmd_data == mf3::core::encode_game_set_speed_cmd(1));
  CHECK(join_init[0].cmd_data == mf3::core::encode_game_set_speed_cmd(1));

  // Client presses Pause (speedup=0): suppressed locally, executed via lockstep at same tick on
  // both.
  FakeCall& pause = join.add(kGameSetSpeedType, 0);
  const std::int32_t zero = 0;
  std::memcpy(pause.data.data(), &zero, sizeof zero);
  CHECK(join.runtime->on_add(pause.call()) == Verdict::Suppress);
  pump_both(60);

  CHECK(host.runtime->clock().paused());
  CHECK(join.runtime->clock().paused());
  auto host_pause = drain_gui_jobs(host_bridge);
  auto join_pause = drain_gui_jobs(join_bridge);
  REQUIRE(host_pause.size() == 1);
  REQUIRE(join_pause.size() == 1);
  CHECK(host_pause[0].tick == join_pause[0].tick);
  CHECK(host_pause[0].cmd_data == mf3::core::encode_game_set_speed_cmd(0));
  CHECK(join_pause[0].cmd_data == mf3::core::encode_game_set_speed_cmd(0));

  // While paused, client selects 4x speed: unpause must still reach "gui" even as paused_ flips
  // false!
  FakeCall& speed4 = join.add(kGameSetSpeedType, 0);
  const std::int32_t four = 4;
  std::memcpy(speed4.data.data(), &four, sizeof four);
  CHECK(join.runtime->on_add(speed4.call()) == Verdict::Suppress);
  pump_both(60);

  CHECK_FALSE(host.runtime->clock().paused());
  CHECK_FALSE(join.runtime->clock().paused());
  CHECK(host.runtime->clock().speed() == 4);
  CHECK(join.runtime->clock().speed() == 4);
  auto host_speed = drain_gui_jobs(host_bridge);
  auto join_speed = drain_gui_jobs(join_bridge);
  REQUIRE(host_speed.size() == 1);
  REQUIRE(join_speed.size() == 1);
  CHECK(host_speed[0].tick == join_speed[0].tick);
  CHECK(host_speed[0].cmd_data == mf3::core::encode_game_set_speed_cmd(4));
  CHECK(join_speed[0].cmd_data == mf3::core::encode_game_set_speed_cmd(4));
}

TEST_CASE("two instances: a world that is paused and has no counter yet can be set running again",
          "[runtime][pair][sim_control]") {
  mf3::net::InMemoryNetwork net;
  auto [cs, hs] = net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});

  LuaBridge host_bridge;
  LuaBridge join_bridge;

  SyncOptions h;
  h.mode = mf3::bridge::SyncMode::Host;
  h.intercept = true;
  h.sum_interval_ticks = 5;
  h.world_gone_timeout_ms = 0;  // after a resync the monitor holds no counter to lose
  h.lua_bridge = &host_bridge;
  h.prepared_stream = std::move(hs);

  SyncOptions j;
  j.mode = mf3::bridge::SyncMode::Join;
  j.intercept = true;
  j.sum_interval_ticks = 5;
  j.world_gone_timeout_ms = 0;
  j.lua_bridge = &join_bridge;
  j.prepared_stream = std::move(cs);

  Instance host(std::move(h));
  Instance join(std::move(j));

  const auto pump_both = [&](int steps) {
    for (int s = 0; s < steps; ++s) {
      net.advance_by(50);
      const auto now = net.now_ms();
      if (host.env.counter) ++*host.env.counter;
      if (join.env.counter) ++*join.env.counter;
      host.runtime->pump(now);
      join.runtime->pump(now);
    }
  };
  const auto drain_gui_jobs = [](LuaBridge& b) {
    std::vector<mf3::sync::ReplayJob> out;
    while (auto job = b.poll_replay("gui")) {
      out.push_back(*job);
      CHECK(b.ack_replay(job->job_id, true));
    }
    return out;
  };

  pump_both(40);
  REQUIRE(host.runtime->status().state == RuntimeState::Running);
  REQUIRE(join.runtime->status().state == RuntimeState::Running);
  static_cast<void>(drain_gui_jobs(host_bridge));
  static_cast<void>(drain_gui_jobs(join_bridge));

  FakeCall& pause = host.add(kGameSetSpeedType, 0);
  const std::int32_t zero = 0;
  std::memcpy(pause.data.data(), &zero, sizeof zero);
  CHECK(host.runtime->on_add(pause.call()) == Verdict::Suppress);
  pump_both(40);
  REQUIRE(host.runtime->clock().paused());
  REQUIRE(join.runtime->clock().paused());
  static_cast<void>(drain_gui_jobs(host_bridge));
  static_cast<void>(drain_gui_jobs(join_bridge));

  // A resync reloaded the paused save: the counter of the new world is unknown and stays so,
  // because a paused world runs no script update.
  host.env.counter.reset();
  join.env.counter.reset();
  pump_both(10);

  FakeCall& run = host.add(kGameSetSpeedType, 0);
  const std::int32_t one = 1;
  std::memcpy(run.data.data(), &one, sizeof one);
  CHECK(host.runtime->on_add(run.call()) == Verdict::Suppress);
  pump_both(60);

  CHECK_FALSE(host.runtime->clock().paused());
  CHECK_FALSE(join.runtime->clock().paused());
  CHECK(drain_gui_jobs(host_bridge).size() == 1);
  CHECK(drain_gui_jobs(join_bridge).size() == 1);
}

TEST_CASE("shadow mode (sync_intercept=0) does not enqueue GameSetSpeed to LuaBridge",
          "[runtime][pair][sim_control]") {
  mf3::net::InMemoryNetwork net;
  auto [cs, hs] = net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});

  LuaBridge host_bridge;
  LuaBridge join_bridge;
  SyncOptions h;
  h.mode = mf3::bridge::SyncMode::Host;
  h.intercept = false;
  h.sum_interval_ticks = 5;
  h.lua_bridge = &host_bridge;
  h.prepared_stream = std::move(hs);
  SyncOptions j;
  j.mode = mf3::bridge::SyncMode::Join;
  j.intercept = false;
  j.sum_interval_ticks = 5;
  j.lua_bridge = &join_bridge;
  j.prepared_stream = std::move(cs);

  Instance host(std::move(h));
  Instance join(std::move(j));
  for (int s = 0; s < 40; ++s) {
    net.advance_by(50);
    const auto now = net.now_ms();
    if (host.env.counter) ++*host.env.counter;
    if (join.env.counter) ++*join.env.counter;
    host.runtime->pump(now);
    join.runtime->pump(now);
  }
  REQUIRE(host.runtime->status().state == RuntimeState::Running);
  CHECK_FALSE(host.runtime->clock().apply_sim_state());
  CHECK_FALSE(join.runtime->clock().apply_sim_state());
  CHECK(host_bridge.stats().enqueued == 0);
  CHECK(join_bridge.stats().enqueued == 0);
}

TEST_CASE("menu exit during Connecting closes listener and discards nothing", "[runtime][exit]") {
  SyncOptions opts;
  opts.mode = mf3::bridge::SyncMode::Host;
  opts.port = 0;
  opts.world_gone_timeout_ms = 500;
  Instance game(std::move(opts));
  game.env.has_update_calls = true;
  game.env.update_calls = 10;

  mf3::sync::TimeMs now = 0;
  for (int i = 0; i < 30; ++i) {
    now += 50;
    ++game.env.update_calls;
    game.runtime->pump(now);
  }
  REQUIRE(game.runtime->status().state == RuntimeState::Connecting);

  // Heartbeat stalls (menu loaded -> GameScriptSystem::Update no longer ticks).
  for (int i = 0; i < 15; ++i) {
    now += 50;
    game.runtime->pump(now);
  }
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.logged("heartbeat_timeout"));
  FakeCall c(52);
  CHECK(game.runtime->on_add(c.call()) == Verdict::PassToGame);
}

TEST_CASE("menu exit during Running on 2-peer session discards deferred cmds without UAF",
          "[runtime][pair][exit]") {
  Pair pair(/*intercept=*/true, /*allow_force_desync=*/false, /*opaque=*/true);
  pair.host->env.has_update_calls = true;
  pair.host->env.update_calls = 1;

  for (int s = 0; s < 60; ++s) {
    pair.net.advance_by(50);
    const auto now = pair.net.now_ms();
    ++*pair.host->env.counter;
    ++*pair.join->env.counter;
    ++pair.host->env.update_calls;
    pair.host->runtime->pump(now);
    pair.join->runtime->pump(now);
  }
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);
  const auto running_tick = pair.host->runtime->status().last_tick;
  REQUIRE(running_tick.has_value());

  // Host queues a command right before player exits to main menu.
  FakeCall& build = pair.host->add(52);
  REQUIRE(pair.host->runtime->on_add(build.call()) == Verdict::Suppress);
  REQUIRE(pair.host->runtime->status().pending == 1);

  // Simulate main menu: update_calls stops advancing and counter becomes unreadable for > 3s.
  pair.host->env.counter = std::nullopt;
  for (int s = 0; s < 80; ++s) {
    pair.net.advance_by(50);
    const auto now = pair.net.now_ms();
    pair.host->runtime->pump(now);
    pair.join->runtime->pump(now);
  }

  CHECK(pair.host->runtime->status().state == RuntimeState::Stopped);
  CHECK(pair.host->runtime->status().last_tick == running_tick);
  // Critical safety invariant: deferred command on unloaded world is discarded, NOT released.
  CHECK(pair.host->original.calls.empty());
  CHECK(pair.host->runtime->status().deferred.discarded == 1);
  CHECK(pair.host->env.logged("discarded (world unloaded)"));
  // Join peer sees disconnect cleanly and returns to single-player passthrough.
  CHECK(pair.join->runtime->status().state == RuntimeState::Stopped);
  CHECK(pair.join->env.logged("host connection lost"));
}

TEST_CASE("explicit cmd.world_exit ends session immediately without running deferred cmds",
          "[runtime][exit]") {
  LuaBridge bridge;
  auto opts = loopback();
  opts.lua_bridge = &bridge;
  opts.world_gone_timeout_ms = 0;  // timeout disabled: only explicit signal triggers exit
  Instance game(std::move(opts));
  mf3::sync::TimeMs now = 0;
  run(game, now, 10);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);

  FakeCall& build = game.add(52);
  REQUIRE(game.runtime->on_add(build.call()) == Verdict::Suppress);
  REQUIRE(bridge.handle_ipc("cmd.world_exit", 1) == "OK");

  now += 50;
  game.runtime->pump(now);
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.original.calls.empty());
  CHECK(game.env.logged("explicit_exit"));
}

TEST_CASE("paused game with advancing update_calls does not false-trigger world exit",
          "[runtime][pause][exit]") {
  auto opts = loopback();
  opts.world_gone_timeout_ms = 500;
  Instance game(std::move(opts));
  game.env.has_update_calls = true;
  game.env.update_calls = 1;
  game.env.ticks = 1000;
  mf3::sync::TimeMs now = 0;
  for (int s = 0; s < 30; ++s) {
    now += 50;
    ++*game.env.counter;
    ++*game.env.ticks;
    ++game.env.update_calls;
    game.runtime->pump(now);
  }
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  REQUIRE(game.runtime->host()->set_pause(true).has_value());

  // Pump for 3000 ms (> 500 ms timeout) while paused: updateCount stands, update_calls & ticks
  // grow.
  for (int s = 0; s < 60; ++s) {
    now += 50;
    ++*game.env.ticks;
    ++game.env.update_calls;
    game.runtime->pump(now);
  }
  CHECK(game.runtime->status().state == RuntimeState::Running);
}

TEST_CASE("frozen counter with stalled update_calls (menu without unloading memory) triggers exit",
          "[runtime][pair][exit]") {
  Pair pair(/*intercept=*/true, /*allow_force_desync=*/false, /*opaque=*/true);
  pair.host->env.has_update_calls = true;
  pair.host->env.update_calls = 1;
  for (int s = 0; s < 60; ++s) {
    pair.net.advance_by(50);
    const auto now = pair.net.now_ms();
    ++*pair.host->env.counter;
    ++*pair.join->env.counter;
    ++pair.host->env.update_calls;
    pair.host->runtime->pump(now);
    pair.join->runtime->pump(now);
  }
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);

  // Stop update_calls while leaving counter readable at its last value.
  for (int s = 0; s < 70; ++s) {
    pair.net.advance_by(50);
    const auto now = pair.net.now_ms();
    pair.host->runtime->pump(now);
    pair.join->runtime->pump(now);
  }
  CHECK(pair.host->runtime->status().state == RuntimeState::Stopped);
  CHECK(pair.host->env.logged("heartbeat_timeout"));
  CHECK(pair.join->runtime->status().state == RuntimeState::Stopped);
  CHECK(pair.join->env.logged("host connection lost"));
}

TEST_CASE("the one update while a world loads neither starts nor ends a session",
          "[runtime][exit][load]") {
  Instance game(lone_host());
  game.env.has_update_calls = true;
  game.env.counter = std::nullopt;
  mf3::sync::TimeMs now = 0;
  world(game, now, 20, false);  // main menu

  load_world(game, now, 711);
  CHECK(game.runtime->status().state == RuntimeState::WaitingForWorld);
  CHECK_FALSE(game.env.logged("host listening"));
  CHECK_FALSE(game.env.logged("STOPPED"));

  world(game, now, 60, true);
  CHECK(game.runtime->status().state == RuntimeState::Connecting);
  CHECK(game.env.logged("host listening"));
  CHECK_FALSE(game.env.logged("STOPPED"));

  world(game, now, 80, false);  // back to the main menu
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.logged("heartbeat_timeout"));
}

TEST_CASE("a world that waits with a silent script update says so in the log",
          "[runtime][load][diag]") {
  // [GRA] 2026-12-09: a join that loaded a save written while paused started its session only
  // at 1x. If the script update stays silent there while the GUI polls, the line shows it.
  LuaBridge bridge;
  auto opts = lone_host();
  opts.lua_bridge = &bridge;
  Instance game(std::move(opts));
  game.env.has_update_calls = true;
  game.env.counter = std::nullopt;
  mf3::sync::TimeMs now = 0;
  world(game, now, 20, false);  // main menu
  CHECK(game.env.count("sync: waiting for the world reason=no_counter") == 1);

  load_world(game, now, 711);
  for (int s = 0; s < 200; ++s) {  // 10 s: GUI polls every 50 ms, the script update is silent
    now += 50;
    REQUIRE(bridge.handle_ipc("cmd.poll:gui", 1) == "NONE");
    game.runtime->pump(now);
  }
  CHECK(game.runtime->status().state == RuntimeState::WaitingForWorld);
  CHECK(game.env.logged("reason=no_update_streak counter=711 update_calls=1 (+0) gui_hb="));
  const auto waits = game.env.count("sync: waiting for the world");
  CHECK(waits >= 2);
  CHECK(waits <= 6);  // at most one line every 5 s

  world(game, now, 60, true);  // the game set to 1x: the gate opens
  CHECK(game.runtime->status().state == RuntimeState::Connecting);
  // At most one more line while the calls build the gate's 1 s streak, none once it is open.
  CHECK(game.env.count("sync: waiting for the world") <= waits + 1);
  const auto after_start = game.env.count("sync: waiting for the world");
  world(game, now, 200, true);
  CHECK(game.env.count("sync: waiting for the world") == after_start);
}

TEST_CASE("a world saved paused is set to 1x once and then starts the session (D-165)",
          "[runtime][load][unpause]") {
  // [GRA] 2026-12-13: a save stored while paused kept both instances out of the lobby session
  // until the player set 1x. With `unpause_to_start` the runtime queues one GameSetSpeed(1).
  const auto run = [](bool unpause, bool& job_seen) {
    LuaBridge bridge;
    auto opts = lone_host();
    opts.lua_bridge = &bridge;
    opts.unpause_to_start = unpause;
    Instance game(std::move(opts));
    game.env.has_update_calls = true;
    game.env.counter = std::nullopt;
    mf3::sync::TimeMs now = 0;
    for (int s = 0; s < 100; ++s) {  // the main menu: a GUI that does not poll
      now += 50;
      game.runtime->pump(now);
    }
    CHECK_FALSE(game.env.logged("unpause_to_start"));
    game.env.counter = 711;
    ++game.env.update_calls;
    job_seen = false;
    for (int s = 0; s < 400 && !job_seen; ++s) {  // 20 s: GUI polls, the script update is silent
      now += 50;
      const std::string reply = bridge.handle_ipc("cmd.poll:gui", 1);
      job_seen = reply != "NONE";
      if (job_seen) {  // JOB:<id>:<tick>:<client>:<company>:<seq>:<type>:<data>
        CHECK(reply.starts_with("JOB:1:0:0:0:0:17:"));
      }
      game.runtime->pump(now);
    }
    CHECK(game.runtime->status().state == RuntimeState::WaitingForWorld);
    if (unpause) {
      CHECK(game.env.count("sync: unpause_to_start asks for 1x") == 1);
      world(game, now, 200, true);  // the game runs now: the gate opens
      CHECK(game.runtime->status().state == RuntimeState::Connecting);
      CHECK(game.env.count("sync: unpause_to_start asks for 1x") == 1);
    } else {
      CHECK_FALSE(game.env.logged("unpause_to_start"));
    }
  };
  bool on_job = false;
  bool off_job = true;
  run(true, on_job);
  run(false, off_job);
  CHECK(on_job);
  CHECK_FALSE(off_job);
}

TEST_CASE("after an exit to the menu the next world gets a new session", "[runtime][exit][rearm]") {
  Instance game(lone_host());
  mf3::sync::TimeMs now = 0;
  load_world(game, now, 711);
  world(game, now, 60, true);
  REQUIRE(game.env.count("host listening") == 1);

  world(game, now, 80, false);
  REQUIRE(game.runtime->status().state == RuntimeState::Stopped);
  world(game, now, 400, false);  // the menu: the counter of the old world is still published
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.count("host listening") == 1);

  load_world(game, now, 712);
  CHECK(game.env.count("host listening") == 1);  // still loading
  world(game, now, 60, true);
  CHECK(game.runtime->status().state == RuntimeState::Connecting);
  CHECK(game.env.count("host listening") == 2);
}

TEST_CASE("a reload without the menu ends the session and starts a fresh one",
          "[runtime][exit][rearm]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  load_world(game, now, 1000);
  world(game, now, 120, true);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  const auto stepped_before = game.runtime->clock().stepped_ticks();
  REQUIRE(stepped_before > 10);

  load_world(game, now, 900);  // the counter of the loaded save is lower
  REQUIRE(game.runtime->status().state == RuntimeState::Stopped);
  world(game, now, 30, true);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  // The sums of the new session start from zero, as they do on a peer that just joined.
  CHECK(game.runtime->clock().stepped_ticks() < stepped_before);

  FakeCall& build = game.add(52, 2);
  REQUIRE(game.runtime->on_add(build.call()) == Verdict::Suppress);
  world(game, now, 40, true);
  CHECK(game.original.calls.size() == 1);
}

namespace {
struct KeepSink final : mf3::bridge::IFileSink {
  std::mutex mutex;
  std::map<std::string, std::vector<std::uint8_t>> files;
  bool replace(std::string_view name, std::span<const std::uint8_t> data) noexcept override {
    const std::lock_guard lock(mutex);
    files[std::string(name)].assign(data.begin(), data.end());
    return true;
  }
};
}  // namespace

TEST_CASE("each session of a process writes its own black box files", "[runtime][rearm][flight]") {
  KeepSink sink;
  mf3::bridge::FlightDumper dumper(sink, 55, [](const std::string&) {});
  Instance game(loopback());
  game.runtime->set_flight_dumper(&dumper);
  mf3::sync::TimeMs now = 0;
  load_world(game, now, 1000);
  world(game, now, 120, true);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);

  load_world(game, now, 900);  // a reload: session 1 ends, session 2 starts
  REQUIRE(game.runtime->status().state == RuntimeState::Stopped);
  dumper.wait_idle();
  REQUIRE(sink.files.count("flight_55_s1.mf3l") == 1);
  const auto first_bytes = sink.files["flight_55_s1.mf3l"];
  CHECK(sink.files.count("flight_55_s2.mf3l") == 0);

  world(game, now, 120, true);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  game.runtime->stop("test");
  dumper.wait_idle();
  CHECK(sink.files.count("flight_55_s2.mf3l") == 1);
  CHECK(sink.files.count("flight_55_s2.txt") == 1);
  CHECK(sink.files["flight_55_s1.mf3l"] == first_bytes);  // the first session is untouched
  CHECK(sink.files.count("flight_55_s3.mf3l") == 0);
}

TEST_CASE("a save made in the previous session grants no grace in the next one",
          "[runtime][exit][rearm]") {
  Instance game(loopback());
  mf3::sync::TimeMs now = 0;
  load_world(game, now, 1000);
  world(game, now, 60, true);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  FakeCall& save = game.add(13);
  REQUIRE(game.runtime->on_add(save.call()) == Verdict::PassToGame);
  REQUIRE(game.runtime->status().gate.passed_local == 1);
  world(game, now, 20, true);

  load_world(game, now, 900);
  world(game, now, 60, true);
  REQUIRE(game.runtime->status().state == RuntimeState::Running);
  world(game, now, 80, false);  // menu
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
}

TEST_CASE("a join that lost its host waits for its own world to be replaced",
          "[runtime][pair][rearm]") {
  Pair pair(/*intercept=*/true, /*allow_force_desync=*/false, /*opaque=*/true);
  pair.host->env.has_update_calls = true;
  pair.join->env.has_update_calls = true;
  auto step = [&](int count, bool host_updates, bool join_updates) {
    for (int s = 0; s < count; ++s) {
      pair.net.advance_by(50);
      const auto now = pair.net.now_ms();
      if (host_updates && s % 4 == 0) {
        ++pair.host->env.update_calls;
        ++*pair.host->env.counter;
      }
      if (join_updates && s % 4 == 0) {
        ++pair.join->env.update_calls;
        ++*pair.join->env.counter;
      }
      pair.host->runtime->pump(now);
      pair.join->runtime->pump(now);
    }
  };
  step(100, true, true);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Running);

  step(100, false, true);  // the host goes to the menu
  REQUIRE(pair.join->runtime->status().state == RuntimeState::Stopped);
  step(200, false, true);  // the join stays in its world: no reconnect to another save
  CHECK(pair.join->runtime->status().state == RuntimeState::Stopped);

  pair.join->env.counter = 10;  // now the join loads a world
  ++pair.join->env.update_calls;
  step(220, false, false);
  CHECK(pair.join->runtime->status().state == RuntimeState::Stopped);
  step(60, false, true);
  CHECK(pair.join->runtime->status().state == RuntimeState::Connecting);
}

TEST_CASE("two instances: WorldBuildProposal (type 52) flows over lockstep via LuaBridge",
          "[runtime][pair][lua_bridge]") {
  mf3::net::InMemoryNetwork net;
  auto [client_stream, host_stream] =
      net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});

  LuaBridge host_bridge;
  LuaBridge join_bridge;

  SyncOptions h;
  h.mode = mf3::bridge::SyncMode::Host;
  h.intercept = true;
  h.sum_interval_ticks = 5;
  h.lua_bridge = &host_bridge;
  h.prepared_stream = std::move(host_stream);

  SyncOptions j;
  j.mode = mf3::bridge::SyncMode::Join;
  j.intercept = true;
  j.sum_interval_ticks = 5;
  j.lua_bridge = &join_bridge;
  j.prepared_stream = std::move(client_stream);

  auto host = std::make_unique<Instance>(std::move(h));
  auto join = std::make_unique<Instance>(std::move(j));
  join->env.counter = 5000;

  auto step = [&](int count) {
    for (int s = 0; s < count; ++s) {
      net.advance_by(50);
      const auto now = net.now_ms();
      if (host->env.counter) ++*host->env.counter;
      if (join->env.counter) ++*join->env.counter;
      host->runtime->pump(now);
      join->runtime->pump(now);
    }
  };

  step(60);
  REQUIRE(host->runtime->status().state == RuntimeState::Running);
  REQUIRE(join->runtime->status().state == RuntimeState::Running);

  const mf3::core::Bytes proposal_payload = {
      mf3::core::kApiCmdCodecVersion, 52, 0, 0xDE, 0xAD, 0xBE, 0xEF,
  };
  CHECK(host_bridge.handle_ipc("cmd.stage:52:" + mf3::core::hex_encode(proposal_payload), 1) ==
        "OK");

  FakeCall& build = host->add(52, 2);
  REQUIRE(host->runtime->on_add(build.call()) == Verdict::Suppress);
  CHECK(host_bridge.stats().stage_consumed == 1);

  step(40);
  CHECK(host->original.calls.size() == 1);
  CHECK(join->original.calls.empty());

  // The session start also queues a GameSetSpeed job (lockstep pause/speed): acknowledge it and
  // look for the build.
  std::optional<mf3::sync::ReplayJob> job;
  int other_acked = 0;
  for (int attempt = 0; attempt < 8; ++attempt) {
    auto next = join_bridge.poll_replay("sim");
    if (!next) next = join_bridge.poll_replay("gui");
    if (!next) break;
    if (next->cmd_type_id == 52) {
      job = std::move(next);
      break;
    }
    CHECK(join_bridge.ack_replay(next->job_id, true));
    ++other_acked;
  }
  REQUIRE(job.has_value());
  CHECK(job->cmd_type_id == 52);
  CHECK(job->cmd_data == proposal_payload);
  CHECK(join_bridge.ack_replay(job->job_id, true));

  step(40);
  CHECK(host->runtime->status().state == RuntimeState::Running);
  CHECK(join->runtime->status().state == RuntimeState::Running);
  CHECK(join->runtime->hybrid_executor().remote_enqueued() == 1);
  CHECK(join->runtime->hybrid_executor().remote_refused() == 0);
  CHECK(join_bridge.stats().replayed_ok == static_cast<std::uint64_t>(1 + other_acked));
}

// ---- handshake digests -------------------------------------------------------------------

namespace {

HashPoll ready_hashes(std::uint8_t hook, std::uint8_t mods, std::uint8_t save) {
  HashPoll p;
  p.state = HashPollState::Ready;
  p.hashes.hook_set[0] = hook;
  p.hashes.mod_set[0] = mods;
  p.hashes.save[0] = save;
  p.hashes.save_verified = save != 0;
  return p;
}

// A digest source the test can change while the session waits.
struct SwitchSource final : IHandshakeHashSource {
  HashPoll value;
  explicit SwitchSource(HashPoll v) : value(std::move(v)) {}
  HashPoll poll() override { return value; }
};

// A host and a client with their own digest sources on an in-memory link.
struct DigestPair {
  mf3::net::InMemoryNetwork net;
  SwitchSource host_source;
  SwitchSource join_source;
  std::unique_ptr<Instance> host;
  std::unique_ptr<Instance> join;

  DigestPair(HashPoll host_poll, HashPoll join_poll)
      : host_source(std::move(host_poll)), join_source(std::move(join_poll)) {
    auto [client_stream, host_stream] =
        net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});
    SyncOptions h;
    h.mode = mf3::bridge::SyncMode::Host;
    h.sum_interval_ticks = 5;
    h.prepared_stream = std::move(host_stream);
    h.hash_source = &host_source;
    SyncOptions j;
    j.mode = mf3::bridge::SyncMode::Join;
    j.sum_interval_ticks = 5;
    j.prepared_stream = std::move(client_stream);
    j.hash_source = &join_source;
    host = std::make_unique<Instance>(std::move(h));
    join = std::make_unique<Instance>(std::move(j));
  }

  void run(int steps) {
    for (int s = 0; s < steps; ++s) {
      net.advance_by(50);
      const auto now = net.now_ms();
      ++*host->env.counter;
      ++*join->env.counter;
      host->runtime->pump(now);
      join->runtime->pump(now);
    }
  }
};

}  // namespace

TEST_CASE("handshake digests: equal digests start the session and are logged",
          "[runtime][digest]") {
  DigestPair pair(ready_hashes(1, 2, 3), ready_hashes(1, 2, 3));
  pair.run(100);
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
  CHECK(pair.host->env.logged("handshake digests"));
  CHECK_FALSE(pair.host->env.logged("NOT VERIFIED"));
}

TEST_CASE("handshake digests: a differing mod set, hook set or save is rejected",
          "[runtime][digest]") {
  struct Case {
    HashPoll join;
    const char* reason;
  };
  const std::vector<Case> cases = {
      {ready_hashes(9, 2, 3), "hook set differs"},
      {ready_hashes(1, 9, 3), "mod set differs"},
      {ready_hashes(1, 2, 9), "save differs"},
  };
  for (const Case& c : cases) {
    CAPTURE(c.reason);
    DigestPair pair(ready_hashes(1, 2, 3), c.join);
    pair.run(100);
    CHECK(pair.join->runtime->status().state == RuntimeState::Stopped);
    CHECK(pair.join->env.logged("handshake rejected"));
    CHECK(pair.host->runtime->status().state != RuntimeState::Running);
    CHECK(pair.host->env.logged(c.reason));
  }
}

TEST_CASE("handshake digests: an unverified save (zero) matches only another zero",
          "[runtime][digest]") {
  DigestPair both_zero(ready_hashes(1, 2, 0), ready_hashes(1, 2, 0));
  both_zero.run(100);
  CHECK(both_zero.host->runtime->status().state == RuntimeState::Running);
  CHECK(both_zero.host->env.logged("NOT VERIFIED"));

  DigestPair one_zero(ready_hashes(1, 2, 3), ready_hashes(1, 2, 0));
  one_zero.run(100);
  CHECK(one_zero.join->runtime->status().state == RuntimeState::Stopped);
}

TEST_CASE("handshake digests: pending digests hold the session back, then it starts",
          "[runtime][digest]") {
  HashPoll pending;
  DigestPair pair(ready_hashes(1, 2, 3), pending);
  pair.run(60);
  CHECK(pair.join->runtime->status().state == RuntimeState::WaitingForWorld);
  CHECK(pair.join->env.logged("waiting for the handshake digests"));
  pair.join_source.value = ready_hashes(1, 2, 3);
  pair.run(100);
  CHECK(pair.host->runtime->status().state == RuntimeState::Running);
  CHECK(pair.join->runtime->status().state == RuntimeState::Running);
}

TEST_CASE("handshake digests: failed digests stop the session before any connection",
          "[runtime][digest]") {
  HashPoll failed;
  failed.state = HashPollState::Failed;
  failed.error = "mod set: not installed: x";
  DigestPair pair(ready_hashes(1, 2, 3), failed);
  pair.run(20);
  CHECK(pair.join->runtime->status().state == RuntimeState::Stopped);
  CHECK(pair.join->env.logged("handshake digests: mod set: not installed: x"));
}

TEST_CASE("a save that fails on the host shows the reason in both the runtime and provider logs",
          "[runtime][pair][resync][diag]") {
  ResyncPair pair(/*cooldown_ms=*/0, /*auto_resync=*/true);
  pair.run(60);
  REQUIRE(pair.host->runtime->status().state == RuntimeState::Running);
  pair.host_lua->fail_save_detail = "disk_full";
  CHECK(pair.host_ch.handle_ipc("resync.force_desync") == "OK:armed");
  pair.run(200);

  const auto find_line = [](const Env& env, std::string_view part) {
    for (const auto& l : env.lines) {
      if (l.find(part) != std::string::npos) return l;
    }
    return std::string();
  };
  const std::string aborted = find_line(pair.host->env, "host resync ABORTED");
  INFO(aborted);
  CHECK(aborted.find("reason=ResyncFailed") != std::string::npos);
  const std::string dropped = find_line(pair.host->env, "disconnected reason=");
  CHECK(dropped.find("reason=4 name=ResyncFailed") != std::string::npos);

  bool provider_says = false;
  for (const auto& l : pair.provider_lines) {
    if (l.find("poll_capture FAILED") != std::string::npos &&
        l.find("detail=disk_full") != std::string::npos) {
      provider_says = true;
    }
  }
  CHECK(provider_says);
}

TEST_CASE("SyncRuntime with Method A lifecycle stops on StopGameSim and rearms on StartGameSim",
          "[runtime][lifecycle]") {
  Instance inst(loopback());
  inst.env.has_world_lifecycle = true;
  inst.env.world_active = true;
  inst.env.world_generation = 1;
  inst.env.world_stop_count = 0;
  inst.env.counter = 500;

  mf3::sync::TimeMs now = 0;
  run(inst, now, 10);
  REQUIRE(inst.runtime->status().state == RuntimeState::Running);

  // StopGameSim fires -> world_active=false, world_stop_count=1, counter cleared.
  inst.env.world_active = false;
  inst.env.world_stop_count = 1;
  inst.env.counter.reset();
  now += 50;
  inst.runtime->pump(now);
  CHECK(inst.runtime->status().state == RuntimeState::Stopped);
  CHECK(inst.env.logged("world_stopped"));

  // StartGameSim for World 2 -> world_generation=2, world_active=true, counter available.
  inst.env.world_generation = 2;
  inst.env.world_active = true;
  inst.env.counter = 200;
  now += 50;
  inst.runtime->pump(now);
  CHECK(inst.env.logged("starting a new session"));
  run(inst, now, 5);
  CHECK(inst.runtime->status().state == RuntimeState::Running);
}

TEST_CASE("Method A lifecycle still honors WorldStartGate across pre-barrier load gap",
          "[runtime][lifecycle]") {
  Instance inst(loopback());
  inst.env.has_world_lifecycle = true;
  inst.env.world_active = true;
  inst.env.world_generation = 1;
  inst.env.world_stop_count = 0;
  inst.env.counter = 100;
  inst.env.has_update_calls = true;
  inst.env.update_calls = 1;  // initial pre-barrier GameSim::Step batch

  mf3::sync::TimeMs now = 0;
  // Simulate 11.4 s load gap while GameSim::Step stays at 1.
  for (int i = 0; i < 60; ++i) {
    now += 200;
    inst.runtime->pump(now);
    REQUIRE(inst.runtime->status().state == RuntimeState::WaitingForWorld);
  }

  // Real stepping resumes at ~5 Hz for >1 s -> WorldStartGate opens cleanly.
  for (int i = 0; i < 8; ++i) {
    now += 200;
    ++inst.env.update_calls;
    if (inst.env.counter) ++*inst.env.counter;
    inst.runtime->pump(now);
  }
  CHECK(inst.runtime->status().state == RuntimeState::Running);
}

TEST_CASE("SaveBridgeChannel resync.status reports ERR:fail_closed when blocked",
          "[save_provider][fail_closed]") {
  SaveBridgeChannelConfig cfg;
  cfg.read_fail_closed_reason = []() -> std::optional<std::string> {
    return std::string("det_sim_step: GameSim::Step (not found)");
  };
  SaveBridgeChannel ch(std::move(cfg));
  CHECK(ch.handle_ipc("resync.status") ==
        "ERR:fail_closed:det_sim_step: GameSim::Step (not found)");
}

TEST_CASE("resync summaries list every stage as key=value", "[bridge][sync_runtime][resync]") {
  mf3::net::HostResyncCompleted host_done;
  host_done.transfer_id = 7;
  host_done.compressed_bytes = 4'000'000;
  host_done.ready_clients = 1;
  host_done.timings = {.capture_ms = 3000,
                       .transfer_ms = 2000,
                       .await_ready_ms = 12000,
                       .host_load_ms = 9000,
                       .total_ms = 26000,
                       .read_ms = 40,
                       .sha_ms = 60,
                       .compress_ms = 900,
                       .transfer_polls = 40,
                       .chunks_sent = 31};
  const std::string host_line = format_host_resync_summary(host_done, 18'900'000);
  for (const char* part :
       {"sync: host resync SUMMARY tid=7", "total_ms=26000", "capture_ms=3000", "transfer_ms=2000",
        "await_ready_ms=12000", "host_load_ms=9000", "read_ms=40", "sha_ms=60", "compress_ms=900",
        "polls=40", "chunks=31", "bytes=18900000", "compressed=4000000", "send_Bps=2000000",
        "polls_per_s=20", "ready=1"}) {
    INFO(part << " in: " << host_line);
    CHECK(host_line.find(part) != std::string::npos);
  }

  mf3::net::ClientResyncCompleted client_done;
  client_done.transfer_id = 7;
  client_done.compressed_bytes = 4'000'000;
  client_done.timings = {.receive_ms = 2500,
                         .load_ms = 11000,
                         .wait_start_ms = 9500,
                         .total_ms = 23000,
                         .decompress_ms = 120,
                         .sha_ms = 60,
                         .write_ms = 80,
                         .chunks_received = 31};
  const std::string client_line = format_client_resync_summary(client_done, 18'900'000);
  for (const char* part :
       {"sync: client resync SUMMARY tid=7", "total_ms=23000", "receive_ms=2500", "load_ms=11000",
        "wait_start_ms=9500", "decompress_ms=120", "sha_ms=60", "write_ms=80", "chunks=31",
        "bytes=18900000", "compressed=4000000", "recv_Bps=1600000"}) {
    INFO(part << " in: " << client_line);
    CHECK(client_line.find(part) != std::string::npos);
  }

  // A stage under 1 ms gives rate 0, not a division by zero.
  mf3::net::HostResyncCompleted instant;
  instant.compressed_bytes = 10;
  CHECK(format_host_resync_summary(instant, 10).find("send_Bps=0 polls_per_s=0") !=
        std::string::npos);
}

// sync=menu (D-127): the session started in the main-menu lobby is taken over once the world
// runs.

namespace {

mf3::core::Hash256 menu_hash(std::uint8_t tag) {
  mf3::core::Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) h[i] = static_cast<std::uint8_t>(tag + i);
  return h;
}

// A session source the test fills by hand.
struct FakeMenuSource final : IMenuSessionSource {
  MenuSession next;
  bool pending = false;
  int takes = 0;
  MenuSession take_started_session() override {
    ++takes;
    return std::move(next);
  }
  [[nodiscard]] bool session_pending() const override { return pending; }
};

SyncOptions menu_options(IMenuSessionSource* source) {
  SyncOptions o;
  o.mode = mf3::bridge::SyncMode::Menu;
  o.sum_interval_ticks = 5;
  o.menu_sessions = source;
  return o;
}

// Two lobbies (host Ann, join Bob) on the in-memory network, driven to the given point.
struct MenuLobbyRig {
  mf3::bridge::test::MemNet mem;
  std::unique_ptr<NetMenuLobby> host;
  std::unique_ptr<NetMenuLobby> join;

  MenuLobbyRig() {
    host = make();
    join = make();
  }

  std::unique_ptr<NetMenuLobby> make() {
    NetMenuLobby::Options o;
    SyncOptions base;
    base.sum_interval_ticks = 5;
    o.host_config = session_host_config(base, HandshakeHashes{});
    o.client_config = session_client_config(base, HandshakeHashes{});
    o.save_sha256 = [](const std::string&) -> std::optional<mf3::core::Hash256> {
      return menu_hash(0x31);
    };
    o.clock = [this] { return mem.net.now_ms(); };
    o.run_thread = false;
    return std::make_unique<NetMenuLobby>(std::make_unique<mf3::bridge::test::MemTransport>(mem),
                                          std::move(o));
  }

  void pump(int steps = 1) {
    for (int s = 0; s < steps; ++s) {
      mem.net.advance_by(10);
      host->pump_once(mem.net.now_ms());
      join->pump_once(mem.net.now_ms());
    }
  }
  template <class Pred>
  bool pump_until(Pred pred) {
    for (int i = 0; i < 400 && !pred(); ++i) pump();
    return pred();
  }

  // Lobby open, Bob ready with his mods, the start given: both "loading".
  void start() {
    mf3::core::ModSyncManifest manifest;
    manifest.mp_version = "0.1.0";
    manifest.mp_digest = menu_hash(0x5A);
    IMenuLobbyNet::HostParams p;
    p.name = "Ann";
    p.port = 27150;
    p.save_name = "Lakeside";
    REQUIRE_FALSE(host->host(p, manifest).has_value());
    REQUIRE(pump_until([&] { return host->state().phase == "lobby"; }));
    REQUIRE_FALSE(join->join("Bob", "host", 27150).has_value());
    REQUIRE(pump_until([&] { return join->state().phase == "lobby"; }));
    mf3::core::ModSyncStatus ready;
    ready.state = mf3::core::SyncState::Ready;
    join->report_mod_status(ready);
    join->set_ready(true);
    pump(30);
    REQUIRE_FALSE(host->start().has_value());
    REQUIRE(pump_until([&] { return join->state().start_requested; }));
  }

  // Both worlds loaded: the session starts on both sides.
  void load() {
    join->loaded();
    REQUIRE(pump_until([&] { return join->state().session_start; }));
    host->loaded();
    REQUIRE(host->state().session_start);
  }
};

}  // namespace

TEST_CASE("sync=menu: a world without a lobby session stays single player until the next world",
          "[runtime][menu]") {
  FakeMenuSource source;
  Instance game(menu_options(&source));
  mf3::sync::TimeMs now = 0;
  load_world(game, now, 711);
  world(game, now, 60, true);
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.count("single player") == 1);
  FakeCall build(52);
  CHECK(game.runtime->on_add(build.call()) == Verdict::PassToGame);

  // A lobby session started while this world runs is not taken by it.
  source.next.host = std::make_unique<mf3::net::LockstepHost>(
      session_host_config(menu_options(&source), HandshakeHashes{}));
  world(game, now, 100, true);
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(source.takes == 1);

  world(game, now, 80, false);  // back to the main menu
  world(game, now, 400, false);
  load_world(game, now, 712);
  world(game, now, 60, true);
  CHECK(game.runtime->status().state == RuntimeState::Running);
  CHECK(game.env.logged("lobby session taken over as host"));
  CHECK(game.runtime->resync_status().find("role=host") != std::string::npos);

  // After that session the runtime waits for a lobby again: the next world alone is single player.
  world(game, now, 80, false);
  REQUIRE(game.runtime->status().state == RuntimeState::Stopped);
  world(game, now, 400, false);
  load_world(game, now, 713);
  world(game, now, 60, true);
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.count("single player") == 2);
  CHECK_FALSE(game.env.logged("host listening"));
}

TEST_CASE("sync=menu: a world found while the players load waits for the lobby session",
          "[runtime][menu]") {
  FakeMenuSource source;
  source.pending = true;
  Instance game(menu_options(&source));
  mf3::sync::TimeMs now = 0;
  run(game, now, 20);
  CHECK(game.runtime->status().state == RuntimeState::WaitingForWorld);
  CHECK(game.env.count("waiting for the lobby session") == 1);

  source.pending = false;
  source.next.host = std::make_unique<mf3::net::LockstepHost>(
      session_host_config(menu_options(&source), HandshakeHashes{}));
  run(game, now, 2);
  CHECK(game.runtime->status().state == RuntimeState::Running);
}

TEST_CASE("sync=menu without a lobby stops at the first world", "[runtime][menu]") {
  Instance game(menu_options(nullptr));
  mf3::sync::TimeMs now = 0;
  run(game, now, 2);
  CHECK(game.runtime->status().state == RuntimeState::Stopped);
  CHECK(game.env.logged("sync=menu without a lobby"));
}

TEST_CASE("sync=menu: the session of a menu lobby is driven by both runtimes",
          "[runtime][menu][pair]") {
  MenuLobbyRig rig;
  rig.start();
  // The joining game finds its world while the host still loads: it waits for the session.
  Instance join(menu_options(rig.join.get()));
  join.env.counter = 5000;
  join.runtime->pump(rig.mem.net.now_ms());
  CHECK(join.runtime->status().state == RuntimeState::WaitingForWorld);
  CHECK(join.env.logged("waiting for the lobby session"));

  rig.load();
  Instance host(menu_options(rig.host.get()));
  for (int s = 0; s < 400; ++s) {
    rig.pump(5);  // 50 ms; the lobbies only poll until the hand-over
    const auto now = rig.mem.net.now_ms();
    ++*host.env.counter;
    ++*join.env.counter;
    host.runtime->pump(now);
    join.runtime->pump(now);
  }
  REQUIRE(host.runtime->status().state == RuntimeState::Running);
  REQUIRE(join.runtime->status().state == RuntimeState::Running);
  CHECK(host.env.logged("lobby session taken over as host"));
  CHECK(join.env.logged("lobby session taken over as join"));
  const auto host_tick = host.runtime->status().last_tick;
  const auto join_tick = join.runtime->status().last_tick;
  REQUIRE((host_tick && join_tick));
  CHECK(*host_tick > 30);
  CHECK(*join_tick + 10 >= *host_tick);
  CHECK_FALSE(host.env.logged("DESYNC"));
  CHECK_FALSE(join.env.logged("DESYNC"));
  CHECK_FALSE(rig.host->session_pending());
  CHECK(rig.host->host_port() == 0);  // the listener closed with the hand-over
}
