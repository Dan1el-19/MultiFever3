// TickStepper (D-161): the per-tick step budget between the session's pump and the game's
// Simulation Thread, and a two-peer model of the game's batch loop
// (docs/re_notes/loop_state_ptr_40444.md §1.3) that checks that every command of tick T is applied
// after exactly the updates of the ticks before T, whatever the interleaving of the threads.

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <vector>

#include "mf3/sync/tick_pacing.hpp"
#include "mf3/sync/tick_stepper.hpp"

namespace {

using mf3::core::Errc;
using mf3::core::Tick;
using mf3::sync::StepGrant;
using mf3::sync::TickStepper;
using mf3::sync::TickStepperConfig;

}  // namespace

TEST_CASE("TickStepper: not engaged passes the game's speed through", "[tick_stepper]") {
  TickStepper stepper;
  CHECK_FALSE(stepper.engaged());
  const StepGrant g = stepper.grant(4);
  CHECK(g.steps == 4);
  CHECK_FALSE(g.from_budget);
  CHECK(stepper.sim_replay_allowed(123));
  const auto queued = stepper.enqueue(1, 2);
  REQUIRE_FALSE(queued);
  CHECK(queued.error() == Errc::BadValue);
  CHECK(stepper.stats().passthrough_batches == 1);
}

TEST_CASE("TickStepper: engaged without an eligible tick skips GameSim::Step", "[tick_stepper]") {
  TickStepper stepper;
  stepper.engage();
  const StepGrant g = stepper.grant(2);
  CHECK(g.steps == 0);
  CHECK(g.from_budget);
  CHECK_FALSE(g.run);
  CHECK(stepper.all_granted());
  CHECK_FALSE(stepper.sim_replay_allowed(0));
  CHECK(stepper.stats().skipped_batches == 1);
}

TEST_CASE("TickStepper: a tick without steps runs exactly one pause step", "[tick_stepper]") {
  TickStepper stepper;
  stepper.engage();
  REQUIRE(stepper.enqueue(4, 0));
  CHECK_FALSE(stepper.all_granted());
  stepper.note_swap();
  CHECK_FALSE(stepper.grant(1).run);  // held until released
  CHECK(stepper.release() == 1);
  CHECK_FALSE(stepper.grant(1).run);  // the running batch is older than the tick's commands
  stepper.note_swap();
  const StepGrant g = stepper.grant(1);
  CHECK(g.run);
  CHECK(g.from_budget);
  CHECK(g.steps == 0);
  CHECK(g.tick == 4);
  CHECK(stepper.all_granted());
  CHECK(stepper.sim_replay_allowed(4));
  CHECK_FALSE(stepper.grant(1).run);  // one pause step per tick, never more
  const auto stats = stepper.stats();
  CHECK(stats.idle_ticks == 1);
  CHECK(stats.idle_grants == 1);
  CHECK(stats.granted_steps == 0);
}

TEST_CASE("TickStepper: a tick is granted only after a swap that follows its release",
          "[tick_stepper]") {
  TickStepper stepper;
  stepper.engage();
  REQUIRE(stepper.enqueue(7, 3));
  // Held: not released yet, so even after a swap no steps.
  stepper.note_swap();
  CHECK(stepper.grant(1).steps == 0);
  CHECK_FALSE(stepper.all_granted());
  CHECK(stepper.release() == 1);
  // The batch that is running (swap 1) must not take it: its commands reach swap 2.
  CHECK(stepper.grant(1).steps == 0);
  stepper.note_swap();
  const StepGrant g = stepper.grant(1);
  CHECK(g.steps == 3);
  CHECK(g.tick == 7);
  CHECK(stepper.all_granted());
  CHECK(stepper.sim_replay_allowed(7));
  CHECK_FALSE(stepper.sim_replay_allowed(8));
  stepper.complete(g.steps, 100, 103);
  const auto stats = stepper.stats();
  CHECK(stats.granted_steps == 3);
  CHECK(stats.completed_steps == 3);
  CHECK(stats.short_batches == 0);
}

TEST_CASE("TickStepper: a tick above the batch cap spans batches, never two ticks per batch",
          "[tick_stepper]") {
  TickStepper stepper(TickStepperConfig{.max_steps_per_batch = 4});
  stepper.engage();
  REQUIRE(stepper.enqueue(1, 10));
  stepper.release();
  stepper.note_swap();
  CHECK(stepper.grant(1).steps == 4);
  CHECK_FALSE(stepper.all_granted());
  CHECK(stepper.grant(1).steps == 4);
  CHECK(stepper.grant(1).steps == 2);
  CHECK(stepper.all_granted());
  REQUIRE(stepper.enqueue(2, 1));
  stepper.release();
  CHECK(stepper.grant(1).steps == 0);  // swap 1 is older than tick 2's commands
}

TEST_CASE("TickStepper: the gate holds a tick until its replays are added", "[tick_stepper]") {
  TickStepper stepper;
  stepper.engage();
  REQUIRE(stepper.enqueue(5, 1));
  bool settled = false;
  const auto gate = [&](Tick) { return settled; };
  CHECK(stepper.release(gate) == 0);
  stepper.note_swap();
  CHECK(stepper.grant(1).steps == 0);
  settled = true;
  CHECK(stepper.release(gate) == 1);
  stepper.note_swap();
  CHECK(stepper.grant(1).steps == 1);
  CHECK(stepper.stats().gate_waits == 1);
}

TEST_CASE("TickStepper: enqueue checks order, size and range", "[tick_stepper]") {
  TickStepper stepper(TickStepperConfig{.max_queued = 3});
  stepper.engage();
  REQUIRE(stepper.enqueue(1, 1));
  CHECK(stepper.enqueue(1, 1).error() == Errc::OutOfOrder);
  REQUIRE(stepper.enqueue(2, 0));  // a paused tick queues its pause step
  CHECK(stepper.stats().queued == 2);
  REQUIRE(stepper.enqueue(3, 1));
  CHECK(stepper.enqueue(4, 1).error() == Errc::TooLarge);
  CHECK(stepper.enqueue(5, std::uint64_t{1} << 40).error() == Errc::BadValue);
}

TEST_CASE("TickStepper: reset and disengage drop the queue", "[tick_stepper]") {
  TickStepper stepper;
  stepper.engage();
  REQUIRE(stepper.enqueue(1, 2));
  stepper.release();
  stepper.reset();
  CHECK(stepper.engaged());
  CHECK(stepper.all_granted());
  stepper.note_swap();
  CHECK(stepper.grant(1).steps == 0);
  REQUIRE(stepper.enqueue(1, 2));  // a new epoch may count from any tick again
  stepper.disengage();
  CHECK(stepper.all_granted());
  CHECK(stepper.grant(3).steps == 3);
}

TEST_CASE("TickStepper: a silent pump hands the world back to the game", "[tick_stepper]") {
  TickStepper stepper(TickStepperConfig{.orphan_batches = 3});
  stepper.engage();
  for (int i = 0; i < 3; ++i) {
    CHECK(stepper.grant(1).steps == 0);
  }
  stepper.note_alive();
  for (int i = 0; i < 4; ++i) {
    CHECK(stepper.grant(1).steps == 0);
  }
  const StepGrant g = stepper.grant(2);
  CHECK_FALSE(g.from_budget);
  CHECK(g.steps == 2);
  CHECK_FALSE(stepper.engaged());
  CHECK(stepper.stats().orphaned == 1);
}

TEST_CASE("TickStepper: short batches are counted", "[tick_stepper]") {
  TickStepper stepper;
  stepper.engage();
  stepper.complete(2, 10, 11);
  stepper.complete(2, -1, 11);  // unreadable counter: ignored
  CHECK(stepper.stats().short_batches == 1);
  CHECK(stepper.stats().completed_steps == 1);
}

// ---------------------------------------------------------------------------------------------
// Two-peer model of the game loop
// ---------------------------------------------------------------------------------------------

namespace {

struct ScriptTick {
  bool paused = false;
  std::uint8_t speed = 1;
  std::vector<int> local_cmds;  // added by the pump at the start of the tick
  std::vector<int> gui_cmds;    // remote builds: added later by the GUI replay (Add)
  std::vector<int> sim_cmds;    // remote commands: replayed inside the script update
};

struct Applied {
  int cmd = 0;
  std::int64_t updates = 0;  // updates completed before the command took effect
  bool operator==(const Applied&) const = default;
};

// One game instance: Main Thread (pump, GUI replay, Sync) and Simulation Thread (batches),
// interleaved by a seeded random scheduler. Commands only take effect at the start of a batch
// (swapped by Sync) or inside the script update of a step (sim replays), as in build 40444.
class ModelPeer {
 public:
  ModelPeer(std::vector<ScriptTick> script, std::uint32_t seed, bool use_gate,
            mf3::sync::TickMapConfig map = {})
      : script_(std::move(script)),
        rng_(seed),
        use_gate_(use_gate),
        map_(map),
        stepper_(TickStepperConfig{.max_steps_per_batch = 3}) {
    stepper_.engage();
  }

  void run() {
    std::uniform_int_distribution<int> pick(0, 3);
    for (int guard = 0; guard < 200000 && !done(); ++guard) {
      switch (pick(rng_)) {
        case 0:
          pump();
          break;
        case 1:
          gui_replay();
          break;
        case 2:
          sync();
          break;
        default:
          batch();
          break;
      }
    }
  }

  [[nodiscard]] bool done() const {
    return next_tick_ >= script_.size() && stepper_.all_granted() && pending_.empty() &&
           swapped_.empty() && gui_queue_.empty() && sim_queue_.empty() && !sim_ready_;
  }
  [[nodiscard]] const std::map<int, std::int64_t>& applied() const { return applied_; }
  [[nodiscard]] std::int64_t updates() const { return updates_; }
  // GameTime.tickCount of the model: +1 per pause step and per update, as GameSim::Step does.
  [[nodiscard]] std::int64_t tick_count() const { return tick_count_; }
  [[nodiscard]] std::int64_t pause_steps() const { return pause_steps_; }

 private:
  struct Job {
    Tick tick = 0;
    int cmd = 0;
  };

  void pump() {
    stepper_.note_alive();
    if (stepping_) {
      stepper_.release(gate());
      if (!stepper_.all_granted()) return;
      stepping_ = false;
    }
    if (next_tick_ >= script_.size()) return;
    const Tick tick = next_tick_ + 1;
    const ScriptTick& t = script_[next_tick_++];
    for (int c : t.local_cmds) pending_.push_back(c);
    for (int c : t.gui_cmds) gui_queue_.push_back(Job{.tick = tick, .cmd = c});
    // While the world is paused the bridge replays every remote command through the GUI role
    // (CommandList::Add), as LuaBridge::poll_replay does.
    auto& remote = t.paused ? gui_queue_ : sim_queue_;
    for (int c : t.sim_cmds) remote.push_back(Job{.tick = tick, .cmd = c});
    // Every tick is queued, a paused one as its single pause step.
    const std::uint64_t steps = mf3::sync::steps_for_tick(map_, t.paused, t.speed);
    REQUIRE(stepper_.enqueue(tick, steps));
    stepper_.release(gate());
    stepping_ = true;
  }

  [[nodiscard]] std::function<bool(Tick)> gate() {
    if (!use_gate_) return {};
    return [this](Tick tick) {
      for (const Job& j : gui_queue_) {
        if (j.tick <= tick) return false;
      }
      return true;
    };
  }

  void gui_replay() {
    if (gui_queue_.empty()) return;
    pending_.push_back(gui_queue_.front().cmd);  // CommandList::Add inside a replay scope
    gui_queue_.erase(gui_queue_.begin());
  }

  void sync() {
    if (sim_ready_) return;  // the simulation has not finished its batch: Sync returns false
    swapped_.insert(swapped_.end(), pending_.begin(), pending_.end());
    pending_.clear();
    stepper_.note_swap();
    sim_ready_ = true;
  }

  void script_update() {
    for (auto it = sim_queue_.begin(); it != sim_queue_.end();) {
      if (stepper_.sim_replay_allowed(it->tick)) {
        applied_[it->cmd] = updates_;
        it = sim_queue_.erase(it);
      } else {
        ++it;
      }
    }
  }

  void batch() {
    if (!sim_ready_) return;
    for (int c : swapped_) applied_[c] = updates_;
    swapped_.clear();
    const StepGrant g = stepper_.grant(1);
    if (!g.run) {  // no eligible tick: GameSim::Step is skipped
      sim_ready_ = false;
      return;
    }
    if (g.steps == 0) {
      script_update();  // pause path: tickCount + 1, GameScriptSystem::Update(0, 0.0f)
      ++tick_count_;
      ++pause_steps_;
    }
    const std::int64_t before = updates_;
    for (std::int32_t i = 0; i < g.steps; ++i) {
      script_update();
      ++updates_;
      ++tick_count_;
    }
    stepper_.complete(g.steps, before, updates_);
    sim_ready_ = false;
  }

  std::vector<ScriptTick> script_;
  std::mt19937 rng_;
  bool use_gate_;
  mf3::sync::TickMapConfig map_;
  TickStepper stepper_;
  std::size_t next_tick_ = 0;
  bool stepping_ = false;
  std::vector<int> pending_;
  std::vector<int> swapped_;
  std::vector<Job> gui_queue_;
  std::vector<Job> sim_queue_;
  bool sim_ready_ = false;
  std::int64_t updates_ = 0;
  std::int64_t tick_count_ = 0;
  std::int64_t pause_steps_ = 0;
  std::map<int, std::int64_t> applied_;
};

std::vector<ScriptTick> make_script(std::uint32_t seed, int ticks) {
  std::mt19937 rng(seed);
  std::uniform_int_distribution<int> roll(0, 9);
  std::vector<ScriptTick> out;
  int next_cmd = 1;
  for (int i = 0; i < ticks; ++i) {
    ScriptTick t;
    t.paused = roll(rng) == 0;
    t.speed = static_cast<std::uint8_t>(1U << (roll(rng) % 3));  // 1, 2 or 4
    if (roll(rng) < 4) t.local_cmds.push_back(next_cmd++);
    if (roll(rng) < 2) t.gui_cmds.push_back(next_cmd++);
    if (roll(rng) < 3) t.sim_cmds.push_back(next_cmd++);
    out.push_back(std::move(t));
  }
  return out;
}

// Updates that precede every tick: the position at which its commands must take effect.
std::map<int, std::int64_t> expected_positions(const std::vector<ScriptTick>& script,
                                               mf3::sync::TickMapConfig map) {
  std::map<int, std::int64_t> out;
  std::int64_t updates = 0;
  for (const ScriptTick& t : script) {
    for (int c : t.local_cmds) out[c] = updates;
    for (int c : t.gui_cmds) out[c] = updates;
    for (int c : t.sim_cmds) out[c] = updates;
    updates += static_cast<std::int64_t>(mf3::sync::steps_for_tick(map, t.paused, t.speed));
  }
  return out;
}

}  // namespace

TEST_CASE("TickStepper two-peer model: commands land at the same update on every peer",
          "[tick_stepper][two_peer]") {
  const mf3::sync::TickMapConfig map{.steps_per_tick_1x = 2};
  for (std::uint32_t script_seed = 1; script_seed <= 20; ++script_seed) {
    const auto script = make_script(script_seed, 60);
    const auto expected = expected_positions(script, map);
    ModelPeer host(script, script_seed * 7919U, /*use_gate=*/true, map);
    ModelPeer join(script, script_seed * 104729U + 13U, /*use_gate=*/true, map);
    host.run();
    join.run();
    REQUIRE(host.done());
    REQUIRE(join.done());
    CHECK(host.applied() == expected);
    CHECK(join.applied() == expected);
    CHECK(host.updates() == join.updates());
    // The pause path ran once per paused tick on both peers, so tickCount agrees as well.
    std::int64_t paused = 0;
    for (const ScriptTick& t : script) paused += t.paused ? 1 : 0;
    CHECK(host.pause_steps() == paused);
    CHECK(join.pause_steps() == paused);
    CHECK(host.tick_count() == join.tick_count());
  }
}

TEST_CASE("TickStepper two-peer model: without the replay gate builds can land late",
          "[tick_stepper][two_peer]") {
  // The gate is what keeps a build that the GUI replays late in front of its tick's steps: with
  // it switched off, at least one interleaving applies a build after an update of its tick.
  const mf3::sync::TickMapConfig map{.steps_per_tick_1x = 1};
  bool misplaced = false;
  for (std::uint32_t seed = 1; seed <= 40 && !misplaced; ++seed) {
    const auto script = make_script(seed, 60);
    ModelPeer peer(script, seed * 31U, /*use_gate=*/false, map);
    peer.run();
    REQUIRE(peer.done());
    misplaced = peer.applied() != expected_positions(script, map);
  }
  CHECK(misplaced);
}
