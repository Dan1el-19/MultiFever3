#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "mf3/bridge/save_provider.hpp"
#include "sha256_portable.hpp"
#include "temp_token.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
using mf3::test::PortableSha256;

namespace {

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const char* tag) {
    static std::atomic<std::uint64_t> seq{0};
    path = std::filesystem::temp_directory_path() /
           ("mf3_bridge_save_test_" + std::string(tag) + "_" + mf3::test::process_token() + "_" +
            std::to_string(++seq));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

class ScriptedSaveDriver final : public IGameSaveDriver {
 public:
  std::vector<std::uint8_t> save_bytes;
  GameOpState save_state = GameOpState::Succeeded;
  GameOpState load_state = GameOpState::Succeeded;
  bool write_save_on_start = true;
  bool tamper_on_load = false;
  int cancel_save_calls = 0;
  int cancel_load_calls = 0;
  std::vector<LoadRequest> loads;
  std::string detail;
  std::optional<Errc> start_save_error;

  [[nodiscard]] std::string last_error_detail(std::uint64_t) const override { return detail; }

  Result<void> start_save(const SaveRequest& req) override {
    if (start_save_error) return fail(*start_save_error);
    if (write_save_on_start) {
      std::ofstream out(req.save_path, std::ios::binary | std::ios::trunc);
      if (!save_bytes.empty()) {
        out.write(reinterpret_cast<const char*>(save_bytes.data()),
                  static_cast<std::streamsize>(save_bytes.size()));
      }
    }
    saves_[req.transfer_id] = req;
    return {};
  }
  Result<GameOpState> poll_save(std::uint64_t tid) override {
    if (!saves_.contains(tid)) return fail(Errc::NotFound);
    return save_state;
  }
  void cancel_save(std::uint64_t tid) noexcept override {
    ++cancel_save_calls;
    saves_.erase(tid);
  }
  Result<void> start_load(const LoadRequest& req) override {
    loads.push_back(req);
    loads_map_[req.transfer_id] = req;
    return {};
  }
  Result<GameOpState> poll_load(std::uint64_t tid) override {
    const auto it = loads_map_.find(tid);
    if (it == loads_map_.end()) return fail(Errc::NotFound);
    if (tamper_on_load && load_state == GameOpState::Succeeded) {
      std::ofstream out(it->second.save_path, std::ios::binary | std::ios::trunc);
      const std::string bad = "corrupted";
      out.write(bad.data(), static_cast<std::streamsize>(bad.size()));
    }
    return load_state;
  }
  void cancel_load(std::uint64_t tid) noexcept override {
    ++cancel_load_calls;
    loads_map_.erase(tid);
  }

 private:
  std::map<std::uint64_t, SaveRequest> saves_;
  std::map<std::uint64_t, LoadRequest> loads_map_;
};

SaveMetadata wait_capture(GameSaveProvider& provider, std::uint64_t tid) {
  for (int i = 0; i < 200; ++i) {
    const auto res = provider.poll_capture(tid);
    REQUIRE(res.has_value());
    if (res->has_value()) return **res;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  FAIL("poll_capture timed out");
  return {};
}

Hash256 wait_host_load(GameSaveProvider& provider, std::uint64_t tid, const SaveMetadata& meta) {
  for (int i = 0; i < 200; ++i) {
    const auto res = provider.poll_host_load(tid, meta);
    REQUIRE(res.has_value());
    if (res->has_value()) return **res;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  FAIL("poll_host_load timed out");
  return {};
}

Hash256 wait_writer_load(ISaveWriter& writer) {
  for (int i = 0; i < 200; ++i) {
    const auto res = writer.poll_load();
    REQUIRE(res.has_value());
    if (res->has_value()) return **res;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  FAIL("poll_load timed out");
  return {};
}

std::string extract_load_nonce(std::string_view reply) {
  const std::size_t last = reply.rfind(':');
  REQUIRE(last != std::string_view::npos);
  return std::string(reply.substr(last + 1));
}

}  // namespace

TEST_CASE("GameSaveProvider captures, serves concurrent readers, runs B1 host load, and cleans up",
          "[bridge][save_provider]") {
  TempDir dir("capture");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.save_bytes.resize(20000);
  for (std::size_t i = 0; i < drv.save_bytes.size(); ++i) {
    drv.save_bytes[i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
  }
  const Hash256 expected_hash = sha.compute(drv.save_bytes);

  std::vector<WorldNonce> nonces;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 77;
  cfg.on_world_nonce = [&](WorldNonce n) { nonces.push_back(n); };

  GameSaveProvider provider(sha, drv, cfg);
  REQUIRE(provider.begin_capture(1, 50, 9001).has_value());
  const SaveMetadata meta = wait_capture(provider, 1);
  CHECK(meta.start_tick == 50);
  CHECK(meta.uncompressed_bytes == drv.save_bytes.size());
  CHECK(meta.save_sha256 == expected_hash);

  // Two independent readers reading at different chunk sizes.
  auto r1 = provider.open_reader(1);
  auto r2 = provider.open_reader(1);
  REQUIRE(r1.has_value());
  REQUIRE(r2.has_value());

  std::vector<std::uint8_t> out1;
  std::array<std::uint8_t, 333> buf1{};
  for (;;) {
    const auto got = (*r1)->read(buf1);
    REQUIRE(got.has_value());
    if (*got == 0) break;
    out1.insert(out1.end(), buf1.begin(), buf1.begin() + static_cast<std::ptrdiff_t>(*got));
  }
  CHECK(out1 == drv.save_bytes);
  r1->reset();

  // B1: host loads its own captured save and verifies disk hash.
  REQUIRE(provider.begin_host_load(1, meta, 9001).has_value());
  REQUIRE(nonces.size() == 1);
  CHECK(nonces[0] == 9001);
  REQUIRE(drv.loads.size() == 1);
  CHECK(drv.loads[0].is_host);
  const Hash256 host_hash = wait_host_load(provider, 1, meta);
  CHECK(host_hash == expected_hash);

  const std::filesystem::path snap_path = drv.loads[0].save_path;
  REQUIRE(std::filesystem::exists(snap_path));

  // Release snapshot while reader r2 is STILL open: file must remain readable until r2 closes!
  provider.release_snapshot(1);
  CHECK(provider.active_snapshot_count() == 0);
  std::vector<std::uint8_t> out2;
  std::array<std::uint8_t, 4096> buf2{};
  for (;;) {
    const auto got = (*r2)->read(buf2);
    REQUIRE(got.has_value());
    if (*got == 0) break;
    out2.insert(out2.end(), buf2.begin(), buf2.begin() + static_cast<std::ptrdiff_t>(*got));
  }
  CHECK(out2 == drv.save_bytes);
  r2->reset();
  // Once last reader closed after release_snapshot, snapshot file is removed from disk.
  CHECK_FALSE(std::filesystem::exists(snap_path));
}

TEST_CASE("GameSaveProvider supports 0-byte saves and detects host post-load tampering",
          "[bridge][save_provider]") {
  TempDir dir("zero_and_tamper");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 88;
  GameSaveProvider provider(sha, drv, cfg);

  // 0-byte capture.
  drv.save_bytes.clear();
  REQUIRE(provider.begin_capture(1, 0, 11).has_value());
  const SaveMetadata meta0 = wait_capture(provider, 1);
  CHECK(meta0.uncompressed_bytes == 0);
  CHECK(meta0.save_sha256 == sha.compute({}));
  provider.release_snapshot(1);

  // Tampered file during B1 host load -> poll_host_load reports error (size mismatch) or bad hash.
  drv.save_bytes = {1, 2, 3, 4, 5};
  drv.tamper_on_load = true;
  REQUIRE(provider.begin_capture(2, 10, 22).has_value());
  const SaveMetadata meta2 = wait_capture(provider, 2);
  REQUIRE(provider.begin_host_load(2, meta2, 22).has_value());
  bool saw_error = false;
  for (int i = 0; i < 200; ++i) {
    const auto res = provider.poll_host_load(2, meta2);
    if (!res) {
      saw_error = true;
      break;
    }
    if (res->has_value()) {
      CHECK(**res != meta2.save_sha256);
      saw_error = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(saw_error);
  provider.release_snapshot(2);
}

namespace {

struct LogSink {
  std::vector<std::string> lines;
  [[nodiscard]] std::function<void(std::string_view)> fn() {
    return [this](std::string_view l) { lines.emplace_back(l); };
  }
  [[nodiscard]] std::string find(std::string_view part) const {
    for (const auto& l : lines) {
      if (l.find(part) != std::string::npos) return l;
    }
    return {};
  }
  [[nodiscard]] bool has_all(std::initializer_list<std::string_view> parts) const {
    for (const auto& l : lines) {
      bool all = true;
      for (const auto p : parts) all = all && l.find(p) != std::string::npos;
      if (all) return true;
    }
    return false;
  }
  [[nodiscard]] std::string dump() const {
    std::string out;
    for (const auto& l : lines) out += l + "\n";
    return out;
  }
};

}  // namespace

TEST_CASE("GameSaveProvider FileSaveWriter stages atomically, verifies hash, and cleans on abort",
          "[bridge][save_provider]") {
  TempDir dir("writer");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  std::vector<WorldNonce> nonces;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 99;
  cfg.on_world_nonce = [&](WorldNonce n) { nonces.push_back(n); };
  LogSink sink;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  const std::vector<std::uint8_t> payload = {'M', 'F', '3', 'S', 'A', 'V', 0, 1, 2, 3};
  const SaveMetadata meta{
      .start_tick = 15,
      .uncompressed_bytes = payload.size(),
      .save_sha256 = sha.compute(payload),
  };

  // Happy path: write in pieces, begin_load renames .sav.tmp -> .sav, poll_load verifies disk hash.
  {
    auto w = provider.begin_receive(3, meta, 777);
    REQUIRE(w.has_value());
    REQUIRE((*w)->write(std::span<const std::uint8_t>(payload).first(4)).has_value());
    REQUIRE((*w)->write(std::span<const std::uint8_t>(payload).subspan(4)).has_value());
    // Overflow beyond declared uncompressed_bytes rejected.
    const std::array<std::uint8_t, 1> extra = {9};
    CHECK((*w)->write(extra).error() == Errc::TooLarge);
    REQUIRE((*w)->begin_load(meta, 777).has_value());
    REQUIRE(nonces.size() == 1);
    CHECK(nonces[0] == 777);
    CHECK(wait_writer_load(**w) == meta.save_sha256);
    // The client load is timed in stages: prepare, game load, verification hash (logged once).
    INFO(sink.dump());
    CHECK(sink.has_all({"resync provider: client load done", "tid=3", "prepare_ms=",
                        "game_load_ms=", "verify_hash_ms=", "since_begin_ms="}));
    (void)(*w)->poll_load();
    CHECK(std::count_if(sink.lines.begin(), sink.lines.end(), [](const std::string& l) {
            return l.find("client load done") != std::string::npos;
          }) == 1);
  }
  // Destructor removed staged files.
  CHECK(std::filesystem::is_empty(dir.path));

  // Abort path cleans up .sav.tmp immediately.
  auto w2 = provider.begin_receive(4, meta, 888);
  REQUIRE(w2.has_value());
  REQUIRE((*w2)->write(std::span<const std::uint8_t>(payload).first(3)).has_value());
  CHECK_FALSE(std::filesystem::is_empty(dir.path));
  (*w2)->abort();
  CHECK(std::filesystem::is_empty(dir.path));
  CHECK((*w2)->write(std::span<const std::uint8_t>(payload).first(1)).error() == Errc::OutOfOrder);
}

TEST_CASE(
    "SaveBridgeChannel requires C++ load_nonce, load_begin, and live world state to complete LOAD",
    "[bridge][save_provider][load_confirm]") {
  std::optional<std::int64_t> engine_counter;
  SaveBridgeChannelConfig cfg;
  cfg.read_engine_update_count = [&engine_counter]() { return engine_counter; };
  SaveBridgeChannel ch(cfg);

  // Poll before hello or with spoofed generation is rejected.
  CHECK(ch.handle_ipc("resync.poll") == "ERR:missing_gen");
  CHECK(ch.handle_ipc("resync.poll:1") == "ERR:stale_gen");
  CHECK(ch.handle_ipc("resync.hello") == "OK:1");
  CHECK(ch.handle_ipc("resync.poll:99") == "ERR:stale_gen");
  CHECK(ch.handle_ipc("resync.poll:1") == "NONE");

  // Save flow captures world state proof for B1 host reload.
  REQUIRE(
      ch.start_save(SaveRequest{.transfer_id = 5, .save_name = "mf3_resync_1_5", .save_path = {}})
          .has_value());
  CHECK(*ch.poll_save(5) == GameOpState::Pending);
  CHECK(ch.handle_ipc("resync.poll:1") == "SAVE:5:mf3_resync_1_5");
  CHECK(ch.handle_ipc("resync.poll:1") == "NONE");
  CHECK(ch.handle_ipc("resync.done:5:save:ok:0:4200:4205") == "OK");
  CHECK(*ch.poll_save(5) == GameOpState::Succeeded);
  const auto saved_world = ch.saved_world_state(5);
  REQUIRE(saved_world.has_value());
  CHECK(*saved_world ==
        WorldStateProof{.world_entity = 0, .update_count = 4200, .tick_count = 4205});

  // Start LOAD with expected_update_count = 4200.
  REQUIRE(ch.start_load(LoadRequest{.transfer_id = 5,
                                    .save_name = "mf3_resync_1_5",
                                    .save_path = {},
                                    .meta = {},
                                    .is_host = true,
                                    .expected_update_count = 4200,
                                    .max_update_count_ahead = 20})
              .has_value());
  CHECK(*ch.poll_load(5) == GameOpState::Pending);

  const std::string load_msg = ch.handle_ipc("resync.poll:1");
  REQUIRE(load_msg.starts_with("LOAD:5:mf3_resync_1_5:host:"));
  const std::string nonce = extract_load_nonce(load_msg);
  CHECK(nonce != "0");

  // Unauthenticated resync.done:...:load:ok is forbidden.
  CHECK(ch.handle_ipc("resync.done:5:load:ok") == "ERR:use_resync_loaded");
  CHECK(*ch.poll_load(5) == GameOpState::Pending);

  // Spurious resync.hello BEFORE load_begin must NOT complete LOAD and must NOT issue CONFIRM.
  CHECK(ch.handle_ipc("resync.hello") == "OK:2");
  CHECK(*ch.poll_load(5) == GameOpState::Pending);
  // Trying resync.loaded before load_begin is rejected.
  CHECK(ch.handle_ipc("resync.loaded:5:" + nonce + ":2:0:4200:4205") == "ERR:not_invoked");
  CHECK(*ch.poll_load(5) == GameOpState::Pending);

  // Cancel and start a fresh load on gen 2 for clean load_begin -> hello -> loaded flow.
  ch.cancel_load(5);
  CHECK(ch.handle_ipc("resync.poll:2") == "CANCEL:5");

  REQUIRE(ch.start_load(LoadRequest{.transfer_id = 6,
                                    .save_name = "mf3_resync_1_6",
                                    .save_path = {},
                                    .meta = {},
                                    .is_host = true,
                                    .expected_update_count = 4200,
                                    .max_update_count_ahead = 20})
              .has_value());
  const std::string load6 = ch.handle_ipc("resync.poll:2");
  REQUIRE(load6.starts_with("LOAD:6:mf3_resync_1_6:host:"));
  const std::string nonce6 = extract_load_nonce(load6);
  CHECK(nonce6 != nonce);

  // Wrong nonce or stale gen on load_begin rejected.
  CHECK(ch.handle_ipc("resync.load_begin:6:12345:2") == "ERR:bad_nonce");
  CHECK(ch.handle_ipc("resync.load_begin:6:" + nonce6 + ":1") == "ERR:stale_gen");
  CHECK(ch.handle_ipc("resync.load_begin:6:" + nonce6 + ":2") == "OK");

  // Fresh Lua state says resync.hello -> gets gen 3 + CONFIRM challenge, LOAD stays Pending!
  CHECK(ch.handle_ipc("resync.hello") == "OK:3:CONFIRM:6:" + nonce6 + ":mf3_resync_1_6");
  CHECK(*ch.poll_load(6) == GameOpState::Pending);

  // Another spurious resync.hello (e.g. second VM / menu) STILL leaves LOAD Pending!
  CHECK(ch.handle_ipc("resync.hello") == "OK:4:CONFIRM:6:" + nonce6 + ":mf3_resync_1_6");
  CHECK(*ch.poll_load(6) == GameOpState::Pending);

  // Wrong nonce, stale generation, or no live world (-1) all rejected without completing LOAD.
  CHECK(ch.handle_ipc("resync.loaded:6:999:4:0:4200:4205") == "ERR:bad_nonce");
  CHECK(ch.handle_ipc("resync.loaded:6:" + nonce6 + ":3:0:4200:4205") == "ERR:stale_gen");
  CHECK(ch.handle_ipc("resync.loaded:6:" + nonce6 + ":2:0:4200:4205") == "ERR:stale_gen");
  CHECK(ch.handle_ipc("resync.loaded:6:" + nonce6 + ":4:-1:0:0") == "ERR:no_world");
  CHECK(*ch.poll_load(6) == GameOpState::Pending);

  // Engine counter matches live reloaded world -> resync.loaded succeeds!
  engine_counter = 4202;
  CHECK(ch.handle_ipc("resync.loaded:6:" + nonce6 + ":4:0:4200:4205") == "OK");
  CHECK(*ch.poll_load(6) == GameOpState::Succeeded);
  REQUIRE(ch.last_loaded_world_state().has_value());
  CHECK(*ch.last_loaded_world_state() ==
        WorldStateProof{.world_entity = 0, .update_count = 4200, .tick_count = 4205});
}

TEST_CASE(
    "SaveBridgeChannel rejects wrong world state and engine counter mismatch on resync.loaded",
    "[bridge][save_provider][load_confirm]") {
  std::optional<std::int64_t> engine_counter;
  SaveBridgeChannelConfig cfg;
  cfg.read_engine_update_count = [&engine_counter]() { return engine_counter; };
  SaveBridgeChannel ch(cfg);
  CHECK(ch.handle_ipc("resync.hello") == "OK:1");

  // Case 1: loaded world's update_count is behind expected_update_count -> Failed (world_mismatch).
  REQUIRE(ch.start_load(LoadRequest{.transfer_id = 10,
                                    .save_name = "mf3_resync_1_10",
                                    .save_path = {},
                                    .meta = {},
                                    .is_host = true,
                                    .expected_update_count = 5000,
                                    .max_update_count_ahead = 10})
              .has_value());
  const std::string n10 = extract_load_nonce(ch.handle_ipc("resync.poll:1"));
  CHECK(ch.handle_ipc("resync.load_begin:10:" + n10 + ":1") == "OK");
  CHECK(ch.handle_ipc("resync.hello") == "OK:2:CONFIRM:10:" + n10 + ":mf3_resync_1_10");
  CHECK(ch.handle_ipc("resync.loaded:10:" + n10 + ":2:0:100:100") == "ERR:world_mismatch");
  CHECK(*ch.poll_load(10) == GameOpState::Failed);
  CHECK(ch.last_error_detail() == "world_mismatch:expected=5000:got=100:max=10");

  // Case 2: Lua claims update_count=5000 but C++ engine counter says 9999 -> engine_world_mismatch.
  engine_counter = 9999;
  REQUIRE(ch.start_load(LoadRequest{.transfer_id = 11,
                                    .save_name = "mf3_resync_1_11",
                                    .save_path = {},
                                    .meta = {},
                                    .is_host = false,
                                    .expected_update_count = std::nullopt,
                                    .max_update_count_ahead = 50})
              .has_value());
  const std::string n11 = extract_load_nonce(ch.handle_ipc("resync.poll:2"));
  CHECK(ch.handle_ipc("resync.load_begin:11:" + n11 + ":2") == "OK");
  CHECK(ch.handle_ipc("resync.hello") == "OK:3:CONFIRM:11:" + n11 + ":mf3_resync_1_11");
  CHECK(ch.handle_ipc("resync.loaded:11:" + n11 + ":3:0:5000:5000") == "ERR:engine_world_mismatch");
  CHECK(*ch.poll_load(11) == GameOpState::Failed);
  CHECK(ch.last_error_detail() == "engine_world_mismatch:engine=9999:got=5000:max=50");

  // Case 3: Lua-side load failure (e.g. save_not_found) still reports cleanly via resync.done.
  REQUIRE(ch.start_load(LoadRequest{.transfer_id = 12,
                                    .save_name = "mf3_resync_1_12",
                                    .save_path = {},
                                    .meta = {},
                                    .is_host = false})
              .has_value());
  static_cast<void>(ch.handle_ipc("resync.poll:3"));
  CHECK(ch.handle_ipc("resync.done:12:load:err:save_not_found") == "OK");
  CHECK(*ch.poll_load(12) == GameOpState::Failed);
  CHECK(ch.last_error_detail() == "save_not_found");
}

TEST_CASE("SaveBridgeChannel dispatches resync.trigger, resync.status, and resync.force_desync",
          "[bridge][save_provider][control_ipc]") {
  SaveBridgeChannel ch;
  CHECK(ch.handle_ipc("resync.trigger") == "ERR:no_sync_runtime");
  CHECK(ch.handle_ipc("resync.status") == "ERR:no_sync_runtime");
  CHECK(ch.handle_ipc("resync.force_desync") == "ERR:no_sync_runtime");

  CHECK(ch.handle_ipc("resync.trigger:") == "ERR:bad_reason");
  CHECK(ch.handle_ipc("resync.trigger:" + std::string(65, 'a')) == "ERR:bad_reason");
  CHECK(ch.handle_ipc("resync.trigger:bad\nline") == "ERR:bad_reason");

  std::string captured_reason;
  int force_calls = 0;
  ch.set_control_handlers(ResyncControlHandlers{
      .on_trigger =
          [&](std::string_view reason) {
            captured_reason = std::string(reason);
            return std::string("OK:queued");
          },
      .on_status = []() { return std::string("state=running role=host resyncing=0"); },
      .on_force_desync =
          [&]() {
            ++force_calls;
            return std::string("OK:armed");
          },
  });

  CHECK(ch.handle_ipc("resync.trigger") == "OK:queued");
  CHECK(captured_reason == "manual");
  CHECK(ch.handle_ipc("resync.trigger:manual_console") == "OK:queued");
  CHECK(captured_reason == "manual_console");
  CHECK(ch.handle_ipc("resync.status") == "OK:state=running role=host resyncing=0");
  CHECK(ch.handle_ipc("resync.force_desync") == "OK:armed");
  CHECK(force_calls == 1);

  ch.clear_control_handlers();
  CHECK(ch.handle_ipc("resync.trigger") == "ERR:no_sync_runtime");
  CHECK(ch.handle_ipc("resync.status") == "ERR:no_sync_runtime");
  CHECK(ch.handle_ipc("resync.force_desync") == "ERR:no_sync_runtime");
}

TEST_CASE("SaveBridgeChannel and GameSaveProvider never overwrite an in-progress save or load",
          "[bridge][save_provider][no_overwrite]") {
  SaveBridgeChannel ch;
  CHECK(ch.handle_ipc("resync.hello") == "OK:1");

  // Pending save blocks both overlapping start_save and overlapping start_load.
  REQUIRE(
      ch.start_save(SaveRequest{.transfer_id = 1, .save_name = "mf3_resync_1_1", .save_path = {}})
          .has_value());
  CHECK(ch.start_save(SaveRequest{.transfer_id = 2, .save_name = "mf3_resync_1_2", .save_path = {}})
            .error() == Errc::OutOfOrder);
  CHECK(ch.start_load(LoadRequest{.transfer_id = 3, .save_name = "mf3_resync_1_3", .save_path = {}})
            .error() == Errc::OutOfOrder);
  CHECK(ch.stats().saves_started == 1);
  CHECK(ch.stats().loads_started == 0);
  CHECK(*ch.poll_save(1) == GameOpState::Pending);
  CHECK(ch.poll_save(2).error() == Errc::NotFound);

  // Original save still completes intact.
  CHECK(ch.handle_ipc("resync.poll:1") == "SAVE:1:mf3_resync_1_1");
  CHECK(ch.handle_ipc("resync.done:1:save:ok") == "OK");
  CHECK(*ch.poll_save(1) == GameOpState::Succeeded);

  // Pending load blocks both overlapping start_load and overlapping start_save.
  REQUIRE(
      ch
          .start_load(LoadRequest{
              .transfer_id = 4, .save_name = "mf3_resync_1_4", .save_path = {}, .is_host = true})
          .has_value());
  CHECK(ch.start_load(LoadRequest{.transfer_id = 5, .save_name = "mf3_resync_1_5", .save_path = {}})
            .error() == Errc::OutOfOrder);
  CHECK(ch.start_save(SaveRequest{.transfer_id = 6, .save_name = "mf3_resync_1_6", .save_path = {}})
            .error() == Errc::OutOfOrder);
  CHECK(ch.stats().loads_started == 1);
  CHECK(ch.stats().saves_started == 1);
  CHECK(*ch.poll_load(4) == GameOpState::Pending);

  // After cancel_load, a new operation is accepted cleanly.
  ch.cancel_load(4);
  REQUIRE(
      ch.start_save(SaveRequest{.transfer_id = 6, .save_name = "mf3_resync_1_6", .save_path = {}})
          .has_value());
  CHECK(*ch.poll_save(6) == GameOpState::Pending);

  // GameSaveProvider + SaveBridgeChannel end-to-end: overlapping capture & B1 host load proof.
  TempDir dir("no_overwrite");
  PortableSha256 sha;
  SaveBridgeChannel drv;
  CHECK(drv.handle_ipc("resync.hello") == "OK:1");
  SaveProviderConfig pcfg;
  pcfg.save_dir = dir.path;
  pcfg.process_id = 55;
  GameSaveProvider provider(sha, drv, pcfg);

  REQUIRE(provider.begin_capture(10, 100, 777).has_value());
  // Overlapping capture with another transfer_id is rejected without overwriting transfer 10.
  CHECK(provider.begin_capture(11, 101, 778).error() == Errc::OutOfOrder);
  CHECK(provider.active_snapshot_count() == 1);

  // Complete capture 10 with saved world proof update_count=8800.
  CHECK(drv.handle_ipc("resync.poll:1") == "SAVE:10:mf3_resync_55_10");
  {
    std::ofstream out(dir.path / "mf3_resync_55_10.sav", std::ios::binary);
    out << "SAVE_DATA";
  }
  CHECK(drv.handle_ipc("resync.done:10:save:ok:0:8800:8805") == "OK");
  const SaveMetadata meta10 = wait_capture(provider, 10);

  // B1 host load automatically propagates expected_update_count=8800 from saved_world_state(10).
  REQUIRE(provider.begin_host_load(10, meta10, 777).has_value());
  // Overlapping begin_capture while host load is pending is rejected.
  CHECK(provider.begin_capture(12, 102, 779).error() == Errc::OutOfOrder);

  const std::string load10 = drv.handle_ipc("resync.poll:1");
  REQUIRE(load10.starts_with("LOAD:10:mf3_resync_55_10:host:"));
  const std::string n10 = extract_load_nonce(load10);
  CHECK(drv.handle_ipc("resync.load_begin:10:" + n10 + ":1") == "OK");
  CHECK(drv.handle_ipc("resync.hello") == "OK:2:CONFIRM:10:" + n10 + ":mf3_resync_55_10");
  CHECK(drv.handle_ipc("resync.loaded:10:" + n10 + ":2:0:8800:8805") == "OK");
  CHECK(wait_host_load(provider, 10, meta10) == meta10.save_sha256);
  provider.release_snapshot(10);
}

// ---- Diagnostics: one log line per failure (docs/SAVE_PROVIDER.md, "Diagnostyka") --------------

namespace {

Result<std::optional<SaveMetadata>> poll_capture_until_done(GameSaveProvider& provider,
                                                            std::uint64_t tid) {
  for (int i = 0; i < 400; ++i) {
    auto res = provider.poll_capture(tid);
    if (!res || res->has_value()) return res;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return fail(Errc::Closed);
}

}  // namespace

TEST_CASE("provider logs a failed save with the detail Lua reported",
          "[bridge][save_provider][diag]") {
  TempDir dir("diag_save");
  PortableSha256 sha;
  SaveBridgeChannel ch;
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 77;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, ch, cfg);

  REQUIRE(provider.begin_capture(3, 10, 5).has_value());
  CHECK(sink.has_all({"resync provider: save requested", "tid=3", "name=mf3_resync_77_3"}));
  CHECK(ch.handle_ipc("resync.hello") == "OK:1");
  CHECK(ch.handle_ipc("resync.poll:1") == "SAVE:3:mf3_resync_77_3");
  CHECK(ch.handle_ipc("resync.done:3:save:err:disk_full") == "OK");

  const auto res = provider.poll_capture(3);
  REQUIRE_FALSE(res.has_value());
  const std::string line = sink.find("poll_capture FAILED");
  INFO(sink.dump());
  CHECK(line ==
        "resync provider: poll_capture FAILED tid=3 stage=saving err=bad_value "
        "detail=disk_full path=mf3_resync_77_3.sav");
  // Polling a failed capture again does not repeat the line.
  static_cast<void>(provider.poll_capture(3));
  CHECK(std::count_if(sink.lines.begin(), sink.lines.end(), [](const std::string& l) {
          return l.find("FAILED") != std::string::npos;
        }) == 1);
}

TEST_CASE("provider logs progress lines once per capture", "[bridge][save_provider][diag]") {
  TempDir dir("diag_progress");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.save_bytes.assign(3000, 0x42);
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  const SaveMetadata meta = wait_capture(provider, 1);
  CHECK(meta.uncompressed_bytes == 3000);
  INFO(sink.dump());
  CHECK(sink.has_all({"resync provider: save requested", "tid=1"}));
  CHECK(
      sink.has_all({"resync provider: save reported ok by Lua", "tid=1", "exists=1", "size=3000",
                    "game_save_ms="}));
  CHECK(sink.has_all({"resync provider: hash started", "tid=1", "exists=1", "size=3000"}));
  CHECK(sink.has_all({"resync provider: hash done", "tid=1", "size=3000", "ms="}));
  for (const char* what : {"save requested", "save reported ok", "hash started", "hash done"}) {
    CHECK(std::count_if(sink.lines.begin(), sink.lines.end(), [what](const std::string& l) {
            return l.find(what) != std::string::npos;
          }) == 1);
  }
}

TEST_CASE("provider logs a save file that is missing when hashing starts",
          "[bridge][save_provider][diag]") {
  TempDir dir("diag_missing");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.write_save_on_start = false;
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  const auto res = poll_capture_until_done(provider, 1);
  REQUIRE_FALSE(res.has_value());
  CHECK(res.error() == Errc::NotFound);
  INFO(sink.dump());
  CHECK(sink.has_all({"resync provider: save reported ok by Lua", "exists=0"}));
  CHECK(sink.has_all({"resync provider: poll_capture FAILED tid=1 stage=hashing err=not_found",
                      "detail=file_missing", "path=mf3_resync_9_1.sav"}));
}

TEST_CASE("provider logs declared and read sizes when the save is too large",
          "[bridge][save_provider][diag]") {
  TempDir dir("diag_large");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.save_bytes.assign(5000, 1);
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.max_save_bytes = 1000;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  const auto res = poll_capture_until_done(provider, 1);
  REQUIRE_FALSE(res.has_value());
  INFO(sink.dump());
  CHECK(sink.has_all({"poll_capture FAILED tid=1 stage=hashing err=too_large", "detail=too_large",
                      "path=mf3_resync_9_1.sav", "size=5000/0"}));
}

TEST_CASE("provider logs begin_capture failures", "[bridge][save_provider][diag]") {
  TempDir dir("diag_begin");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  drv.start_save_error = Errc::OutOfOrder;
  REQUIRE_FALSE(provider.begin_capture(1, 5, 5).has_value());
  CHECK(sink.has_all({"resync provider: begin_capture FAILED tid=1 stage=saving err=out_of_order",
                      "detail=start_save"}));
  drv.start_save_error.reset();

  REQUIRE_FALSE(provider.begin_capture(0, 5, 5).has_value());
  CHECK(sink.has_all({"begin_capture FAILED tid=0 stage=none err=bad_value", "detail=bad_args"}));

  REQUIRE(provider.begin_capture(2, 5, 5).has_value());
  REQUIRE_FALSE(provider.begin_capture(3, 5, 5).has_value());
  CHECK(sink.has_all({"begin_capture FAILED tid=3 stage=none err=out_of_order", "detail=busy"}));
}

TEST_CASE("provider logs host load failures", "[bridge][save_provider][diag]") {
  TempDir dir("diag_host");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.save_bytes.assign(100, 3);
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  const SaveMetadata meta = wait_capture(provider, 1);

  SaveMetadata wrong = meta;
  wrong.uncompressed_bytes += 1;
  REQUIRE_FALSE(provider.begin_host_load(1, wrong, 5).has_value());
  CHECK(sink.has_all(
      {"begin_host_load FAILED tid=1 stage=ready err=out_of_order", "detail=meta_mismatch"}));
  REQUIRE_FALSE(provider.begin_host_load(77, meta, 5).has_value());
  CHECK(sink.has_all({"begin_host_load FAILED tid=77 stage=none err=not_found"}));

  drv.load_state = GameOpState::Failed;
  drv.detail = "world_mismatch";
  REQUIRE(provider.begin_host_load(1, meta, 5).has_value());
  const auto res = provider.poll_host_load(1, meta);
  REQUIRE_FALSE(res.has_value());
  CHECK(sink.has_all(
      {"poll_host_load FAILED tid=1 stage=host_loading err=bad_value", "detail=world_mismatch"}));
}

TEST_CASE("provider logs open_reader failures with the OS error", "[bridge][save_provider][diag]") {
  TempDir dir("diag_reader");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.save_bytes.assign(100, 3);
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, drv, cfg);

  REQUIRE_FALSE(provider.open_reader(5).has_value());
  CHECK(sink.has_all({"open_reader FAILED tid=5 stage=none err=not_found"}));

  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  static_cast<void>(wait_capture(provider, 1));
  std::filesystem::remove(dir.path / "mf3_resync_9_1.sav");
  REQUIRE_FALSE(provider.open_reader(1).has_value());
  INFO(sink.dump());
  CHECK(sink.has_all({"open_reader FAILED tid=1 stage=ready err=not_found", "detail=open_failed",
                      "path=mf3_resync_9_1.sav", "win32=2"}));
}

TEST_CASE("probe_open_for_read reports the OS error code", "[bridge][save_provider][diag]") {
  TempDir dir("diag_probe");
  const auto missing = probe_open_for_read(dir.path / "nope.sav");
  CHECK_FALSE(missing.ok);
  CHECK(missing.os_error == 2);
  {
    std::ofstream out(dir.path / "yes.sav", std::ios::binary);
    out << "x";
  }
  const auto present = probe_open_for_read(dir.path / "yes.sav");
  CHECK(present.ok);
  CHECK(present.os_error == 0);
  CHECK(describe_file(dir.path / "yes.sav") == "exists=1 size=1");
  CHECK(describe_file(dir.path / "nope.sav") == "exists=0");
}

TEST_CASE("sanitize_log_detail strips control characters and caps the length",
          "[bridge][save_provider][diag]") {
  CHECK(sanitize_log_detail("a b\r\nc\x01:d") == "a_b__c_:d");
  CHECK(sanitize_log_detail(std::string(500, 'x')).size() == 200);
  CHECK(sanitize_log_detail("").empty());
}

TEST_CASE("resync_debug keeps the failed save on disk, the default removes it",
          "[bridge][save_provider][diag]") {
  for (const bool keep : {false, true}) {
    TempDir dir("diag_keep");
    PortableSha256 sha;
    ScriptedSaveDriver drv;
    drv.save_bytes.assign(100, 3);
    drv.save_state = GameOpState::Failed;
    drv.detail = "boom";
    LogSink sink;
    SaveProviderConfig cfg;
    cfg.save_dir = dir.path;
    cfg.process_id = 9;
    cfg.keep_snapshot_on_failure = keep;
    cfg.log = sink.fn();
    GameSaveProvider provider(sha, drv, cfg);

    REQUIRE(provider.begin_capture(1, 5, 5).has_value());
    REQUIRE_FALSE(provider.poll_capture(1).has_value());
    const auto path = dir.path / "mf3_resync_9_1.sav";
    REQUIRE(std::filesystem::exists(path));
    provider.release_snapshot(1);
    CHECK(std::filesystem::exists(path) == keep);
    CHECK(sink.has_all({"resync provider: kept snapshot"}) == keep);
  }
}

TEST_CASE("resync_debug keeps a Ready snapshot released without a finished host load",
          "[bridge][save_provider][diag]") {
  for (const bool keep : {false, true}) {
    TempDir dir("diag_keep_ready");
    PortableSha256 sha;
    ScriptedSaveDriver drv;
    drv.save_bytes.assign(100, 3);
    LogSink sink;
    SaveProviderConfig cfg;
    cfg.save_dir = dir.path;
    cfg.process_id = 9;
    cfg.keep_snapshot_on_failure = keep;
    cfg.log = sink.fn();
    GameSaveProvider provider(sha, drv, cfg);
    REQUIRE(provider.begin_capture(1, 5, 5).has_value());
    static_cast<void>(wait_capture(provider, 1));
    // Transfer loop failed (e.g. open_reader / compressor) -> net releases the snapshot.
    provider.release_snapshot(1);
    CHECK(std::filesystem::exists(dir.path / "mf3_resync_9_1.sav") == keep);
    CHECK(sink.has_all({"resync provider: kept snapshot", "stage=ready"}) == keep);
  }
}

TEST_CASE("resync_debug still removes a snapshot that was used successfully",
          "[bridge][save_provider][diag]") {
  TempDir dir("diag_keep_ok");
  PortableSha256 sha;
  ScriptedSaveDriver drv;
  drv.save_bytes.assign(100, 3);
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.keep_snapshot_on_failure = true;
  GameSaveProvider provider(sha, drv, cfg);
  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  const SaveMetadata meta = wait_capture(provider, 1);
  REQUIRE(provider.begin_host_load(1, meta, 5).has_value());
  static_cast<void>(wait_host_load(provider, 1, meta));
  provider.release_snapshot(1);
  CHECK_FALSE(std::filesystem::exists(dir.path / "mf3_resync_9_1.sav"));
}

TEST_CASE("a failure line only carries the detail of its own transfer",
          "[bridge][save_provider][diag]") {
  TempDir dir("diag_stale");
  PortableSha256 sha;
  SaveBridgeChannel ch;
  LogSink sink;
  SaveProviderConfig cfg;
  cfg.save_dir = dir.path;
  cfg.process_id = 9;
  cfg.log = sink.fn();
  GameSaveProvider provider(sha, ch, cfg);

  // Transfer 1 fails with a Lua detail.
  REQUIRE(provider.begin_capture(1, 5, 5).has_value());
  CHECK(ch.handle_ipc("resync.hello") == "OK:1");
  CHECK(ch.handle_ipc("resync.poll:1") == "SAVE:1:mf3_resync_9_1");
  CHECK(ch.handle_ipc("resync.done:1:save:err:old_problem") == "OK");
  REQUIRE_FALSE(provider.poll_capture(1).has_value());
  provider.release_snapshot(1);

  // Transfer 2 fails without any Lua detail (the file never appears): no stale detail.
  REQUIRE(provider.begin_capture(2, 5, 5).has_value());
  CHECK(ch.handle_ipc("resync.poll:1") == "SAVE:2:mf3_resync_9_2");
  CHECK(ch.handle_ipc("resync.done:2:save:err") == "OK");
  REQUIRE_FALSE(provider.poll_capture(2).has_value());
  CHECK(sink.has_all({"poll_capture FAILED tid=2", "detail=lua_reported_failure"}));
  CHECK(ch.last_error_detail(2).empty());
  CHECK(ch.last_error_detail(99).empty());
  for (const auto& l : sink.lines) {
    if (l.find("tid=2") != std::string::npos) {
      CHECK(l.find("old_problem") == std::string::npos);
    }
  }
}
