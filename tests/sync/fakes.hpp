#pragma once

// Test doubles for the game side: fake memory for the Add hook, an encoder, and a
// small deterministic "game" (world state + stepping + executor + sampler).

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "mf3/bridge/command_capture.hpp"
#include "mf3/sync/ports.hpp"

namespace mf3::sync::test {

// ---- fake process memory for read_command_type -----------------------------

inline std::map<std::uint64_t, std::uint8_t>& fake_memory() {
  static std::map<std::uint64_t, std::uint8_t> mem;
  return mem;
}

inline bool fake_read(std::uint64_t address, void* out, std::size_t size) noexcept {
  auto* p = static_cast<std::uint8_t*>(out);
  for (std::size_t i = 0; i < size; ++i) {
    const auto it = fake_memory().find(address + i);
    if (it == fake_memory().end()) {
      return false;
    }
    p[i] = it->second;
  }
  return true;
}

// A `Command` at `address` whose variant data says `type`.
inline void put_command(std::uint64_t address, std::uint8_t type) {
  const std::uint64_t data = address + 0x100000;
  for (std::size_t i = 0; i < 8; ++i) {
    fake_memory()[address + i] = static_cast<std::uint8_t>(data >> (8U * i));
  }
  fake_memory()[data + mf3::bridge::kCommandTypeOffset] = type;
}

// A ScriptingSendEvent (type 27) at `address` whose id is `id` (short MSVC string, at most
// 15 characters, stored inline). fileName and name stay empty.
inline void put_script_event(std::uint64_t address, const std::string& id) {
  put_command(address, mf3::bridge::kScriptingSendEventType);
  const std::uint64_t data = address + 0x100000;
  const auto put_string = [&](std::size_t offset, const std::string& text) {
    for (std::size_t i = 0; i < 32; ++i) {
      fake_memory()[data + offset + i] = 0;
    }
    for (std::size_t i = 0; i < text.size() && i < 15; ++i) {
      fake_memory()[data + offset + i] = static_cast<std::uint8_t>(text[i]);
    }
    for (std::size_t i = 0; i < 8; ++i) {
      fake_memory()[data + offset + 16 + i] =
          static_cast<std::uint8_t>(std::uint64_t{text.size()} >> (8U * i));
      fake_memory()[data + offset + 24 + i] =
          static_cast<std::uint8_t>(std::uint64_t{15} >> (8U * i));
    }
  };
  put_string(mf3::bridge::kScriptEventFileOffset, "");
  put_string(mf3::bridge::kScriptEventIdOffset, id);
  put_string(mf3::bridge::kScriptEventNameOffset, "");
}

// ---- encoder ---------------------------------------------------------------

// The "encoding" of the command at an address is prepared by the test.
class FakeEncoder final : public ICommandEncoder {
 public:
  std::map<std::uint64_t, Encoded> prepared;
  std::set<std::uint64_t> failing;
  bool throws = false;
  int calls = 0;

  mf3::core::Result<Encoded> encode(const mf3::bridge::AddCall& call, std::uint8_t) override {
    ++calls;
    if (throws) {
      throw 1;  // NOLINT: simulates an exception escaping the encoder
    }
    if (failing.contains(call.command)) {
      return mf3::core::fail(mf3::core::Errc::BadValue);
    }
    const auto it = prepared.find(call.command);
    if (it == prepared.end()) {
      return mf3::core::fail(mf3::core::Errc::NotFound);
    }
    return it->second;
  }
};

// ---- a deterministic fake game ---------------------------------------------

struct FakeGame final : ICommandExecutor, IGameControl, IStateSampler {
  // world state
  std::uint64_t sim_steps = 0;
  std::int64_t balance = 100000;
  std::uint64_t entities = 10;
  std::uint64_t cmd_hash = 14695981039346656037ULL;
  std::vector<std::uint64_t> local_tokens_seen;
  std::vector<mf3::core::Tick> exec_ticks;

  // knobs
  int polls_per_step = 0;  // steps_finished() answers false this many times per request
  bool frozen = false;
  bool corrupt = false;  // skews the balance on every command (to provoke a desync)
  // Road network (D-112): command 6 builds road `cmd_data[1]` and pays for it. With
  // `drop_roads` the command succeeds, is charged, but the road never appears (B3 in the game:
  // the replay failed on the joiner, the executor had reported success).
  std::set<std::uint8_t> roads;
  bool drop_roads = false;
  std::int64_t skew = 0;  // applied once, at the first command
  std::vector<std::pair<bool, std::uint8_t>> shown;
  struct ShownAt {
    mf3::core::Tick tick = 0;
    bool paused = false;
    std::uint8_t speed = 1;
  };
  std::vector<ShownAt> shown_at;

  // stepping
  std::uint64_t requested = 0;
  int wait = 0;

  mf3::core::Result<void> execute(const mf3::core::BundleCmd& cmd,
                                  const ExecContext& ctx) override {
    if (ctx.local) {
      local_tokens_seen.push_back(ctx.local_token);
    }
    exec_ticks.push_back(ctx.tick);
    if (cmd.cmd_data.empty()) {
      return mf3::core::fail(mf3::core::Errc::BadValue);
    }
    switch (cmd.cmd_data[0]) {
      case 1:
        balance -= 500;
        ++entities;
        break;
      case 2:
        balance += 100;
        --entities;
        break;
      case 6:
        balance -= 4000;
        if (!drop_roads && cmd.cmd_data.size() > 1) {
          roads.insert(cmd.cmd_data[1]);
        }
        break;
      case 9:
        return mf3::core::fail(mf3::core::Errc::NotFound);  // "factory missing"
      default:
        break;
    }
    if (corrupt) {
      balance += 7;
    }
    balance += std::exchange(skew, 0);
    for (const std::uint8_t b : cmd.cmd_data) {
      cmd_hash ^= b;
      cmd_hash *= 1099511628211ULL;
    }
    return {};
  }

  void freeze() override { frozen = true; }

  mf3::core::Result<void> begin_steps(std::uint64_t steps) override {
    requested = steps;
    wait = polls_per_step;
    return {};
  }

  bool steps_finished() const override {
    auto* self = const_cast<FakeGame*>(this);  // NOLINT: the fake advances on polling
    if (self->requested == 0) {
      return true;
    }
    if (self->wait > 0) {
      --self->wait;
      return false;
    }
    self->sim_steps += self->requested;
    self->balance += static_cast<std::int64_t>(self->requested) * 10;
    self->requested = 0;
    return true;
  }

  void show_sim_state(bool paused, std::uint8_t speed) override {
    shown.emplace_back(paused, speed);
  }

  void show_sim_state_at(mf3::core::Tick tick, bool paused, std::uint8_t speed) override {
    shown_at.push_back(ShownAt{.tick = tick, .paused = paused, .speed = speed});
    show_sim_state(paused, speed);
  }

  std::vector<mf3::core::SumEntry> sample(mf3::core::Tick) override {
    return {{.sum_id = kLaneFinance, .value = static_cast<std::uint64_t>(balance)},
            {.sum_id = kLaneEntities, .value = entities},
            {.sum_id = kLaneSimTick, .value = sim_steps}};
  }

  [[nodiscard]] bool same_world_as(const FakeGame& o) const {
    return sim_steps == o.sim_steps && balance == o.balance && entities == o.entities &&
           cmd_hash == o.cmd_hash && roads == o.roads;
  }
};

}  // namespace mf3::sync::test
