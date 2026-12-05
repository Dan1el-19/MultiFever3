// SaveChannelAutosaveWriter on a fake save driver, the GameSave flag reader, and the encoder's
// handling of type 13 (docs/AUTOSAVE_DESIGN.md P1).

#include <catch2/catch_test_macros.hpp>
#include <map>
#include <string>

#include "fake_add.hpp"
#include "mf3/bridge/autosave_writer.hpp"
#include "mf3/bridge/sync_ports.hpp"
#include "mf3/core/sync/save_provider.hpp"

using namespace mf3::bridge;
using namespace mf3::bridge::test;
using mf3::core::Errc;
using mf3::sync::SaveProgress;

namespace {

struct FakeDriver final : IGameSaveDriver {
  std::vector<SaveRequest> started;
  std::vector<std::uint64_t> cancelled;
  std::map<std::uint64_t, GameOpState> state;
  bool refuse = false;

  mf3::core::Result<void> start_save(const SaveRequest& req) override {
    if (refuse) return mf3::core::fail(Errc::OutOfOrder);  // a resync is using the channel
    started.push_back(req);
    state[req.transfer_id] = GameOpState::Pending;
    return {};
  }
  mf3::core::Result<GameOpState> poll_save(std::uint64_t id) override {
    const auto it = state.find(id);
    if (it == state.end()) return mf3::core::fail(Errc::NotFound);
    return it->second;
  }
  void cancel_save(std::uint64_t id) noexcept override { cancelled.push_back(id); }
  mf3::core::Result<void> start_load(const LoadRequest&) override {
    return mf3::core::fail(Errc::BadValue);
  }
  mf3::core::Result<GameOpState> poll_load(std::uint64_t) override {
    return mf3::core::fail(Errc::NotFound);
  }
  void cancel_load(std::uint64_t) noexcept override {}
};

struct Rig {
  FakeDriver driver;
  FakeOriginal original;
  DeferredStore store{original, real_read, real_write};
  bool idle = true;
  SaveChannelAutosaveWriter writer{driver, store, [this] { return idle; }};

  // A deferred GameSave of the game, as the encoder leaves it.
  std::uint64_t defer(FakeCall& call) {
    const auto token = store.take(call.call());
    REQUIRE(token.has_value());
    return *token;
  }
};

mf3::sync::AutosaveJob job(std::uint8_t slot, std::uint64_t token) {
  return mf3::sync::AutosaveJob{.what = {.slot = slot, .is_auto = true, .save_seq = 4},
                                .tick = 12,
                                .local = true,
                                .local_token = token};
}

}  // namespace

TEST_CASE("the autosave stems are valid save stems", "[autosave][writer]") {
  CHECK(autosave_stem(1) == "mf3_autosave_1");
  CHECK(autosave_stem(2) == "mf3_autosave_2");
  CHECK(mf3::core::is_valid_save_stem(autosave_stem(1)));
}

TEST_CASE("the writer saves through the driver and drops the game's own command",
          "[autosave][writer]") {
  Rig rig;
  FakeCall call(13, 0);
  const std::uint64_t token = rig.defer(call);
  REQUIRE(rig.store.pending() == 1);

  REQUIRE(rig.writer.begin(job(2, token)).has_value());
  CHECK(rig.store.pending() == 0);
  CHECK(rig.original.calls.empty());  // discarded, not released
  REQUIRE(rig.driver.started.size() == 1);
  CHECK(rig.driver.started[0].save_name == "mf3_autosave_2");
  CHECK((rig.driver.started[0].transfer_id & SaveChannelAutosaveWriter::kTransferIdBit) != 0);

  CHECK(rig.writer.poll() == SaveProgress::Running);
  rig.driver.state[rig.driver.started[0].transfer_id] = GameOpState::Succeeded;
  CHECK(rig.writer.poll() == SaveProgress::Done);
  CHECK(rig.writer.poll() == SaveProgress::Failed);  // nothing is running any more
}

TEST_CASE("a failing or vanished save is Failed", "[autosave][writer]") {
  Rig rig;
  REQUIRE(rig.writer.begin(job(1, 0)).has_value());
  rig.driver.state[rig.driver.started[0].transfer_id] = GameOpState::Failed;
  CHECK(rig.writer.poll() == SaveProgress::Failed);

  REQUIRE(rig.writer.begin(job(1, 0)).has_value());
  rig.driver.state.clear();  // the channel forgot it
  CHECK(rig.writer.poll() == SaveProgress::Failed);
}

TEST_CASE("a busy channel fails begin() and still consumes the token", "[autosave][writer]") {
  Rig rig;
  FakeCall call(13, 0);
  const std::uint64_t token = rig.defer(call);
  rig.driver.refuse = true;
  const auto r = rig.writer.begin(job(1, token));
  REQUIRE_FALSE(r.has_value());
  CHECK(r.error() == Errc::OutOfOrder);
  CHECK(rig.store.pending() == 0);
}

TEST_CASE("cancel and abandon", "[autosave][writer]") {
  Rig rig;
  REQUIRE(rig.writer.begin(job(1, 0)).has_value());
  const std::uint64_t id = rig.driver.started[0].transfer_id;
  rig.writer.cancel();
  CHECK(rig.driver.cancelled == std::vector<std::uint64_t>{id});
  rig.writer.cancel();  // nothing running: no second cancel
  CHECK(rig.driver.cancelled.size() == 1);

  // A new save supersedes one that was left running; transfer ids do not repeat.
  REQUIRE(rig.writer.begin(job(1, 0)).has_value());
  REQUIRE(rig.writer.begin(job(2, 0)).has_value());
  CHECK(rig.driver.started[1].transfer_id != rig.driver.started[2].transfer_id);
  CHECK(rig.driver.cancelled.size() == 2);

  FakeCall call(13, 0);
  const std::uint64_t token = rig.defer(call);
  rig.writer.abandon(token);
  CHECK(rig.store.pending() == 0);
  rig.writer.abandon(0);  // no-op
}

TEST_CASE("replay_idle follows the callback, and is true without one", "[autosave][writer]") {
  Rig rig;
  CHECK(rig.writer.replay_idle());
  rig.idle = false;
  CHECK_FALSE(rig.writer.replay_idle());
  SaveChannelAutosaveWriter bare(rig.driver, rig.store);
  CHECK(bare.replay_idle());
}

TEST_CASE("GameSave flags are read from the command data", "[autosave][capture]") {
  FakeCall call(13, 0);
  const auto flags = [&] { return read_game_save_flags(addr(call.command.data()), real_read); };

  CHECK(flags().has_value());
  CHECK_FALSE(flags()->autosave);
  CHECK_FALSE(flags()->mapsave);

  call.data[kGameSaveIsAutosaveOffset] = std::byte{1};
  CHECK(flags()->autosave);
  call.data[kGameSaveIsMapsaveOffset] = std::byte{1};
  CHECK(flags()->mapsave);

  call.data[kGameSaveIsAutosaveOffset] = std::byte{2};  // not a bool: the layout is not ours
  CHECK_FALSE(flags().has_value());

  // Unreadable: no data pointer.
  std::fill(call.command.begin(), call.command.begin() + 8, std::byte{0});
  CHECK_FALSE(flags().has_value());
}

TEST_CASE("the encoder defers a GameSave and hands it back as EncodedSave", "[autosave][encoder]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  NativeCommandEncoder encoder(store, real_read, EncoderMode::Strict);
  FakeCall call(13, 0);
  const auto encoded = encoder.encode(call.call(), kGameSaveType);
  REQUIRE(encoded.has_value());
  const auto* save = std::get_if<mf3::sync::EncodedSave>(&*encoded);
  REQUIRE(save != nullptr);
  CHECK(save->local_token != 0);
  CHECK(store.pending() == 1);
}
