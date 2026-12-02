// End-to-end resync v1 tests over InMemoryNetwork and loopback TCP:
// - PortableSha256 NIST vector verification
// - 2-peer and 3-peer desync -> full-save resync (1 KB & 50 MiB) -> resume & matching STATE_SUM
// - Non-blocking heartbeats flowing concurrently during 50 MiB chunked zstd transfer
// - SHA-256 mismatch detection (client-side and host-side) -> DisconnectReason::ResyncHashMismatch
// - Stall and load timeouts -> DisconnectReason::ResyncTimeout
// - Size limit enforcement (ResyncTooLarge) and stale pre-resync frame handling
// - 50 MiB full-save resync over real loopback TCP with wall-clock timing output

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/memory_transport.hpp"
#include "mf3/net/session.hpp"
#include "mf3/net/tcp_transport.hpp"
#include "sha256_portable.hpp"

using namespace mf3::core;
using namespace mf3::net;
using namespace mf3::test;

namespace {

Hash256 make_hash(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 13U + i);
  }
  return h;
}

Hash256 hex_to_hash(std::string_view hex) {
  Hash256 out{};
  REQUIRE(hex.size() == 64);
  const auto nibble = [](char c) -> std::uint8_t {
    if (c >= '0' && c <= '9') {
      return static_cast<std::uint8_t>(c - '0');
    }
    if (c >= 'a' && c <= 'f') {
      return static_cast<std::uint8_t>(c - 'a' + 10);
    }
    return static_cast<std::uint8_t>(c - 'A' + 10);
  };
  for (std::size_t i = 0; i < 32; ++i) {
    out[i] = static_cast<std::uint8_t>((nibble(hex[2 * i]) << 4U) | nibble(hex[2 * i + 1]));
  }
  return out;
}

void write_u64_le(std::uint8_t* dst, std::uint64_t v) noexcept {
  for (std::size_t i = 0; i < 8; ++i) {
    dst[i] = static_cast<std::uint8_t>(v >> (8U * i));
  }
}

std::uint64_t read_u64_le(const std::uint8_t* src) noexcept {
  std::uint64_t v = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    v |= static_cast<std::uint64_t>(src[i]) << (8U * i);
  }
  return v;
}

struct FakeWorld {
  std::uint64_t sim_steps = 0;
  std::uint64_t pause_ticks = 0;
  std::uint64_t balance = 100000;
  std::uint64_t entity_count = 10;
  std::uint64_t cmd_digest = 14695981039346656037ULL;

  void apply_bundle(const TickBundle& bundle) {
    for (const BundleCmd& bc : bundle.cmds) {
      if (!bc.cmd_data.empty()) {
        if (bc.cmd_data[0] == 1) {
          balance -= 500;
          ++entity_count;
        } else if (bc.cmd_data[0] == 2 && entity_count > 0) {
          balance += 100;
          --entity_count;
        }
      }
      for (const std::uint8_t b : bc.cmd_data) {
        cmd_digest ^= b;
        cmd_digest *= 1099511628211ULL;
      }
    }

    if (bundle.paused || bundle.sim_speed == 0) {
      ++pause_ticks;
    } else {
      sim_steps += bundle.sim_speed;
      balance += static_cast<std::uint64_t>(bundle.sim_speed) * 10;
    }
  }

  [[nodiscard]] std::vector<SumEntry> state_sums() const {
    return {
        {.sum_id = 1, .value = sim_steps},
        {.sum_id = 2, .value = balance},
        {.sum_id = 3, .value = entity_count},
        {.sum_id = 4, .value = cmd_digest},
    };
  }

  friend bool operator==(const FakeWorld&, const FakeWorld&) = default;
};

constexpr std::size_t kFakeSaveHeaderBytes = 48;
constexpr std::uint64_t kFakeSaveMagic = 0x315653464D210001ULL;

Bytes serialize_fake_world(const FakeWorld& w, std::size_t total_size) {
  const std::size_t actual_size = std::max(total_size, kFakeSaveHeaderBytes);
  Bytes out(actual_size);
  write_u64_le(out.data() + 0, kFakeSaveMagic);
  write_u64_le(out.data() + 8, w.sim_steps);
  write_u64_le(out.data() + 16, w.pause_ticks);
  write_u64_le(out.data() + 24, w.balance);
  write_u64_le(out.data() + 32, w.entity_count);
  write_u64_le(out.data() + 40, w.cmd_digest);

  // Semi-compressible procedural fill (~2:1 zstd ratio) for realistic 50 MiB transfers.
  std::uint32_t rng =
      static_cast<std::uint32_t>(w.sim_steps ^ w.balance ^ w.entity_count ^ w.cmd_digest) | 1U;
  for (std::size_t pos = kFakeSaveHeaderBytes; pos < actual_size; ++pos) {
    if ((pos & 63U) < 32U) {
      out[pos] = static_cast<std::uint8_t>((pos >> 2U) & 0x1FU);
    } else {
      rng ^= rng << 13;
      rng ^= rng >> 17;
      rng ^= rng << 5;
      out[pos] = static_cast<std::uint8_t>(rng & 0xFFU);
    }
  }
  return out;
}

bool deserialize_fake_world(std::span<const std::uint8_t> header, FakeWorld& out) {
  if (header.size() < kFakeSaveHeaderBytes || read_u64_le(header.data()) != kFakeSaveMagic) {
    return false;
  }
  out.sim_steps = read_u64_le(header.data() + 8);
  out.pause_ticks = read_u64_le(header.data() + 16);
  out.balance = read_u64_le(header.data() + 24);
  out.entity_count = read_u64_le(header.data() + 32);
  out.cmd_digest = read_u64_le(header.data() + 40);
  return true;
}

class MemorySaveReader final : public ISaveReader {
 public:
  explicit MemorySaveReader(std::shared_ptr<const Bytes> data) : data_(std::move(data)) {}

  Result<std::size_t> read(std::span<std::uint8_t> dst) override {
    if (pos_ >= data_->size()) {
      return std::size_t{0};
    }
    const std::size_t take = std::min(dst.size(), data_->size() - pos_);
    std::copy_n(data_->data() + pos_, take, dst.data());
    pos_ += take;
    return take;
  }

 private:
  std::shared_ptr<const Bytes> data_;
  std::size_t pos_ = 0;
};

class FakeSaveProvider;

class FakeSaveWriter final : public ISaveWriter {
 public:
  FakeSaveWriter(FakeWorld& target_world, PortableSha256& sha, int async_load_polls,
                 bool stall_load, bool corrupt_loaded_hash, bool fail_load,
                 std::size_t& aborted_counter, std::size_t& loaded_counter)
      : target_world_(target_world),
        sha_(sha),
        remaining_load_polls_(async_load_polls),
        stall_load_(stall_load),
        corrupt_loaded_hash_(corrupt_loaded_hash),
        fail_load_(fail_load),
        aborted_counter_(aborted_counter),
        loaded_counter_(loaded_counter) {}

  Result<void> write(std::span<const std::uint8_t> data) override {
    if (aborted_) {
      return fail(Errc::OutOfOrder);
    }
    if (header_.size() < kFakeSaveHeaderBytes) {
      const std::size_t need = std::min(data.size(), kFakeSaveHeaderBytes - header_.size());
      header_.insert(header_.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(need));
    }
    bytes_written_ += data.size();
    return {};
  }

  Result<void> begin_load(const SaveMetadata& meta, WorldNonce) override {
    if (aborted_ || bytes_written_ != meta.uncompressed_bytes) {
      return fail(Errc::BadValue);
    }
    expected_meta_ = meta;
    load_started_ = true;
    return {};
  }

  Result<std::optional<Hash256>> poll_load() override {
    if (!load_started_ || aborted_) {
      return fail(Errc::OutOfOrder);
    }
    if (stall_load_) {
      return std::optional<Hash256>(std::nullopt);
    }
    if (remaining_load_polls_ > 0) {
      --remaining_load_polls_;
      return std::optional<Hash256>(std::nullopt);
    }
    if (fail_load_) {
      return fail(Errc::BadValue);
    }
    FakeWorld loaded;
    if (!deserialize_fake_world(header_, loaded)) {
      return fail(Errc::BadValue);
    }
    target_world_ = loaded;
    ++loaded_counter_;
    Hash256 h = expected_meta_.save_sha256;
    if (corrupt_loaded_hash_) {
      h[0] ^= 0xFFU;
    }
    (void)sha_;
    return std::optional<Hash256>(h);
  }

  void abort() noexcept override {
    if (!aborted_) {
      aborted_ = true;
      ++aborted_counter_;
    }
    header_.clear();
  }

 private:
  FakeWorld& target_world_;
  PortableSha256& sha_;
  int remaining_load_polls_ = 0;
  bool stall_load_ = false;
  bool corrupt_loaded_hash_ = false;
  bool fail_load_ = false;
  std::size_t& aborted_counter_;
  std::size_t& loaded_counter_;
  Bytes header_;
  std::uint64_t bytes_written_ = 0;
  SaveMetadata expected_meta_{};
  bool load_started_ = false;
  bool aborted_ = false;
};

class FakeSaveProvider final : public ISaveProvider {
 public:
  struct Options {
    std::size_t save_size_bytes = 1024;
    int async_capture_polls = 0;
    int async_load_polls = 0;
    bool stall_load = false;
    bool corrupt_host_declared_hash = false;
    bool corrupt_client_loaded_hash = false;
    bool fail_capture = false;
    bool fail_load = false;
  };

  explicit FakeSaveProvider(FakeWorld& world) : world_(world) {}
  FakeSaveProvider(FakeWorld& world, const Options& opts) : world_(world), opts_(opts) {}

  Result<void> begin_capture(std::uint64_t transfer_id, Tick suggested_tick, WorldNonce) override {
    if (opts_.fail_capture) {
      return fail(Errc::BadValue);
    }
    ++capture_count;
    Snapshot snap;
    snap.remaining_polls = opts_.async_capture_polls;
    snap.bytes = std::make_shared<Bytes>(serialize_fake_world(world_, opts_.save_size_bytes));
    snap.meta.start_tick = suggested_tick;
    snap.meta.uncompressed_bytes = snap.bytes->size();
    snap.meta.save_sha256 = sha.compute(*snap.bytes);
    if (opts_.corrupt_host_declared_hash) {
      snap.meta.save_sha256[0] ^= 0xAAU;
    }
    snapshots_[transfer_id] = std::move(snap);
    return {};
  }

  Result<std::optional<SaveMetadata>> poll_capture(std::uint64_t transfer_id) override {
    const auto it = snapshots_.find(transfer_id);
    if (it == snapshots_.end()) {
      return fail(Errc::NotFound);
    }
    if (it->second.remaining_polls > 0) {
      --it->second.remaining_polls;
      return std::optional<SaveMetadata>(std::nullopt);
    }
    return std::optional<SaveMetadata>(it->second.meta);
  }

  Result<std::unique_ptr<ISaveReader>> open_reader(std::uint64_t transfer_id) override {
    const auto it = snapshots_.find(transfer_id);
    if (it == snapshots_.end()) {
      return fail(Errc::NotFound);
    }
    return std::unique_ptr<ISaveReader>(std::make_unique<MemorySaveReader>(it->second.bytes));
  }

  void release_snapshot(std::uint64_t transfer_id) noexcept override {
    if (snapshots_.erase(transfer_id) > 0) {
      ++release_count;
    }
  }

  Result<std::unique_ptr<ISaveWriter>> begin_receive(std::uint64_t, const SaveMetadata&,
                                                     WorldNonce) override {
    return std::unique_ptr<ISaveWriter>(std::make_unique<FakeSaveWriter>(
        world_, sha, opts_.async_load_polls, opts_.stall_load, opts_.corrupt_client_loaded_hash,
        opts_.fail_load, aborted_count, loaded_count));
  }

  PortableSha256 sha;
  std::size_t capture_count = 0;
  std::size_t release_count = 0;
  std::size_t aborted_count = 0;
  std::size_t loaded_count = 0;

 private:
  struct Snapshot {
    int remaining_polls = 0;
    std::shared_ptr<const Bytes> bytes;
    SaveMetadata meta;
  };

  FakeWorld& world_;
  Options opts_;
  std::map<std::uint64_t, Snapshot> snapshots_;
};

HostConfig make_host_config() {
  HostConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.world_session_nonce = 1001;
  cfg.lua_seed = 0x4D463321ULL;
  cfg.start_tick = 0;
  cfg.input_delay_ticks = 2;
  cfg.max_lead_ticks = 6;
  cfg.state_sum_interval_ticks = 5;
  cfg.tick_rate_hz = 5;
  return cfg;
}

ClientConfig make_client_config(std::string name) {
  ClientConfig cfg;
  cfg.game_build = 40444;
  cfg.mf3_version = 0x00010000U;
  cfg.hook_set_sha256 = make_hash(0xA1);
  cfg.mod_set_sha256 = make_hash(0xB2);
  cfg.save_sha256 = make_hash(0xC3);
  cfg.player_name = std::move(name);
  return cfg;
}

OpaqueCommand make_build_cmd(std::uint8_t variant) {
  return OpaqueCommand{
      .cmd_kind = CmdKind::NativeCmd,
      .payload = {1, variant, 0x10, 0x20},
      .bbox = std::nullopt,
  };
}

void pump_mem(InMemoryNetwork& net, LockstepHost& host, std::vector<LockstepClient*>& clients,
              TimeMs step_ms = 10) {
  net.advance_by(step_ms);
  host.poll(net.now_ms());
  for (LockstepClient* c : clients) {
    c->poll(net.now_ms());
  }
}

void handshake_mem(InMemoryNetwork& net, LockstepHost& host, std::vector<LockstepClient*>& clients,
                   const Hash256& save_hash) {
  for (int i = 0; i < 20; ++i) {
    bool all_loading = true;
    for (LockstepClient* c : clients) {
      if (c->state() != ClientState::LoadingSave) {
        all_loading = false;
      }
    }
    if (all_loading) {
      break;
    }
    pump_mem(net, host, clients, 5);
  }
  for (LockstepClient* c : clients) {
    REQUIRE(c->state() == ClientState::LoadingSave);
    REQUIRE(c->notify_save_loaded(save_hash, true).has_value());
  }
  for (int i = 0; i < 20; ++i) {
    bool all_running = true;
    for (LockstepClient* c : clients) {
      if (c->state() != ClientState::Running) {
        all_running = false;
      }
    }
    if (all_running) {
      break;
    }
    pump_mem(net, host, clients, 5);
  }
  for (LockstepClient* c : clients) {
    REQUIRE(c->state() == ClientState::Running);
  }
}

void step_lockstep_mem(InMemoryNetwork& net, LockstepHost& host, FakeWorld& host_world,
                       std::vector<LockstepClient*>& clients,
                       std::vector<FakeWorld*>& client_worlds, std::uint32_t sum_interval,
                       Tick ticks_to_run,
                       std::optional<std::size_t> drift_client_index = std::nullopt,
                       std::optional<Tick> drift_tick = std::nullopt) {
  for (Tick i = 0; i < ticks_to_run; ++i) {
    if (host.can_advance_tick()) {
      const auto b = host.advance_tick();
      REQUIRE(b.has_value());
      host_world.apply_bundle(*b);
      if (is_sum_tick(b->target_tick, sum_interval)) {
        REQUIRE(host.record_local_state_sum(b->target_tick, host_world.state_sums()).has_value());
      }
    }
    pump_mem(net, host, clients, 10);
    for (std::size_t c_idx = 0; c_idx < clients.size(); ++c_idx) {
      LockstepClient* c = clients[c_idx];
      FakeWorld* cw = client_worlds[c_idx];
      while (c->can_execute_next_tick()) {
        const auto cb = c->consume_next_tick();
        REQUIRE(cb.has_value());
        cw->apply_bundle(*cb);
        if (drift_client_index.has_value() && *drift_client_index == c_idx &&
            drift_tick.has_value() && cb->target_tick == *drift_tick) {
          cw->balance -= 77;  // inject deterministic desync
        }
        if (is_sum_tick(cb->target_tick, c->state_sum_interval_ticks())) {
          REQUIRE(c->submit_state_sum(cb->target_tick, cw->state_sums()).has_value());
        }
      }
    }
    pump_mem(net, host, clients, 10);
  }
}

}  // namespace

TEST_CASE("PortableSha256 matches NIST test vectors in one-shot and streaming modes",
          "[net][resync][sha256]") {
  PortableSha256 sha;

  const auto check_vec = [&](std::span<const std::uint8_t> msg, std::string_view expected_hex) {
    const Hash256 expected = hex_to_hash(expected_hex);
    REQUIRE(sha.compute(msg) == expected);

    for (const std::size_t chunk_sz : {std::size_t{1}, std::size_t{7}, std::size_t{64}}) {
      auto stream = sha.create_stream();
      REQUIRE(stream != nullptr);
      for (std::size_t pos = 0; pos < msg.size(); pos += chunk_sz) {
        const std::size_t take = std::min(chunk_sz, msg.size() - pos);
        stream->update(msg.subspan(pos, take));
      }
      REQUIRE(stream->finalize() == expected);
    }
  };

  check_vec({}, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

  const std::string abc = "abc";
  check_vec(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(abc.data()), abc.size()),
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  const std::string nist448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  check_vec(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(nist448.data()),
                                          nist448.size()),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

  const Bytes million_a(1000000, static_cast<std::uint8_t>('a'));
  const Hash256 million_expected =
      hex_to_hash("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
  REQUIRE(sha.compute(million_a) == million_expected);
  auto stream = sha.create_stream();
  for (std::size_t pos = 0; pos < million_a.size(); pos += 4093) {
    const std::size_t take = std::min<std::size_t>(4093, million_a.size() - pos);
    stream->update(std::span<const std::uint8_t>(million_a).subspan(pos, take));
  }
  REQUIRE(stream->finalize() == million_expected);
}

TEST_CASE("two-peer and three-peer desync triggers full-save resync (1 KB) and resumes",
          "[net][resync]") {
  for (const std::size_t num_clients : {std::size_t{1}, std::size_t{2}}) {
    DYNAMIC_SECTION("peers=" << (num_clients + 1)) {
      InMemoryNetwork net;
      HostConfig hcfg = make_host_config();
      hcfg.resync_chunk_bytes = 256;

      FakeWorld host_world;
      FakeSaveProvider host_provider(host_world,
                                     {.save_size_bytes = 1024, .async_capture_polls = 2});
      LockstepHost host(hcfg, &host_provider);

      std::vector<FakeWorld> client_worlds(num_clients);
      std::vector<std::unique_ptr<FakeSaveProvider>> client_providers;
      std::vector<std::unique_ptr<LockstepClient>> client_owners;
      std::vector<LockstepClient*> clients;
      std::vector<FakeWorld*> cw_ptrs;

      for (std::size_t i = 0; i < num_clients; ++i) {
        auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 5 + i * 5});
        REQUIRE(host.accept_connection(std::move(hs), net.now_ms()).has_value());
        client_providers.push_back(std::make_unique<FakeSaveProvider>(
            client_worlds[i],
            FakeSaveProvider::Options{.save_size_bytes = 1024, .async_load_polls = 2}));
        auto c = std::make_unique<LockstepClient>(
            std::move(cs), make_client_config("Peer" + std::to_string(i + 1)),
            client_providers.back().get(), &client_providers.back()->sha);
        REQUIRE(c->start(net.now_ms()).has_value());
        clients.push_back(c.get());
        cw_ptrs.push_back(&client_worlds[i]);
        client_owners.push_back(std::move(c));
      }

      handshake_mem(net, host, clients, hcfg.save_sha256);

      // Run 7 ticks (0..6); inject drift on the last client at tick 5 (a STATE_SUM tick).
      REQUIRE(host.submit_local_command(1, make_build_cmd(1)).has_value());
      step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 7,
                        num_clients - 1, Tick{5});
      for (int i = 0; i < 6 && !host.desync_detected(); ++i) {
        pump_mem(net, host, clients, 10);
      }
      REQUIRE(host.desync_detected());
      REQUIRE(host.resync_in_progress());
      REQUIRE_FALSE(host.can_advance_tick());

      // Client not in Running refuses local submit_command with OutOfOrder.
      const auto local_during_resync = clients[0]->submit_command(1, make_build_cmd(9));
      REQUIRE_FALSE(local_during_resync.has_value());
      REQUIRE(local_during_resync.error() == Errc::OutOfOrder);
      for (int i = 0; i < 200; ++i) {
        pump_mem(net, host, clients, 10);
        if (!host.resync_in_progress() && !host.desync_detected()) {
          bool all_running = true;
          for (LockstepClient* c : clients) {
            if (c->state() != ClientState::Running) {
              all_running = false;
            }
          }
          if (all_running) {
            break;
          }
        }
      }

      REQUIRE_FALSE(host.resync_in_progress());
      REQUIRE_FALSE(host.desync_detected());
      REQUIRE(host.nonce() == 1002);
      REQUIRE(host.start_tick() > 0);
      REQUIRE(host_provider.capture_count == 1);
      REQUIRE(host_provider.release_count == 1);

      bool saw_host_completed = false;
      for (const auto& ev : host.take_events()) {
        if (const auto* done = std::get_if<HostResyncCompleted>(&ev)) {
          REQUIRE(done->new_world_session_nonce == host.nonce());
          REQUIRE(done->new_start_tick == host.start_tick());
          REQUIRE(done->ready_clients == num_clients);
          saw_host_completed = true;
        }
      }
      REQUIRE(saw_host_completed);

      for (std::size_t i = 0; i < num_clients; ++i) {
        REQUIRE(clients[i]->state() == ClientState::Running);
        REQUIRE(clients[i]->nonce() == host.nonce());
        REQUIRE(clients[i]->next_tick() == host.start_tick());
        REQUIRE(clients[i]->expected_save_sha256() == host.save_sha256());
        REQUIRE(client_providers[i]->loaded_count == 1);
        REQUIRE(client_worlds[i] == host_world);

        bool saw_client_completed = false;
        for (const auto& ev : clients[i]->take_events()) {
          if (const auto* done = std::get_if<ClientResyncCompleted>(&ev)) {
            REQUIRE(done->new_world_session_nonce == host.nonce());
            REQUIRE(done->new_start_tick == host.start_tick());
            saw_client_completed = true;
          }
        }
        REQUIRE(saw_client_completed);
      }

      // Resume lockstep after resync: submit commands and verify STATE_SUM agreement.
      REQUIRE(clients.back()->submit_command(1, make_build_cmd(42)).has_value());
      step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 12);
      for (int i = 0; i < 6; ++i) {
        pump_mem(net, host, clients, 10);
      }
      REQUIRE_FALSE(host.desync_detected());
      for (std::size_t i = 0; i < num_clients; ++i) {
        REQUIRE(client_worlds[i] == host_world);
      }
    }
  }
}

TEST_CASE("50 MB resync across 2 and 3 peers on InMemoryNetwork keeps heartbeats flowing",
          "[net][resync][50mb]") {
  constexpr std::size_t k50MiB = std::size_t{50} * 1024 * 1024;

  for (const std::size_t num_clients : {std::size_t{1}, std::size_t{2}}) {
    DYNAMIC_SECTION("50MB_peers=" << (num_clients + 1)) {
      InMemoryNetwork net;
      HostConfig hcfg = make_host_config();
      hcfg.heartbeat_interval_ms = 200;
      hcfg.idle_timeout_ms = 5000;
      hcfg.resync_chunk_bytes = std::size_t{256} * 1024;
      hcfg.resync_send_high_water_bytes = std::size_t{512} * 1024;
      hcfg.resync_max_chunks_per_poll = 2;

      FakeWorld host_world;
      FakeSaveProvider host_provider(host_world, {.save_size_bytes = k50MiB});
      LockstepHost host(hcfg, &host_provider);

      std::vector<FakeWorld> client_worlds(num_clients);
      std::vector<std::unique_ptr<FakeSaveProvider>> client_providers;
      std::vector<std::unique_ptr<LockstepClient>> client_owners;
      std::vector<LockstepClient*> clients;
      std::vector<FakeWorld*> cw_ptrs;

      for (std::size_t i = 0; i < num_clients; ++i) {
        // Throttle per-send bytes to 128 KiB so the 50 MiB transfer spans multiple
        // virtual heartbeat intervals (~seconds) and exercises Priority::Control preemption.
        auto [cs, hs] = net.create_link(
            LinkConfig{.one_way_latency_ms = 10, .max_send_bytes = std::size_t{128} * 1024});
        REQUIRE(host.accept_connection(std::move(hs), net.now_ms()).has_value());
        client_providers.push_back(std::make_unique<FakeSaveProvider>(
            client_worlds[i], FakeSaveProvider::Options{.save_size_bytes = k50MiB}));
        ClientConfig ccfg = make_client_config("BulkPeer" + std::to_string(i + 1));
        ccfg.heartbeat_interval_ms = 200;
        ccfg.idle_timeout_ms = 5000;
        auto c = std::make_unique<LockstepClient>(
            std::move(cs), ccfg, client_providers.back().get(), &client_providers.back()->sha);
        REQUIRE(c->start(net.now_ms()).has_value());
        clients.push_back(c.get());
        cw_ptrs.push_back(&client_worlds[i]);
        client_owners.push_back(std::move(c));
      }

      handshake_mem(net, host, clients, hcfg.save_sha256);

      step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 6,
                        0, Tick{5});
      for (int i = 0; i < 6 && !host.desync_detected(); ++i) {
        pump_mem(net, host, clients, 10);
      }
      REQUIRE(host.desync_detected());
      REQUIRE(host.resync_in_progress());

      const std::uint64_t pongs_before = host.heartbeat_pongs_received();
      for (int i = 0; i < 5000; ++i) {
        pump_mem(net, host, clients, 25);
        if (!host.resync_in_progress()) {
          bool all_running = true;
          for (LockstepClient* c : clients) {
            if (c->state() != ClientState::Running) {
              all_running = false;
            }
          }
          if (all_running) {
            break;
          }
        }
      }

      REQUIRE_FALSE(host.resync_in_progress());
      REQUIRE_FALSE(host.desync_detected());
      // Heartbeat pongs must have completed during the 50 MiB chunk stream.
      REQUIRE(host.heartbeat_pongs_received() > pongs_before);
      for (std::size_t i = 0; i < num_clients; ++i) {
        REQUIRE(clients[i]->state() == ClientState::Running);
        REQUIRE(clients[i]->heartbeat_pongs_received() > 0);
        REQUIRE(client_worlds[i] == host_world);
      }

      // Post-resync ticks and state sums must agree.
      REQUIRE(host.submit_local_command(1, make_build_cmd(11)).has_value());
      step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 10);
      for (int i = 0; i < 6; ++i) {
        pump_mem(net, host, clients, 10);
      }
      REQUIRE_FALSE(host.desync_detected());
      for (std::size_t i = 0; i < num_clients; ++i) {
        REQUIRE(client_worlds[i] == host_world);
      }
    }
  }
}

TEST_CASE("resync rejects bad SHA-256 hashes with ResyncHashMismatch", "[net][resync]") {
  SECTION("client detects SHA-256 mismatch between received bytes and declared metadata") {
    InMemoryNetwork net;
    auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    HostConfig hcfg = make_host_config();
    FakeWorld host_world;
    FakeSaveProvider host_provider(host_world,
                                   {.save_size_bytes = 4096, .corrupt_host_declared_hash = true});
    LockstepHost host(hcfg, &host_provider);

    FakeWorld client_world;
    FakeSaveProvider client_provider(client_world, {.save_size_bytes = 4096});
    LockstepClient client(std::move(cs), make_client_config("Alice"), &client_provider,
                          &client_provider.sha);

    REQUIRE(host.accept_connection(std::move(hs), net.now_ms()).has_value());
    REQUIRE(client.start(net.now_ms()).has_value());
    std::vector<LockstepClient*> clients = {&client};
    std::vector<FakeWorld*> cw_ptrs = {&client_world};
    handshake_mem(net, host, clients, hcfg.save_sha256);

    step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 6, 0,
                      Tick{5});
    for (int i = 0; i < 60 && client.state() != ClientState::Disconnected; ++i) {
      pump_mem(net, host, clients, 10);
    }

    REQUIRE(client.state() == ClientState::Disconnected);
    REQUIRE(client_provider.aborted_count == 1);
    REQUIRE(client_provider.loaded_count == 0);

    bool client_failed_hash = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* disc = std::get_if<ClientDisconnected>(&ev)) {
        REQUIRE(disc->reason == DisconnectReason::ResyncHashMismatch);
        client_failed_hash = true;
      }
    }
    REQUIRE(client_failed_hash);

    for (int i = 0; i < 10 && host.resync_in_progress(); ++i) {
      pump_mem(net, host, clients, 10);
    }
    bool host_failed_hash = false;
    for (const auto& ev : host.take_events()) {
      if (const auto* fail_ev = std::get_if<HostResyncClientFailed>(&ev)) {
        REQUIRE(fail_ev->reason == DisconnectReason::ResyncHashMismatch);
        host_failed_hash = true;
      }
    }
    REQUIRE(host_failed_hash);
  }

  SECTION("three peers: bad loaded hash disconnects only offending client, others resume") {
    InMemoryNetwork net;
    HostConfig hcfg = make_host_config();
    FakeWorld host_world;
    FakeSaveProvider host_provider(host_world, {.save_size_bytes = 2048});
    LockstepHost host(hcfg, &host_provider);

    FakeWorld c1_world;
    FakeSaveProvider c1_provider(c1_world, {.save_size_bytes = 2048});
    auto [cs1, hs1] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(host.accept_connection(std::move(hs1), net.now_ms()).has_value());
    LockstepClient client1(std::move(cs1), make_client_config("GoodPeer"), &c1_provider,
                           &c1_provider.sha);

    FakeWorld c2_world;
    FakeSaveProvider c2_provider(c2_world,
                                 {.save_size_bytes = 2048, .corrupt_client_loaded_hash = true});
    auto [cs2, hs2] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(host.accept_connection(std::move(hs2), net.now_ms()).has_value());
    LockstepClient client2(std::move(cs2), make_client_config("BadHashPeer"), &c2_provider,
                           &c2_provider.sha);

    REQUIRE(client1.start(net.now_ms()).has_value());
    REQUIRE(client2.start(net.now_ms()).has_value());
    std::vector<LockstepClient*> clients = {&client1, &client2};
    std::vector<FakeWorld*> cw_ptrs = {&c1_world, &c2_world};
    handshake_mem(net, host, clients, hcfg.save_sha256);

    step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 6, 1,
                      Tick{5});
    for (int i = 0; i < 80; ++i) {
      const bool settled = !host.resync_in_progress() && client1.state() == ClientState::Running &&
                           client2.state() == ClientState::Disconnected;
      if (settled) {
        break;
      }
      pump_mem(net, host, clients, 10);
    }

    REQUIRE(client2.state() == ClientState::Disconnected);
    REQUIRE(client1.state() == ClientState::Running);
    REQUIRE_FALSE(host.resync_in_progress());
    REQUIRE_FALSE(host.desync_detected());
    REQUIRE(host.active_client_count() == 1);
    REQUIRE(c1_world == host_world);

    bool saw_bad_client_drop = false;
    for (const auto& ev : host.take_events()) {
      if (const auto* fail_ev = std::get_if<HostResyncClientFailed>(&ev)) {
        REQUIRE(fail_ev->client_id == client2.client_id());
        REQUIRE(fail_ev->reason == DisconnectReason::ResyncHashMismatch);
        saw_bad_client_drop = true;
      }
    }
    REQUIRE(saw_bad_client_drop);
  }

  SECTION("host rejects raw ResyncReady with mismatched SHA-256") {
    InMemoryNetwork net;
    auto [cs, hs] = net.create_link();
    HostConfig hcfg = make_host_config();
    FakeWorld host_world;
    FakeSaveProvider host_provider(host_world, {.save_size_bytes = 512});
    LockstepHost host(hcfg, &host_provider);
    REQUIRE(host.accept_connection(std::move(hs), net.now_ms()).has_value());

    FramedConnection raw(std::move(cs));
    HelloReq req;
    req.game_build = hcfg.game_build;
    req.mf3_version = hcfg.mf3_version;
    req.hook_set_sha256 = hcfg.hook_set_sha256;
    req.mod_set_sha256 = hcfg.mod_set_sha256;
    req.save_sha256 = hcfg.save_sha256;
    req.player_name = "RawPeer";
    REQUIRE(raw.send_message(Priority::Control, req, FrameLimits{}.pre_handshake_max_payload)
                .has_value());
    REQUIRE(raw.flush().has_value());
    host.poll(net.now_ms());
    REQUIRE(raw.pump_incoming().has_value());
    REQUIRE(raw.poll_frame().has_value());  // HelloAccept
    raw.set_phase(Phase::Established);

    REQUIRE(raw.send_message(Priority::Control,
                             JoinReady{hcfg.world_session_nonce, hcfg.save_sha256, true})
                .has_value());
    REQUIRE(raw.flush().has_value());
    host.poll(net.now_ms());
    REQUIRE(raw.pump_incoming().has_value());
    REQUIRE(raw.poll_frame().has_value());  // SessionStart

    const auto tid = host.start_resync(net.now_ms());
    REQUIRE(tid.has_value());
    for (int i = 0; i < 10; ++i) {
      host.poll(net.now_ms());
      (void)raw.pump_incoming();
      while (auto fr = raw.poll_frame()) {
        REQUIRE(fr->has_value());
      }
    }

    ResyncReady bad_ready;
    bad_ready.transfer_id = *tid;
    bad_ready.loaded_ok = true;
    bad_ready.loaded_save_sha256 = make_hash(0xEE);
    REQUIRE(raw.send_message(Priority::Control, bad_ready).has_value());
    REQUIRE(raw.flush().has_value());
    host.poll(net.now_ms());

    bool saw_hash_mismatch = false;
    for (const auto& ev : host.take_events()) {
      if (const auto* fail_ev = std::get_if<HostResyncClientFailed>(&ev)) {
        REQUIRE(fail_ev->reason == DisconnectReason::ResyncHashMismatch);
        saw_hash_mismatch = true;
      }
    }
    REQUIRE(saw_hash_mismatch);
  }
}

TEST_CASE("resync disconnects clients on transfer stall and load timeout with ResyncTimeout",
          "[net][resync]") {
  SECTION("three peers: stalled peer is disconnected with ResyncTimeout, healthy peer resumes") {
    InMemoryNetwork net;
    HostConfig hcfg = make_host_config();
    hcfg.resync_chunk_bytes = 256;
    hcfg.resync_send_high_water_bytes = 1024;
    hcfg.resync_stall_timeout_ms = 500;
    hcfg.resync_total_timeout_ms = 2000;

    FakeWorld host_world;
    FakeSaveProvider host_provider(host_world, {.save_size_bytes = 64 * 1024});
    LockstepHost host(hcfg, &host_provider);

    FakeWorld c1_world;
    FakeSaveProvider c1_provider(c1_world, {.save_size_bytes = 64 * 1024});
    auto [cs1, hs1] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(host.accept_connection(std::move(hs1), net.now_ms()).has_value());
    LockstepClient client1(std::move(cs1), make_client_config("FastPeer"), &c1_provider,
                           &c1_provider.sha);

    FakeWorld c2_world;
    FakeSaveProvider c2_provider(c2_world, {.save_size_bytes = 64 * 1024});
    auto [cs2, hs2] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    auto* cs2_raw = cs2.get();
    REQUIRE(host.accept_connection(std::move(hs2), net.now_ms()).has_value());
    LockstepClient client2(std::move(cs2), make_client_config("StalledPeer"), &c2_provider,
                           &c2_provider.sha);

    REQUIRE(client1.start(net.now_ms()).has_value());
    REQUIRE(client2.start(net.now_ms()).has_value());
    std::vector<LockstepClient*> clients = {&client1, &client2};
    std::vector<FakeWorld*> cw_ptrs = {&c1_world, &c2_world};
    handshake_mem(net, host, clients, hcfg.save_sha256);

    step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 6, 1,
                      Tick{5});
    for (int i = 0; i < 6 && !host.resync_in_progress(); ++i) {
      pump_mem(net, host, clients, 10);
    }
    REQUIRE(host.resync_in_progress());

    // Simulate network backpressure / stall on client 2's stream so queued chunks cannot drain.
    net.set_link_config(*cs2_raw, LinkConfig{.one_way_latency_ms = 5, .max_send_bytes = 0});

    for (int i = 0; i < 80 && host.resync_in_progress(); ++i) {
      pump_mem(net, host, clients, 50);
    }
    // Restore link config briefly so client 2 receives the Disconnect/ResyncAbort frame.
    net.set_link_config(*cs2_raw, LinkConfig{.one_way_latency_ms = 5});
    for (int i = 0; i < 10; ++i) {
      pump_mem(net, host, clients, 10);
    }

    REQUIRE_FALSE(host.resync_in_progress());
    REQUIRE(client1.state() == ClientState::Running);
    REQUIRE(client2.state() == ClientState::Disconnected);

    bool host_timed_out_c2 = false;
    for (const auto& ev : host.take_events()) {
      if (const auto* fail_ev = std::get_if<HostResyncClientFailed>(&ev)) {
        if (fail_ev->client_id == client2.client_id()) {
          REQUIRE(fail_ev->reason == DisconnectReason::ResyncTimeout);
          host_timed_out_c2 = true;
        }
      }
    }
    REQUIRE(host_timed_out_c2);
  }

  SECTION("client save load timeout triggers ResyncTimeout") {
    InMemoryNetwork net;
    HostConfig hcfg = make_host_config();
    hcfg.resync_load_timeout_ms = 400;
    hcfg.resync_total_timeout_ms = 2000;

    FakeWorld host_world;
    FakeSaveProvider host_provider(host_world, {.save_size_bytes = 1024});
    LockstepHost host(hcfg, &host_provider);

    FakeWorld client_world;
    FakeSaveProvider client_provider(client_world, {.save_size_bytes = 1024, .stall_load = true});
    auto [cs, hs] = net.create_link(LinkConfig{.one_way_latency_ms = 5});
    REQUIRE(host.accept_connection(std::move(hs), net.now_ms()).has_value());
    ClientConfig ccfg = make_client_config("SlowLoader");
    ccfg.resync_load_timeout_ms = 400;
    ccfg.resync_total_timeout_ms = 2000;
    LockstepClient client(std::move(cs), ccfg, &client_provider, &client_provider.sha);
    REQUIRE(client.start(net.now_ms()).has_value());

    std::vector<LockstepClient*> clients = {&client};
    std::vector<FakeWorld*> cw_ptrs = {&client_world};
    handshake_mem(net, host, clients, hcfg.save_sha256);

    step_lockstep_mem(net, host, host_world, clients, cw_ptrs, hcfg.state_sum_interval_ticks, 6, 0,
                      Tick{5});
    for (int i = 0; i < 40 && client.state() != ClientState::Disconnected; ++i) {
      pump_mem(net, host, clients, 50);
    }

    REQUIRE(client.state() == ClientState::Disconnected);
    REQUIRE(client_provider.aborted_count == 1);
    bool client_timeout = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
        REQUIRE(d->reason == DisconnectReason::ResyncTimeout);
        client_timeout = true;
      }
    }
    REQUIRE(client_timeout);
  }

  SECTION("client download stall timeout triggers ResyncTimeout") {
    InMemoryNetwork net;
    auto [cs, hs] = net.create_link();
    FramedConnection fake_host(std::move(hs));

    FakeWorld client_world;
    FakeSaveProvider client_provider(client_world, {.save_size_bytes = 2048});
    ClientConfig ccfg = make_client_config("StalledHostClient");
    ccfg.resync_stall_timeout_ms = 300;
    LockstepClient client(std::move(cs), ccfg, &client_provider, &client_provider.sha);
    REQUIRE(client.start(0).has_value());

    REQUIRE(fake_host.pump_incoming().has_value());
    REQUIRE(fake_host.poll_frame().has_value());  // HelloReq
    fake_host.set_phase(Phase::Established);
    HelloAccept acc;
    acc.client_id = 1;
    acc.assigned_company_id = 1;
    acc.world_session_nonce = 10;
    acc.save_sha256 = make_hash(0xC3);
    REQUIRE(fake_host.send_message(Priority::Control, acc).has_value());
    REQUIRE(fake_host.flush().has_value());
    client.poll(10);
    REQUIRE(client.notify_save_loaded(acc.save_sha256, true).has_value());
    REQUIRE(fake_host.pump_incoming().has_value());
    REQUIRE(fake_host.poll_frame().has_value());  // JoinReady
    REQUIRE(fake_host.send_message(Priority::Control, SessionStart{10, 0, false, 1}).has_value());
    REQUIRE(fake_host.flush().has_value());
    client.poll(20);

    ResyncStart start_msg;
    start_msg.transfer_id = 1;
    start_msg.codec = ResyncCodec::ZstdFrame;
    start_msg.uncompressed_bytes = 2048;
    start_msg.new_world_session_nonce = 11;
    start_msg.new_start_tick = 5;
    start_msg.save_sha256 = make_hash(0xAA);
    REQUIRE(fake_host.send_message(Priority::Control, start_msg).has_value());
    REQUIRE(fake_host.flush().has_value());
    client.poll(30);
    REQUIRE(client.state() == ClientState::ResyncReceiving);

    // No ResyncChunk arrives within resync_stall_timeout_ms (300 ms).
    client.poll(350);
    REQUIRE(client.state() == ClientState::Disconnected);
    REQUIRE(client_provider.aborted_count == 1);
    bool saw_timeout = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
        REQUIRE(d->reason == DisconnectReason::ResyncTimeout);
        saw_timeout = true;
      }
    }
    REQUIRE(saw_timeout);
  }
}

TEST_CASE("resync enforces size limit (ResyncTooLarge) and ignores stale pre-resync frames",
          "[net][resync]") {
  SECTION("oversized ResyncStart is rejected with ResyncTooLarge") {
    InMemoryNetwork net;
    auto [cs, hs] = net.create_link();
    FramedConnection fake_host(std::move(hs));

    FakeWorld client_world;
    FakeSaveProvider client_provider(client_world, {.save_size_bytes = 4096});
    ClientConfig ccfg = make_client_config("CappedClient");
    ccfg.max_resync_save_bytes = 2048;
    LockstepClient client(std::move(cs), ccfg, &client_provider, &client_provider.sha);
    REQUIRE(client.start(0).has_value());

    REQUIRE(fake_host.pump_incoming().has_value());
    REQUIRE(fake_host.poll_frame().has_value());  // HelloReq
    fake_host.set_phase(Phase::Established);

    HelloAccept acc;
    acc.client_id = 1;
    acc.assigned_company_id = 1;
    acc.world_session_nonce = 50;
    acc.save_sha256 = make_hash(0xC3);
    REQUIRE(fake_host.send_message(Priority::Control, acc).has_value());
    REQUIRE(fake_host.flush().has_value());
    client.poll(10);
    REQUIRE(client.notify_save_loaded(acc.save_sha256, true).has_value());
    REQUIRE(fake_host.pump_incoming().has_value());
    REQUIRE(fake_host.poll_frame().has_value());  // JoinReady
    REQUIRE(fake_host.send_message(Priority::Control, SessionStart{50, 0, false, 1}).has_value());
    REQUIRE(fake_host.flush().has_value());
    client.poll(20);
    REQUIRE(client.state() == ClientState::Running);

    ResyncStart too_big;
    too_big.transfer_id = 1;
    too_big.codec = ResyncCodec::ZstdFrame;
    too_big.uncompressed_bytes = 4096;
    too_big.new_world_session_nonce = 51;
    too_big.new_start_tick = 10;
    too_big.save_sha256 = make_hash(0xAA);
    REQUIRE(fake_host.send_message(Priority::Control, too_big).has_value());
    REQUIRE(fake_host.flush().has_value());
    client.poll(30);

    REQUIRE(client.state() == ClientState::Disconnected);
    bool saw_too_large = false;
    for (const auto& ev : client.take_events()) {
      if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
        REQUIRE(d->reason == DisconnectReason::ResyncTooLarge);
        saw_too_large = true;
      }
    }
    REQUIRE(saw_too_large);
  }

  SECTION("stale pre-resync frames with old nonce are ignored without ProtoError") {
    InMemoryNetwork net;
    auto [cs, hs] = net.create_link();
    HostConfig hcfg = make_host_config();
    FakeWorld host_world;
    FakeSaveProvider host_provider(host_world, {.save_size_bytes = 1024, .async_capture_polls = 2});
    LockstepHost host(hcfg, &host_provider);
    REQUIRE(host.accept_connection(std::move(hs), 0).has_value());

    FramedConnection raw(std::move(cs));
    HelloReq req;
    req.game_build = hcfg.game_build;
    req.mf3_version = hcfg.mf3_version;
    req.hook_set_sha256 = hcfg.hook_set_sha256;
    req.mod_set_sha256 = hcfg.mod_set_sha256;
    req.save_sha256 = hcfg.save_sha256;
    req.player_name = "RacePeer";
    REQUIRE(raw.send_message(Priority::Control, req, FrameLimits{}.pre_handshake_max_payload)
                .has_value());
    REQUIRE(raw.flush().has_value());
    host.poll(0);
    REQUIRE(raw.pump_incoming().has_value());
    REQUIRE(raw.poll_frame().has_value());  // HelloAccept
    raw.set_phase(Phase::Established);
    REQUIRE(raw.send_message(Priority::Control,
                             JoinReady{hcfg.world_session_nonce, hcfg.save_sha256, true})
                .has_value());
    REQUIRE(raw.flush().has_value());
    host.poll(5);
    REQUIRE(raw.pump_incoming().has_value());
    REQUIRE(raw.poll_frame().has_value());  // SessionStart

    // Advance one tick so TickDone(nonce, 0) is valid to emit in-flight.
    REQUIRE(host.advance_tick().has_value());
    REQUIRE(host.start_resync(10).has_value());
    REQUIRE(host.resync_in_progress());

    // Send delayed TickDone and StateSum from the pre-resync nonce while capturing,
    // plus a CmdSubmit that must be rejected with ResyncInProgress.
    REQUIRE(
        raw.send_message(Priority::Lockstep, TickDone{hcfg.world_session_nonce, 0}).has_value());
    REQUIRE(raw.send_message(Priority::Lockstep, StateSum{hcfg.world_session_nonce, 0, {{1, 100}}})
                .has_value());
    CmdSubmit late_cmd;
    late_cmd.world_session_nonce = hcfg.world_session_nonce;
    late_cmd.client_seq = 1;
    late_cmd.acting_company_id = 1;
    late_cmd.cmd_kind = CmdKind::NativeCmd;
    late_cmd.cmd_data = {1, 2};
    REQUIRE(raw.send_message(Priority::Lockstep, late_cmd).has_value());
    REQUIRE(raw.flush().has_value());
    host.poll(15);

    // Host must NOT drop the peer for stale pre-resync frames, and must reject CmdSubmit.
    REQUIRE(host.resync_in_progress());
    REQUIRE(host.active_peers().size() == 1);
    REQUIRE(raw.pump_incoming().has_value());
    bool saw_resync_ack = false;
    while (auto fr = raw.poll_frame()) {
      REQUIRE(fr->has_value());
      if ((*fr)->header.msg_type == MsgType::CmdAck) {
        const auto ack = CmdAck::decode((*fr)->payload);
        REQUIRE(ack.has_value());
        REQUIRE_FALSE(ack->accepted);
        REQUIRE(ack->reject_reason == CmdRejectReason::ResyncInProgress);
        saw_resync_ack = true;
      }
    }
    REQUIRE(saw_resync_ack);
  }
}

TEST_CASE("resync 50 MB over loopback TCP", "[net][resync][tcp][50mb]") {
  constexpr std::size_t k50MiB = std::size_t{50} * 1024 * 1024;

  auto listener_res = TcpListener::bind("127.0.0.1", 0);
  REQUIRE(listener_res.has_value());
  auto listener = std::move(*listener_res);

  const auto wall_now_ms = []() -> TimeMs {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<TimeMs>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
  };

  HostConfig hcfg = make_host_config();
  hcfg.auto_resync_on_desync = false;
  hcfg.resync_chunk_bytes = std::size_t{256} * 1024;
  hcfg.resync_send_high_water_bytes = std::size_t{1024} * 1024;
  hcfg.resync_max_chunks_per_poll = 8;

  FakeWorld host_world;
  FakeSaveProvider host_provider(host_world, {.save_size_bytes = k50MiB, .async_capture_polls = 1});
  LockstepHost host(hcfg, &host_provider);

  auto tcp_client_res = TcpStream::connect("127.0.0.1", listener->local_port(), 2000);
  REQUIRE(tcp_client_res.has_value());

  std::unique_ptr<TcpStream> tcp_host_stream;
  for (int i = 0; i < 100 && tcp_host_stream == nullptr; ++i) {
    auto acc = listener->accept();
    REQUIRE(acc.has_value());
    if (acc->has_value()) {
      tcp_host_stream = std::move(**acc);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(tcp_host_stream != nullptr);
  REQUIRE(host.accept_connection(std::move(tcp_host_stream), wall_now_ms()).has_value());

  FakeWorld client_world;
  FakeSaveProvider client_provider(client_world, {.save_size_bytes = k50MiB});
  LockstepClient client(std::move(*tcp_client_res), make_client_config("TcpPeer"), &client_provider,
                        &client_provider.sha);
  REQUIRE(client.start(wall_now_ms()).has_value());

  const auto pump_tcp = [&]() {
    const TimeMs now = wall_now_ms();
    host.poll(now);
    client.poll(now);
  };

  for (int i = 0; i < 500 && client.state() != ClientState::LoadingSave; ++i) {
    pump_tcp();
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  REQUIRE(client.state() == ClientState::LoadingSave);
  REQUIRE(client.notify_save_loaded(hcfg.save_sha256, true).has_value());
  for (int i = 0; i < 500 && client.state() != ClientState::Running; ++i) {
    pump_tcp();
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  REQUIRE(client.state() == ClientState::Running);

  // Run 6 ticks (0..5) and trigger a desync at tick 5.
  REQUIRE(host.submit_local_command(1, make_build_cmd(3)).has_value());
  for (Tick t = 0; t < 6; ++t) {
    for (int i = 0; i < 200 && !host.can_advance_tick(); ++i) {
      pump_tcp();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    host_world.apply_bundle(*b);
    if (is_sum_tick(b->target_tick, hcfg.state_sum_interval_ticks)) {
      REQUIRE(host.record_local_state_sum(b->target_tick, host_world.state_sums()).has_value());
    }
    for (int i = 0; i < 200 && !client.can_execute_next_tick(); ++i) {
      pump_tcp();
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    const auto cb = client.consume_next_tick();
    REQUIRE(cb.has_value());
    client_world.apply_bundle(*cb);
    if (cb->target_tick == 5) {
      client_world.balance -= 555;  // force desync
    }
    if (is_sum_tick(cb->target_tick, client.state_sum_interval_ticks())) {
      REQUIRE(client.submit_state_sum(cb->target_tick, client_world.state_sums()).has_value());
    }
  }

  for (int i = 0; i < 500 && !(host.desync_detected() && client.state() == ClientState::Desynced);
       ++i) {
    pump_tcp();
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  REQUIRE(host.desync_detected());
  REQUIRE(client.state() == ClientState::Desynced);

  const auto capture_start = std::chrono::steady_clock::now();
  REQUIRE(host.start_resync(wall_now_ms()).has_value());
  const auto capture_end = std::chrono::steady_clock::now();

  const auto bench_start = std::chrono::steady_clock::now();
  bool host_done = false;
  bool client_done = false;
  std::uint64_t compressed_bytes = 0;

  const auto deadline = bench_start + std::chrono::seconds(30);
  while (!(host_done && client_done) && std::chrono::steady_clock::now() < deadline) {
    pump_tcp();
    for (const auto& ev : host.take_events()) {
      if (const auto* done = std::get_if<HostResyncCompleted>(&ev)) {
        compressed_bytes = done->compressed_bytes;
        host_done = true;
      }
    }
    for (const auto& ev : client.take_events()) {
      if (std::holds_alternative<ClientResyncCompleted>(ev)) {
        client_done = true;
      }
    }
  }
  const auto bench_end = std::chrono::steady_clock::now();

  REQUIRE(host_done);
  REQUIRE(client_done);
  REQUIRE_FALSE(host.resync_in_progress());
  REQUIRE_FALSE(host.desync_detected());
  REQUIRE(client.state() == ClientState::Running);
  REQUIRE(client_world == host_world);

  const double capture_ms =
      std::chrono::duration<double, std::milli>(capture_end - capture_start).count();
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(bench_end - bench_start).count();
  const double mib = static_cast<double>(k50MiB) / (1024.0 * 1024.0);
  const double throughput_mib_s = elapsed_ms > 0.0 ? (mib / (elapsed_ms / 1000.0)) : 0.0;
  const double ratio_pct =
      100.0 * static_cast<double>(compressed_bytes) / static_cast<double>(k50MiB);

  std::cout << "[RESYNC BENCH] loopback TCP 50 MiB (" << k50MiB << " B) -> compressed "
            << compressed_bytes << " B (" << std::fixed << std::setprecision(1) << ratio_pct
            << "%), transfer+verify " << std::setprecision(2) << elapsed_ms << " ms (capture "
            << capture_ms << " ms), throughput " << throughput_mib_s << " MiB/s\n";

  // Verify resumed session advances cleanly and matches STATE_SUM.
  REQUIRE(client.submit_command(1, make_build_cmd(77)).has_value());
  for (Tick t = 0; t < 10; ++t) {
    for (int i = 0; i < 500 && !host.can_advance_tick(); ++i) {
      pump_tcp();
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    const auto b = host.advance_tick();
    REQUIRE(b.has_value());
    host_world.apply_bundle(*b);
    if (is_sum_tick(b->target_tick, hcfg.state_sum_interval_ticks)) {
      REQUIRE(host.record_local_state_sum(b->target_tick, host_world.state_sums()).has_value());
    }
    for (int i = 0; i < 500 && !client.can_execute_next_tick(); ++i) {
      pump_tcp();
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    const auto cb = client.consume_next_tick();
    REQUIRE(cb.has_value());
    client_world.apply_bundle(*cb);
    if (is_sum_tick(cb->target_tick, client.state_sum_interval_ticks())) {
      REQUIRE(client.submit_state_sum(cb->target_tick, client_world.state_sums()).has_value());
    }
  }
  for (int i = 0; i < 200; ++i) {
    pump_tcp();
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  REQUIRE_FALSE(host.desync_detected());
  REQUIRE(client_world == host_world);
}

// ---- Client-side resync hardening (raw fake host) ---------------------------

namespace {

Bytes zstd_compress_all(const Bytes& in) {
  auto comp = ZstdStreamCompressor::create(1, in.size());
  REQUIRE(comp.has_value());
  Bytes out(in.size() + 4096);
  std::size_t consumed = 0;
  const auto step = (*comp)->compress(in, consumed, out, true);
  REQUIRE(step.has_value());
  REQUIRE(step->finished);
  out.resize(step->bytes_written);
  return out;
}

// A real LockstepClient talking to a hand-driven "host" (raw FramedConnection).
struct RawHostRig {
  static constexpr WorldNonce kNonce = 10;

  InMemoryNetwork net;
  std::pair<std::unique_ptr<ITransport>, std::unique_ptr<ITransport>> link{net.create_link()};
  FramedConnection fake_host{std::move(link.second)};
  FakeWorld world;
  FakeSaveProvider provider{world, {.save_size_bytes = 1024}};
  LockstepClient client;

  explicit RawHostRig(const ClientConfig& cfg)
      : client(std::move(link.first), cfg, &provider, &provider.sha) {}

  template <class Msg>
  void send(const Msg& msg) {
    REQUIRE(fake_host.send_message(Priority::Control, msg).has_value());
    REQUIRE(fake_host.flush().has_value());
  }

  void to_running(TimeMs now_ms = 20) {
    REQUIRE(client.start(0).has_value());
    REQUIRE(fake_host.pump_incoming().has_value());
    REQUIRE(fake_host.poll_frame().has_value());  // HelloReq
    fake_host.set_phase(Phase::Established);
    HelloAccept acc;
    acc.client_id = 1;
    acc.assigned_company_id = 1;
    acc.world_session_nonce = kNonce;
    acc.save_sha256 = make_hash(0xC3);
    send(acc);
    client.poll(10);
    REQUIRE(client.notify_save_loaded(acc.save_sha256, true).has_value());
    send(SessionStart{kNonce, 0, false, 1});
    client.poll(now_ms);
    REQUIRE(client.state() == ClientState::Running);
  }

  // Sends a complete, valid resync (start, one chunk, end); the client loads
  // synchronously and ends in WaitingStart with RESYNC_READY sent.
  void run_resync(std::uint64_t transfer_id, WorldNonce new_nonce, Tick new_start_tick,
                  TimeMs now_ms) {
    const Bytes save = serialize_fake_world(world, 1024);
    const Hash256 sha = provider.sha.compute(save);
    const Bytes comp = zstd_compress_all(save);

    ResyncStart start;
    start.transfer_id = transfer_id;
    start.codec = ResyncCodec::ZstdFrame;
    start.uncompressed_bytes = save.size();
    start.new_world_session_nonce = new_nonce;
    start.new_start_tick = new_start_tick;
    start.save_sha256 = sha;
    send(start);
    ResyncChunk chunk;
    chunk.transfer_id = transfer_id;
    chunk.byte_offset = 0;
    chunk.data = comp;
    send(chunk);
    ResyncEnd end;
    end.transfer_id = transfer_id;
    end.compressed_bytes = comp.size();
    end.save_sha256 = sha;
    send(end);
    client.poll(now_ms);
  }
};

DisconnectReason last_disconnect_reason(LockstepClient& client) {
  std::optional<DisconnectReason> r;
  for (const auto& ev : client.take_events()) {
    if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
      r = d->reason;
    }
  }
  REQUIRE(r.has_value());
  return *r;
}

}  // namespace

TEST_CASE("client checks SessionStart.start_tick against ResyncStart.new_start_tick",
          "[net][resync][client]") {
  SECTION("mismatching start_tick is a protocol error") {
    RawHostRig rig(make_client_config("Tick"));
    rig.to_running();
    rig.run_resync(1, 11, 5, 30);
    REQUIRE(rig.client.state() == ClientState::WaitingStart);
    REQUIRE(rig.client.resync_in_progress());

    rig.send(SessionStart{11, 6, false, 1});
    rig.client.poll(40);
    REQUIRE(rig.client.state() == ClientState::Disconnected);
    REQUIRE(last_disconnect_reason(rig.client) == DisconnectReason::ProtoError);
  }
  SECTION("matching start_tick resumes the session") {
    RawHostRig rig(make_client_config("Tick"));
    rig.to_running();
    rig.run_resync(1, 11, 5, 30);
    REQUIRE(rig.client.state() == ClientState::WaitingStart);

    rig.send(SessionStart{11, 5, false, 1});
    rig.client.poll(40);
    REQUIRE(rig.client.state() == ClientState::Running);
    REQUIRE(rig.client.next_tick() == 5);
  }
}

TEST_CASE("client in Desynced extends the idle limit by resync_capture_timeout_ms",
          "[net][resync][client]") {
  ClientConfig cfg = make_client_config("Capture");
  cfg.idle_timeout_ms = 1000;
  cfg.resync_capture_timeout_ms = 3000;  // Desynced limit = max(1000, 3000 + 5000) = 8000
  RawHostRig rig(cfg);
  rig.to_running();

  rig.send(DesyncNotice{RawHostRig::kNonce, 4, 1});
  rig.client.poll(100);  // last activity = 100
  REQUIRE(rig.client.state() == ClientState::Desynced);

  rig.client.poll(100 + 1500);  // beyond idle_timeout_ms, below the extended limit
  REQUIRE(rig.client.state() == ClientState::Desynced);
  rig.client.poll(100 + 7999);
  REQUIRE(rig.client.state() == ClientState::Desynced);

  rig.client.poll(100 + 8000);
  REQUIRE(rig.client.state() == ClientState::Disconnected);
  REQUIRE(last_disconnect_reason(rig.client) == DisconnectReason::Timeout);
}

TEST_CASE("client waiting for SessionStart after resync allows for the host loading the save",
          "[net][resync][client]") {
  ClientConfig cfg = make_client_config("HostLoad");
  cfg.idle_timeout_ms = 1000;  // must not apply while waiting for SessionStart
  cfg.resync_load_timeout_ms = 2000;
  RawHostRig rig(cfg);
  rig.to_running();
  rig.run_resync(1, 11, 5, 30);  // RESYNC_READY sent at t=30
  REQUIRE(rig.client.state() == ClientState::WaitingStart);

  // Limit = resync_load_timeout_ms + 10000 margin, measured from RESYNC_READY.
  rig.client.poll(30 + 1500);
  REQUIRE(rig.client.state() == ClientState::WaitingStart);
  rig.client.poll(30 + 11999);
  REQUIRE(rig.client.state() == ClientState::WaitingStart);

  rig.client.poll(30 + 12000);
  REQUIRE(rig.client.state() == ClientState::Disconnected);
  REQUIRE(last_disconnect_reason(rig.client) == DisconnectReason::ResyncTimeout);
}

TEST_CASE("ResyncAbort from the host is honoured in Running state", "[net][resync][client]") {
  RawHostRig rig(make_client_config("Abort"));
  rig.to_running();

  ResyncAbort abort_msg;
  abort_msg.transfer_id = 7;
  abort_msg.reason = DisconnectReason::ResyncTooLarge;
  rig.send(abort_msg);
  rig.client.poll(30);

  REQUIRE(rig.client.state() == ClientState::Disconnected);
  bool saw_failed = false;
  std::optional<DisconnectReason> disc;
  for (const auto& ev : rig.client.take_events()) {
    if (const auto* f = std::get_if<ClientResyncFailed>(&ev)) {
      REQUIRE(f->reason == DisconnectReason::ResyncTooLarge);
      saw_failed = true;
    }
    if (const auto* d = std::get_if<ClientDisconnected>(&ev)) {
      disc = d->reason;
    }
  }
  REQUIRE(saw_failed);
  REQUIRE(disc.has_value());
  REQUIRE(*disc == DisconnectReason::ResyncTooLarge);
}
