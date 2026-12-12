// Save transfer in the lobby (D-128, docs/PROTOCOL.md §3.1): a lobby client asks for the save of
// LOBBY_STATE with LOBBY_SAVE_REQ, the host streams it as one zstd frame (LOBBY_SAVE_START,
// LOBBY_SAVE_CHUNK..., LOBBY_SAVE_END) and the client stores it through ILobbySaveSink after
// checking the size and the SHA-256. Everything runs on the in-memory transport with fakes for the
// save folder on both sides.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "mf3/core/modset/mod_sync_codec.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/sync/lobby_save.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "sha256_portable.hpp"

using namespace mf3::core;
using namespace mf3::net;

namespace {

Hash256 make_hash(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 13U + i);
  }
  return h;
}

// Partly compressible, deterministic bytes.
Bytes make_save(std::size_t size, std::uint32_t seed = 12345) {
  Bytes out(size);
  std::uint32_t x = seed;
  for (std::size_t i = 0; i < size; ++i) {
    if (i % 64 < 40) {
      x = x * 1664525U + 1013904223U;
      out[i] = static_cast<std::uint8_t>(x >> 24);
    } else {
      out[i] = static_cast<std::uint8_t>(i % 7);
    }
  }
  return out;
}

ModSyncManifest make_manifest() {
  ModSyncManifest m;
  m.mp_version = "0.1.0";
  m.mp_digest = make_hash(0x5A);
  m.mods = {SyncMod{.id = "mf3_bridge_1",
                    .kind = ModKind::MpSelf,
                    .revision = 1,
                    .total_size = 300,
                    .file_count = 2,
                    .content_hash = make_hash(1)}};
  return m;
}

class MemReader final : public ISaveReader {
 public:
  explicit MemReader(Bytes data) : data_(std::move(data)) {}
  Result<std::size_t> read(std::span<std::uint8_t> dst) override {
    const std::size_t take = std::min(dst.size(), data_.size() - pos_);
    std::copy_n(data_.begin() + static_cast<std::ptrdiff_t>(pos_), take, dst.begin());
    pos_ += take;
    return take;
  }

 private:
  Bytes data_;
  std::size_t pos_ = 0;
};

class FakeSource final : public ILobbySaveSource {
 public:
  // The save offered under `sha`; `served` is what a reader returns (the same bytes unless a test
  // simulates a file that changed after it was hashed).
  void offer(const Hash256& sha, Bytes served) { saves_[sha] = std::move(served); }
  int opened = 0;

  Result<LobbySaveSourceFile> open(const Hash256& sha) override {
    const auto it = saves_.find(sha);
    if (it == saves_.end()) {
      return fail(Errc::NotFound);
    }
    ++opened;
    return LobbySaveSourceFile{.reader = std::make_unique<MemReader>(it->second),
                               .uncompressed_bytes = it->second.size()};
  }

 private:
  std::map<Hash256, Bytes> saves_;
};

struct SinkRecord {
  Hash256 sha{};
  std::uint64_t announced = 0;
  Bytes data;
  bool committed = false;
  bool aborted = false;
};

class FakeFile final : public ILobbySaveFile {
 public:
  FakeFile(SinkRecord& rec, std::optional<std::size_t> fail_after)
      : rec_(rec), fail_after_(fail_after) {}
  Result<void> write(std::span<const std::uint8_t> data) override {
    if (fail_after_ && rec_.data.size() + data.size() > *fail_after_) {
      return fail(Errc::BadValue);
    }
    rec_.data.insert(rec_.data.end(), data.begin(), data.end());
    return {};
  }
  Result<void> commit() override {
    rec_.committed = true;
    return {};
  }
  void abort() noexcept override {
    rec_.aborted = true;
    rec_.data.clear();
  }

 private:
  SinkRecord& rec_;
  std::optional<std::size_t> fail_after_;
};

class FakeSink final : public ILobbySaveSink {
 public:
  std::vector<std::unique_ptr<SinkRecord>> files;
  std::optional<std::size_t> fail_write_after;
  bool refuse = false;

  Result<std::unique_ptr<ILobbySaveFile>> begin(const Hash256& sha, std::uint64_t bytes) override {
    if (refuse) {
      return fail(Errc::BadValue);
    }
    files.push_back(std::make_unique<SinkRecord>());
    files.back()->sha = sha;
    files.back()->announced = bytes;
    return std::unique_ptr<ILobbySaveFile>(
        std::make_unique<FakeFile>(*files.back(), fail_write_after));
  }
  [[nodiscard]] SinkRecord& last() const { return *files.back(); }
};

template <class Ev, class Events>
const Ev* find_event(const Events& events) {
  for (const auto& e : events) {
    if (const auto* p = std::get_if<Ev>(&e)) {
      return p;
    }
  }
  return nullptr;
}

struct Rig {
  mf3::test::PortableSha256 sha;
  Bytes save;
  Hash256 save_sha{};
  InMemoryNetwork net;
  FakeSource source;
  FakeSink sink;
  std::unique_ptr<LockstepHost> host;
  std::unique_ptr<LockstepClient> client;
  std::vector<HostEvent> host_events;
  std::vector<ClientEvent> client_events;

  explicit Rig(std::size_t save_bytes = 300 * 1024, bool with_source = true,
               TimeMs client_stall_ms = 30000) {
    save = make_save(save_bytes);
    save_sha = sha.compute(save);
    HostConfig hc;
    hc.game_build = 40444;
    hc.mf3_version = 0x00010000U;
    hc.hook_set_sha256 = make_hash(0xA1);
    hc.mod_set_sha256 = make_hash(0xB2);
    hc.save_sha256 = save_sha;
    hc.world_session_nonce = 1001;
    hc.resync_chunk_bytes = 16 * 1024;
    hc.resync_max_chunks_per_poll = 4;
    host = std::make_unique<LockstepHost>(std::move(hc), nullptr, &sha);
    REQUIRE(host->set_mod_manifest(make_manifest()).has_value());
    if (with_source) {
      source.offer(save_sha, save);
      host->set_lobby_save_source(&source);
    }

    ClientConfig cc;
    cc.game_build = 40444;
    cc.mf3_version = 0x00010000U;
    cc.hook_set_sha256 = make_hash(0xA1);
    cc.mod_set_sha256 = make_hash(0xDD);
    cc.player_name = "Bob";
    cc.client_caps = kCapModhubSync;
    cc.lobby_save_stall_timeout_ms = client_stall_ms;
    auto [c, h] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(host->accept_connection(std::move(h), net.now_ms()).has_value());
    client = std::make_unique<LockstepClient>(std::move(c), std::move(cc));
    client->set_lobby_save_sink(&sink, &sha);
    REQUIRE(client->start(net.now_ms()).has_value());
    REQUIRE(pump_until([&] { return client->lobby_state() != nullptr; }));
  }

  void pump(TimeMs step_ms = 10, bool poll_host = true) {
    net.advance_by(step_ms);
    if (poll_host) {
      host->poll(net.now_ms());
      for (auto& e : host->take_events()) {
        host_events.push_back(std::move(e));
      }
    }
    client->poll(net.now_ms());
    for (auto& e : client->take_events()) {
      client_events.push_back(std::move(e));
    }
  }

  template <class Pred>
  bool pump_until(Pred pred, int max_steps = 500) {
    for (int i = 0; i < max_steps; ++i) {
      if (pred()) {
        return true;
      }
      pump();
    }
    return pred();
  }

  [[nodiscard]] LobbySaveProgress::State state() const {
    return client->lobby_save_progress().state;
  }
  bool finished() const {
    return state() == LobbySaveProgress::State::Done || state() == LobbySaveProgress::State::Failed;
  }
};

}  // namespace

TEST_CASE("lobby save reaches the client intact", "[net][lobbysave]") {
  Rig rig;
  REQUIRE(rig.client->lobby_state()->save_sha256 == rig.save_sha);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  CHECK(rig.state() == LobbySaveProgress::State::Requested);
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));

  REQUIRE(rig.state() == LobbySaveProgress::State::Done);
  const auto& p = rig.client->lobby_save_progress();
  CHECK(p.received_bytes == rig.save.size());
  CHECK(p.total_bytes == rig.save.size());
  CHECK(p.save_sha256 == rig.save_sha);
  REQUIRE(rig.sink.files.size() == 1);
  CHECK(rig.sink.last().committed);
  CHECK_FALSE(rig.sink.last().aborted);
  CHECK(rig.sink.last().data == rig.save);
  CHECK(rig.sink.last().announced == rig.save.size());

  const auto* rx = find_event<ClientLobbySaveReceived>(rig.client_events);
  REQUIRE(rx != nullptr);
  CHECK(rx->uncompressed_bytes == rig.save.size());
  CHECK(rx->save_sha256 == rig.save_sha);
  REQUIRE(rig.pump_until([&] { return find_event<HostLobbySaveSent>(rig.host_events); }));
  const auto* sent = find_event<HostLobbySaveSent>(rig.host_events);
  CHECK(sent->transfer_id == rx->transfer_id);
  CHECK(sent->uncompressed_bytes == rig.save.size());
  CHECK(sent->compressed_bytes > 0);
  CHECK(rig.host->lobby_save_transfer_count() == 0);
  CHECK(rig.client->state() == ClientState::Lobby);
}

TEST_CASE("an empty lobby save is transferred too", "[net][lobbysave]") {
  Rig rig(0);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Done);
  CHECK(rig.sink.last().committed);
  CHECK(rig.sink.last().data.empty());
}

TEST_CASE("a host without a save source refuses with Unavailable", "[net][lobbysave]") {
  Rig rig(1024, false);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Failed);
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::Unavailable);
  const auto* failed = find_event<ClientLobbySaveFailed>(rig.client_events);
  REQUIRE(failed != nullptr);
  CHECK(failed->by_host);
  CHECK(failed->error == LobbySaveError::Unavailable);
  const auto* host_failed = find_event<HostLobbySaveFailed>(rig.host_events);
  REQUIRE(host_failed != nullptr);
  CHECK_FALSE(host_failed->by_client);
  CHECK(rig.sink.files.empty());
  CHECK(rig.client->state() == ClientState::Lobby);
}

TEST_CASE("request_lobby_save checks its preconditions", "[net][lobbysave]") {
  Rig rig(1024);
  rig.client->set_lobby_save_sink(nullptr, nullptr);
  CHECK(rig.client->request_lobby_save(rig.net.now_ms()).error() == Errc::BadValue);
  rig.client->set_lobby_save_sink(&rig.sink, &rig.sha);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  // A second request while one runs.
  CHECK(rig.client->request_lobby_save(rig.net.now_ms()).error() == Errc::OutOfOrder);
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  // After a result, a new request replaces it.
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  CHECK(rig.state() == LobbySaveProgress::State::Done);
  CHECK(rig.sink.files.size() == 2);
}

TEST_CASE("a file that changed after hashing is never delivered", "[net][lobbysave]") {
  Rig rig(200 * 1024);
  Bytes changed = rig.save;
  changed[1000] ^= 0xFF;
  rig.source.offer(rig.save_sha, changed);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Failed);
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::HashMismatch);
  REQUIRE_FALSE(rig.sink.files.empty());
  CHECK_FALSE(rig.sink.last().committed);
  CHECK(rig.sink.last().aborted);
  CHECK(find_event<ClientLobbySaveReceived>(rig.client_events) == nullptr);
}

TEST_CASE("the client cancels a running transfer and can ask again", "[net][lobbysave]") {
  Rig rig(400 * 1024);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.client->lobby_save_progress().received_bytes > 0; }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Receiving);
  rig.client->cancel_lobby_save(rig.net.now_ms());
  for (auto& e : rig.client->take_events()) {
    rig.client_events.push_back(std::move(e));
  }
  CHECK(rig.state() == LobbySaveProgress::State::Failed);
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::Cancelled);
  CHECK(rig.sink.last().aborted);
  const auto* failed = find_event<ClientLobbySaveFailed>(rig.client_events);
  REQUIRE(failed != nullptr);
  CHECK_FALSE(failed->by_host);

  REQUIRE(rig.pump_until([&] { return find_event<HostLobbySaveFailed>(rig.host_events); }));
  const auto* host_failed = find_event<HostLobbySaveFailed>(rig.host_events);
  CHECK(host_failed->by_client);
  CHECK(host_failed->error == LobbySaveError::Cancelled);
  CHECK(rig.host->lobby_save_transfer_count() == 0);

  // Chunks still in flight are ignored; a new request succeeds.
  rig.client_events.clear();
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  CHECK(rig.state() == LobbySaveProgress::State::Done);
  CHECK(rig.sink.last().data == rig.save);
  CHECK(rig.client->state() == ClientState::Lobby);
}

TEST_CASE("a client that cannot store the save reports WriteFailed", "[net][lobbysave]") {
  Rig rig(300 * 1024);
  rig.sink.fail_write_after = 50 * 1024;
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Failed);
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::WriteFailed);
  CHECK(rig.sink.last().aborted);
  REQUIRE(rig.pump_until([&] { return find_event<HostLobbySaveFailed>(rig.host_events); }));
  const auto* host_failed = find_event<HostLobbySaveFailed>(rig.host_events);
  CHECK(host_failed->by_client);
  CHECK(host_failed->error == LobbySaveError::WriteFailed);
  CHECK(rig.client->state() == ClientState::Lobby);
}

TEST_CASE("a sink that refuses the save fails the transfer", "[net][lobbysave]") {
  Rig rig(4096);
  rig.sink.refuse = true;
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::WriteFailed);
  CHECK(rig.sink.files.empty());
  // The host may have sent the whole (small) save already; the abort is then stale for it.
  rig.pump_until([&] { return rig.host->lobby_save_transfer_count() == 0; });
  CHECK(rig.host->lobby_save_transfer_count() == 0);
}

TEST_CASE("a save over the client's size limit is refused", "[net][lobbysave]") {
  Rig rig(64 * 1024);
  // Reconfigure is not possible after construction, so use a client whose limit is below the
  // save: build a second rig client by hand.
  InMemoryNetwork& net = rig.net;
  ClientConfig cc;
  cc.game_build = 40444;
  cc.mf3_version = 0x00010000U;
  cc.hook_set_sha256 = make_hash(0xA1);
  cc.mod_set_sha256 = make_hash(0xDD);
  cc.player_name = "Cid";
  cc.client_caps = kCapModhubSync;
  cc.max_resync_save_bytes = 1024;
  auto [c, h] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
  REQUIRE(rig.host->accept_connection(std::move(h), net.now_ms()).has_value());
  rig.client = std::make_unique<LockstepClient>(std::move(c), std::move(cc));
  rig.client->set_lobby_save_sink(&rig.sink, &rig.sha);
  REQUIRE(rig.client->start(net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.client->lobby_state() != nullptr; }));
  rig.client_events.clear();
  REQUIRE(rig.client->request_lobby_save(net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::TooLarge);
  CHECK(rig.sink.files.empty());
}

TEST_CASE("lobby_start cancels a running transfer", "[net][lobbysave]") {
  Rig rig(600 * 1024);
  ModSyncStatus ready;
  ready.state = SyncState::Ready;
  REQUIRE(rig.client->send_mod_status(ready).has_value());
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.client->lobby_save_progress().received_bytes > 0; }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Receiving);
  REQUIRE(rig.host->lobby_start(rig.net.now_ms()).has_value());
  const auto* host_failed = find_event<HostLobbySaveFailed>(rig.host->take_events());
  (void)host_failed;
  CHECK(rig.host->lobby_save_transfer_count() == 0);
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  CHECK(rig.state() == LobbySaveProgress::State::Failed);
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::Cancelled);
  CHECK(rig.sink.last().aborted);
  CHECK_FALSE(rig.sink.last().committed);
  CHECK(rig.client->state() != ClientState::Lobby);
  CHECK(rig.client->state() != ClientState::Disconnected);
}

TEST_CASE("the client gives up when the host stops sending", "[net][lobbysave]") {
  Rig rig(4096, true, 2000);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  // The host is never polled: no LOBBY_SAVE_START arrives.
  for (int i = 0; i < 400 && !rig.finished(); ++i) {
    rig.pump(50, false);
  }
  REQUIRE(rig.state() == LobbySaveProgress::State::Failed);
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::Timeout);
}

TEST_CASE("the host selects another save in the open lobby", "[net][lobbysave][lobbychange]") {
  Rig rig;
  ModSyncStatus ready;
  ready.state = SyncState::Ready;
  REQUIRE(rig.client->send_mod_status(ready).has_value());
  REQUIRE(rig.client->send_lobby_ready(true).has_value());
  REQUIRE(
      rig.pump_until([&] { return rig.host->lobby_ready_mark(1) == std::optional<bool>{true}; }));
  REQUIRE(rig.host->lobby_ready());
  rig.client_events.clear();

  const Bytes other = make_save(120 * 1024, 777);
  const Hash256 other_sha = rig.sha.compute(other);
  rig.source.offer(other_sha, other);
  ModSyncManifest manifest = make_manifest();
  manifest.mods.front().revision = 2;
  REQUIRE(rig.host->set_lobby_save(other_sha, manifest, rig.net.now_ms()).has_value());
  CHECK(rig.host->lobby_ready_mark(1) == std::optional<bool>{false});
  CHECK(rig.host->lobby_status(1)->state == SyncState::Checking);
  CHECK_FALSE(rig.host->lobby_ready());

  REQUIRE(rig.pump_until([&] {
    return rig.client->lobby_state() != nullptr &&
           rig.client->lobby_state()->save_sha256 == other_sha;
  }));
  const auto* replaced = find_event<ClientModManifest>(rig.client_events);
  REQUIRE(replaced != nullptr);
  CHECK(replaced->replaced);
  CHECK(replaced->manifest.mods.front().revision == 2);
  REQUIRE(rig.client->mod_manifest() != nullptr);
  CHECK(rig.client->mod_manifest()->mods.front().revision == 2);
  CHECK(rig.client->expected_save_sha256() == other_sha);
  CHECK(rig.client->state() == ClientState::Lobby);
  REQUIRE(rig.client->lobby_state()->players.size() == 2);
  CHECK_FALSE(rig.client->lobby_state()->players[1].ready);

  // The new save is the one the lobby transfers.
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.finished(); }, 2000));
  CHECK(rig.state() == LobbySaveProgress::State::Done);
  CHECK(rig.sink.last().sha == other_sha);
  CHECK(rig.sink.last().data == other);
}

TEST_CASE("a save change cancels a running transfer", "[net][lobbysave][lobbychange]") {
  Rig rig(600 * 1024);
  REQUIRE(rig.client->request_lobby_save(rig.net.now_ms()).has_value());
  REQUIRE(rig.pump_until([&] { return rig.client->lobby_save_progress().received_bytes > 0; }));
  REQUIRE(rig.state() == LobbySaveProgress::State::Receiving);
  REQUIRE(rig.host->set_lobby_save(make_hash(0x42), make_manifest(), rig.net.now_ms()).has_value());
  CHECK(rig.host->lobby_save_transfer_count() == 0);
  REQUIRE(rig.pump_until([&] { return rig.finished(); }));
  CHECK(rig.client->lobby_save_progress().error == LobbySaveError::Cancelled);
  CHECK(rig.sink.last().aborted);
  CHECK(rig.client->state() == ClientState::Lobby);
}

TEST_CASE("set_lobby_save checks its preconditions", "[net][lobbysave][lobbychange]") {
  Rig rig;
  const Hash256 before = rig.client->lobby_state()->save_sha256;
  CHECK(rig.host->set_lobby_save(Hash256{}, make_manifest(), rig.net.now_ms()).error() ==
        Errc::BadValue);
  ModSyncManifest bad = make_manifest();
  bad.mods.push_back(bad.mods.front());  // duplicate id: not canonical
  CHECK_FALSE(rig.host->set_lobby_save(make_hash(0x43), bad, rig.net.now_ms()).has_value());
  rig.pump_until([] { return false; }, 20);
  CHECK(rig.client->lobby_state()->save_sha256 == before);
  CHECK(rig.client->state() == ClientState::Lobby);

  ModSyncStatus ready;
  ready.state = SyncState::Ready;
  REQUIRE(rig.client->send_mod_status(ready).has_value());
  REQUIRE(rig.pump_until([&] { return rig.host->lobby_ready(); }));
  REQUIRE(rig.host->lobby_start(rig.net.now_ms()).has_value());
  CHECK(rig.host->set_lobby_save(make_hash(0x44), make_manifest(), rig.net.now_ms()).error() ==
        Errc::OutOfOrder);

  HostConfig hc;
  hc.game_build = 40444;
  hc.mf3_version = 0x00010000U;
  hc.save_sha256 = make_hash(0x45);
  hc.world_session_nonce = 7;
  LockstepHost plain(std::move(hc));
  CHECK(plain.set_lobby_save(make_hash(0x46), make_manifest(), 0).error() == Errc::OutOfOrder);
}
