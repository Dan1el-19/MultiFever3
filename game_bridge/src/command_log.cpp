#include "mf3/bridge/command_log.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <safetyhook.hpp>
#include <string>

#include "mf3/bridge/alloc_probe.hpp"
#include "mf3/bridge/command_capture.hpp"
#include "mf3/bridge/determinism.hpp"
#include "mf3/bridge/determinism_hooks.hpp"
#include "mf3/bridge/event_queue.hpp"
#include "mf3/bridge/handshake_hashes.hpp"
#include "mf3/bridge/menu_tile_hook.hpp"
#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/probe_report.hpp"
#include "mf3/bridge/reseed.hpp"
#include "mf3/bridge/resync_bridge.hpp"
#include "mf3/bridge/sync_hook.hpp"

namespace mf3::bridge {
namespace {

constexpr std::size_t kMaxPending = 256;
constexpr DWORD kWriterPeriodMs = 100;
constexpr ULONGLONG kCountsPeriodMs = 60'000;
constexpr std::uint32_t kMaxReseedLines = 400;
constexpr std::uint64_t kSamplePeriod = 25;  // Update calls between two GameTime samples
constexpr std::uint64_t kMaxSamples = 100;
constexpr std::size_t kDrainBatch = 256;
constexpr ULONGLONG kProbePeriodMs = 10'000;  // GameTime probe: time between two summaries

// Never destroyed: the hooks and the writer thread live as long as the process.
//
// Threads. The hooks run on the game's threads and only (a) take a few values
// from registers and the stack, (b) put a LogEvent into `events`, (c) for Add,
// decide in a short critical section on `data` whether to keep a sample. They
// never write a file and never count anything but atomics. The writer thread
// does everything else; what it owns is guarded by `output`.
struct State {
  std::span<const std::byte> image;
  SinkFn sink = nullptr;
  safetyhook::MidHook hook;
  safetyhook::MidHook script_hook;
  safetyhook::MidHook update_hook;
  safetyhook::MidHook random_hook;
  std::array<safetyhook::MidHook, ReseedTargets::kMaxCallbacks> callback_hooks;
  safetyhook::MidHook random_draw_hook;
  safetyhook::MidHook random_seed_hook;
  safetyhook::MidHook game_time_hook;
  HANDLE wake = nullptr;
  EventQueue events;

  std::mutex data;  // sampler, pending, dropped: short sections, no I/O
  CommandSampler sampler;
  std::deque<std::unique_ptr<CommandSample>> pending;
  std::uint64_t dropped = 0;

  std::atomic<std::uint64_t> update_calls{0};  // calls of the script update so far
  std::atomic<std::uint32_t> last_update_tid{0};

  // The game's simulation counter (GameTime.updateCount), read natively. The
  // getter is set before the hooks are enabled and not changed afterwards. The
  // engine comes from the arguments of the script update, the entity of the
  // world's GameTime component from CGameTime::GameTimeChanged (-1: not known).
  using ComponentGetter = std::uint64_t (*)(std::uint64_t engine, std::uint32_t entity);
  ComponentGetter component_getter = nullptr;
  std::atomic<std::uint64_t> engine{0};
  std::atomic<std::int64_t> world_entity{-1};
  // updateCount as the last script update read it with its own engine (-1: not known). The
  // script callbacks use this number and never call the getter: the engine they could pass
  // is a remembered one, and after the world is left it is freed memory (nothing tells the
  // bridge that it went). A callback also runs on threads that must not touch the ECS.
  std::atomic<std::int64_t> update_count{-1};
  // The sync runtime reads the counter on the UI thread, where the component must not be
  // touched: the simulation thread publishes it here at every update (-1: not readable).
  std::atomic<bool> publish_counter{false};
  std::atomic<std::int64_t> published_updates{-1};
  // probe_gametime=1: the hooks also post what they read (GameTimeCall, GameTimeUpdate).
  std::atomic<bool> probe_time{false};
  std::atomic<std::int64_t> published_ticks{-1};

  // Reseeding. Atomics: written by the hooks (or the session), read by the writer.
  std::atomic<std::uint64_t> world_nonce{0};
  std::atomic<std::uint64_t> reseed_no_counter{0};  // counter unreadable: left unseeded
  std::atomic<std::uint64_t> reseed_callbacks{0};
  std::atomic<std::uint64_t> reseed_applied{0};
  std::atomic<std::uint64_t> reseed_refused{0};   // generator did not look as expected
  std::atomic<std::uint64_t> reseed_explicit{0};  // the callback seeded it itself
  std::atomic<std::uint64_t> reseed_unnamed{0};   // callback without a readable name
  std::atomic<std::uint64_t> reseed_stale{0};     // a draw after the callback had returned
  std::atomic<std::uint32_t> reseed_logged{0};

  std::mutex output;    // one writer at a time; guards what follows
  PairCounter scripts;  // (thread, script entity)
  PairCounter updates;  // (thread, 0): callers of the script update
  std::uint32_t last_update_thread = 0;
  std::uint64_t update_switches = 0;
  std::uint64_t dumped_total = 0;
  GameTimeProbe time_probe;  // the statistics of the GameTime probe
};

thread_local PendingSeed t_pending;

State* g_state = nullptr;

// ReadProcessMemory fails on unmapped or protected pages instead of faulting.
bool read_memory(std::uint64_t address, void* out, std::size_t size) noexcept {
  SIZE_T done = 0;
  return address != 0 &&
         ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size,
                           &done) != FALSE &&
         done == size;
}

// The stack of the calling thread at the entry of a hooked function: always mapped.
template <class T>
T stack_value(const safetyhook::Context& context, std::size_t offset) noexcept {
  T value{};
  std::memcpy(&value, reinterpret_cast<const void*>(context.rsp + offset), sizeof value);
  return value;
}

void post(State& state, const LogEvent& event) noexcept {
  if (state.events.push(event).wake) SetEvent(state.wake);
}

// Runs on the game thread at the entry of CommandList::Add.
void on_add(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    AddCall call{.list = context.rcx, .command = context.r8, .callback = context.r9};
    call.return_address = stack_value<std::uint64_t>(context, 0);
    // 5th argument: above the return address and the 32 byte shadow space.
    call.progress = stack_value<std::uint64_t>(context, 0x28);

    const auto base = reinterpret_cast<std::uint64_t>(state.image.data());
    const std::uint64_t offset = call.return_address - base;
    const std::uint32_t caller =
        offset < state.image.size() ? static_cast<std::uint32_t>(offset) : kOutsideImage;
    const std::uint8_t type = read_command_type(call.command, read_memory);

    std::uint64_t count = 0;
    std::uint64_t sequence = 0;
    {
      const std::lock_guard lock(state.data);
      count = state.sampler.record(caller, type);
      sequence = state.sampler.total();
    }
    if (count != 0 && count <= CommandSampler::kSamplesPerKey) {
      auto sample = std::make_unique<CommandSample>();
      sample->call = call;
      sample->sequence = sequence;
      sample->thread = GetCurrentThreadId();
      sample->caller_rva = caller;
      sample->sample = static_cast<std::uint32_t>(count);
      sample->type = type;
      capture_command(*sample, base, state.image.size(), read_memory);
      {
        const std::lock_guard lock(state.data);
        if (state.pending.size() < kMaxPending) {
          state.pending.push_back(std::move(sample));
        } else {
          ++state.dropped;
        }
      }
      SetEvent(state.wake);
    }
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
  }
  SetLastError(last_error);
}

// Entry of the function that runs one script (many threads, every tick).
void on_script_update(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  t_pending.pending = false;  // no callback of this thread can still be running
  os_time_leave_callback();
  // 5th and 6th arguments: the script entity and the resource name of the script.
  post(state, {.kind = EventKind::ScriptRun,
               .thread = GetCurrentThreadId(),
               .value = stack_value<std::uint32_t>(context, 0x28),
               .a = stack_value<std::uint64_t>(context, 0x30)});
}

// The getter of the game, guarded: with the engine pointer of a world that is gone it reads
// unmapped memory (in-game test of PR 19, 2026-12-02: the second load of a world in one
// process crashed with 0xc0000005 inside it). 0 = no component.
// SEH is available in MSVC and in clang for the MinGW target (CMake adds -fms-extensions there).
// In-game test of PR 19, 2026-12-03: the local llvm-mingw build without the guard crashed again
// on the second load of a world.
#if defined(_MSC_VER) || (defined(__clang__) && defined(__MINGW32__))
#if defined(_MSC_VER)
#define MF3_EXCEPTION_CODE() GetExceptionCode()
#else
#define MF3_EXCEPTION_CODE() __exception_code()
#endif
std::uint64_t call_component_getter_seh(State& state, std::uint64_t engine,
                                        std::uint32_t entity) noexcept {
  __try {
    return state.component_getter(engine, entity);
  } __except (MF3_EXCEPTION_CODE() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER
                                                                 : EXCEPTION_CONTINUE_SEARCH) {
    return 0;
  }
}
#else
std::uint64_t call_component_getter_seh(State& state, std::uint64_t engine,
                                        std::uint32_t entity) noexcept {
  return state.component_getter(engine, entity);
}
#endif

// A C++ exception from the getter (in-game test of PR 24, 2026-12-04: exit code 0xE06D7363 and
// __clang_call_terminate in the first seconds of a world, 2 of 6 loads) must not reach the
// noexcept callers: it would end the process. [HIPOTEZA] the getter throws for an entity that is
// not in the world yet; the type of the exception is not known.
std::uint64_t call_component_getter(State& state, std::uint64_t engine,
                                    std::uint32_t entity) noexcept {
  try {
    return call_component_getter_seh(state, engine, entity);
  } catch (...) {  // NOLINT: the game goes on, the counter is just unknown
    return 0;
  }
}

// The counters in the GameTime component of `entity` in `engine`; nothing when the pieces are
// not known yet or what is read does not look right.
std::optional<GameTimeCounters> read_game_time_of(State& state, std::uint64_t engine,
                                                  std::int64_t entity) noexcept {
  if (state.component_getter == nullptr || engine < 0x10000 || (engine & 7U) != 0 || entity < 0) {
    return std::nullopt;
  }
  const std::uint64_t component =
      call_component_getter(state, engine, static_cast<std::uint32_t>(entity));
  std::array<std::byte, kGameTimeSize> bytes{};
  if (!read_memory(component, bytes.data(), bytes.size())) return std::nullopt;
  return decode_game_time(bytes);
}

// The performance counter in microseconds, low 32 bits (it wraps after about 71 minutes; the
// probe only subtracts).
std::uint32_t now_us() noexcept {
  static const std::uint64_t frequency = [] {
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    return value.QuadPart > 0 ? static_cast<std::uint64_t>(value.QuadPart) : std::uint64_t{1};
  }();
  LARGE_INTEGER counter{};
  QueryPerformanceCounter(&counter);
  const auto ticks = static_cast<std::uint64_t>(counter.QuadPart);
  return static_cast<std::uint32_t>(ticks / frequency * 1'000'000U +
                                    ticks % frequency * 1'000'000U / frequency);
}

// tickCount in the low and updateCount in the high half; 0 where it could not be read.
std::uint64_t pack_counters(const std::optional<GameTimeCounters>& counters) noexcept {
  if (!counters) return 0;
  return static_cast<std::uint64_t>(static_cast<std::uint32_t>(counters->ticks)) |
         static_cast<std::uint64_t>(static_cast<std::uint32_t>(counters->updates)) << 32U;
}

// Entry of GameScriptSystem::Update (this, engine, ...).
void on_update(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  t_pending.pending = false;
  os_time_leave_callback();
  const std::uint64_t calls = state.update_calls.fetch_add(1) + 1;
  state.last_update_tid.store(static_cast<std::uint32_t>(GetCurrentThreadId()),
                              std::memory_order_release);
  post(state, {.kind = EventKind::Update, .thread = GetCurrentThreadId()});
  state.engine.store(context.rdx);
  if (sim_step_hook_active()) {
    const auto live_updates = sim_step_live_update_count();
    state.update_count.store(live_updates.value_or(-1), std::memory_order_release);
    if (live_updates && (state.probe_time.load(std::memory_order_relaxed) ||
                         (calls % kSamplePeriod == 0 && calls <= kSamplePeriod * kMaxSamples))) {
      const DWORD last_error = GetLastError();
      try {
        const std::optional<GameTimeCounters> counters =
            GameTimeCounters{.ticks = 0, .updates = static_cast<std::int32_t>(*live_updates)};
        if (state.probe_time.load(std::memory_order_relaxed)) {
          post(state, {.kind = EventKind::GameTimeUpdate,
                       .thread = GetCurrentThreadId(),
                       .value = 1U,
                       .extra = now_us(),
                       .a = pack_counters(counters),
                       .b = calls});
        }
        if (calls % kSamplePeriod == 0 && calls <= kSamplePeriod * kMaxSamples) {
          post(state, {.kind = EventKind::GameTimeSample,
                       .thread = GetCurrentThreadId(),
                       .value = 1U,
                       .extra = static_cast<std::uint32_t>(calls),
                       .a = 0,
                       .b = static_cast<std::uint64_t>(*live_updates)});
        }
      } catch (...) {  // NOLINT: a diagnostic must never take the game down
      }
      SetLastError(last_error);
    }
    return;
  }
  if (state.component_getter == nullptr) return;
  // The only place that calls the getter with the engine of the script update: it is the
  // argument of this very call, so it exists now. One read serves everything below.
  const DWORD last_error = GetLastError();
  const auto counters = read_game_time_of(state, context.rdx, state.world_entity.load());
  state.update_count.store(counters ? counters->updates : -1, std::memory_order_release);
  if (state.publish_counter.load(std::memory_order_relaxed)) {
    state.published_updates.store(counters ? counters->updates : -1, std::memory_order_release);
    state.published_ticks.store(counters ? counters->ticks : -1, std::memory_order_release);
  }
  try {
    if (state.probe_time.load(std::memory_order_relaxed)) {
      post(state, {.kind = EventKind::GameTimeUpdate,
                   .thread = GetCurrentThreadId(),
                   .value = counters ? 1U : 0U,
                   .extra = now_us(),
                   .a = pack_counters(counters),
                   .b = calls});
    }
    // A few samples for comparing the counter with what the scripts see.
    if (calls % kSamplePeriod == 0 && calls <= kSamplePeriod * kMaxSamples) {
      post(state, {.kind = EventKind::GameTimeSample,
                   .thread = GetCurrentThreadId(),
                   .value = counters ? 1U : 0U,
                   .extra = static_cast<std::uint32_t>(calls),
                   .a = counters ? static_cast<std::uint64_t>(counters->ticks) : 0,
                   .b = counters ? static_cast<std::uint64_t>(counters->updates) : 0});
    }
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
  }
  SetLastError(last_error);
}

// probe_gametime=1: what the hook reads at the entry of CGameTime::GameTimeChanged, with the
// engine pointer from the CGameTime itself (+8 [HIPOTEZA, the layout of the thin getters of
// GameTime]) instead of the one from the script update.
void probe_game_time_changed(State& state, std::uint64_t game_time, bool have_entity,
                             std::uint32_t entity) noexcept {
  std::uint64_t engine = 0;
  const bool have_engine = read_memory(game_time + 8, &engine, sizeof engine);
  std::optional<GameTimeCounters> counters;
  if (have_engine && have_entity) counters = read_game_time_of(state, engine, entity);
  const bool same_engine = have_engine && engine != 0 && engine == state.engine.load();
  post(state, {.kind = EventKind::GameTimeCall,
               .thread = GetCurrentThreadId(),
               .value = (counters ? 1U : 0U) | (same_engine ? 2U : 0U),
               .extra = now_us(),
               .a = pack_counters(counters),
               .b = engine,
               .c = game_time});
}

// Entry of CGameTime::GameTimeChanged: rcx is the CGameTime, whose field at +0x10
// points to the entity of the world. [UNVERIFIED IN GAME]
void on_game_time_changed(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    std::uint64_t pointer = 0;
    std::uint32_t entity = 0;
    const bool have_entity = read_memory(context.rcx + 0x10, &pointer, sizeof pointer) &&
                             read_memory(pointer, &entity, sizeof entity);
    if (have_entity && state.world_entity.exchange(entity) != static_cast<std::int64_t>(entity)) {
      post(state,
           {.kind = EventKind::GameTimeEntity, .thread = GetCurrentThreadId(), .value = entity});
    }
    if (state.probe_time.load(std::memory_order_relaxed)) {
      probe_game_time_changed(state, context.rcx, have_entity, entity);
    }
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
  }
  SetLastError(last_error);
}

// Entry of the function that installs math.random in a new Lua state.
void on_random_install(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  std::uint64_t lua_state = 0;
  read_memory(context.rcx, &lua_state, sizeof lua_state);
  post(state, {.kind = EventKind::LuaState,
               .thread = GetCurrentThreadId(),
               .a = context.rcx,
               .b = lua_state});
  SetLastError(last_error);
}

// Entry of the functions that run a script callback: rcx points to the call's
// arguments, whose second field is the script reference of the callback.
void on_script_callback(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    std::uint64_t reference = 0;
    read_memory(context.rcx + 8, &reference, sizeof reference);
    const std::string first = read_msvc_string(reference, read_memory);
    const std::string second = read_msvc_string(reference + 0x20, read_memory);
    state.reseed_callbacks.fetch_add(1);
    const std::optional<std::int64_t> updates = sim_step_hook_active()
                                                    ? sim_step_live_update_count()
                                                    : [&]() -> std::optional<std::int64_t> {
      const std::int64_t v = state.update_count.load(std::memory_order_acquire);
      return v >= 0 ? std::optional<std::int64_t>(v) : std::nullopt;
    }();
    if (first.empty() && second.empty()) {
      state.reseed_unnamed.fetch_add(1);
      t_pending = {};
      os_time_leave_callback();
    } else if (!updates || *updates < 0) {
      // No counter of the game: seeding by anything else (the number of script
      // updates of this process) would differ between instances.
      state.reseed_no_counter.fetch_add(1);
      t_pending = {};
      os_time_leave_callback();
    } else {
      const auto counter = static_cast<std::uint64_t>(*updates);
      t_pending = {.pending = true,
                   .seed = reseed_value(state.world_nonce.load(), first, second, counter),
                   .frame = context.rsp,
                   .return_address = stack_value<std::uint64_t>(context, 0)};
      // The os.* functions of the callback see the same counter as the generator.
      os_time_enter_callback(counter, t_pending.frame, t_pending.return_address);
      if (state.reseed_logged.fetch_add(1) < kMaxReseedLines) {
        post(state, {.kind = EventKind::ReseedCallback,
                     .thread = GetCurrentThreadId(),
                     .value = t_pending.seed,
                     .a = reference,
                     .b = counter});
      }
    }
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
    t_pending = {};
    os_time_leave_callback();
  }
  SetLastError(last_error);
}

// Writes the seeded state into the generator and checks what was written.
bool write_generator(std::uint64_t generator, std::uint32_t seed) noexcept {
  std::array<std::uint32_t, kMtWords> words{};
  mt19937_state(seed, words);
  const std::uint64_t fresh = kMtWords;
  SIZE_T done = 0;
  const HANDLE self = GetCurrentProcess();
  if (WriteProcessMemory(self, reinterpret_cast<void*>(generator), words.data(),
                         words.size() * sizeof(std::uint32_t), &done) == FALSE ||
      done != words.size() * sizeof(std::uint32_t) ||
      WriteProcessMemory(self, reinterpret_cast<void*>(generator + kMtIndexOffset), &fresh,
                         sizeof fresh, &done) == FALSE ||
      done != sizeof fresh) {
    return false;
  }
  std::array<std::uint32_t, kMtWords> back{};
  std::uint64_t position = 0;
  return read_memory(generator, back.data(), back.size() * sizeof(std::uint32_t)) &&
         read_memory(generator + kMtIndexOffset, &position, sizeof position) && back == words &&
         position == fresh;
}

// Entry of the math.random closure: rcx is the closure, whose second field
// points to the generator.
void on_random_draw(safetyhook::Context& context) noexcept {
  if (!t_pending.pending) return;
  const PendingSeed pending = t_pending;
  t_pending = {};  // a seed is used once
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    if (!pending_is_live(pending, context.rsp, read_memory)) {
      state.reseed_stale.fetch_add(1);
    } else {
      std::uint64_t generator = 0;
      std::uint64_t position = 0;
      std::uint32_t first_word = 0;
      const bool looks_valid =
          read_memory(context.rcx + 8, &generator, sizeof generator) && generator >= 0x10000 &&
          (generator & 7U) == 0 && read_memory(generator, &first_word, sizeof first_word) &&
          read_memory(generator + kMtIndexOffset, &position, sizeof position) &&
          generator_looks_valid(position, first_word);
      if (looks_valid && write_generator(generator, pending.seed)) {
        state.reseed_applied.fetch_add(1);
      } else {
        state.reseed_refused.fetch_add(1);
      }
    }
  } catch (...) {  // NOLINT: never take the game down
  }
  SetLastError(last_error);
}

// Entry of the math.randomseed closure: the script seeds the generator itself.
void on_random_seed(safetyhook::Context& /*context*/) noexcept {
  if (!t_pending.pending) return;
  t_pending = {};
  g_state->reseed_explicit.fetch_add(1);
}

void sink_line(State& state, const char* format, ...) noexcept {
  try {
    std::array<char, 512> text{};
    va_list args;
    va_start(args, format);
    const int size = std::vsnprintf(text.data(), text.size() - 1, format, args);
    va_end(args);
    if (size <= 0) return;
    state.sink(std::string(text.data()) + '\n');
  } catch (...) {  // NOLINT: diagnostics only
  }
}

// Caller holds `output`: feeds the statistics of the GameTime probe and writes what they say.
void handle_time_probe_event(State& state, const LogEvent& event) noexcept {
  try {
    const bool hook = event.kind == EventKind::GameTimeCall;
    GameTimeProbeSample sample{.thread = event.thread,
                               .time_us = event.extra,
                               .readable = (event.value & 1U) != 0,
                               .ticks = static_cast<std::int32_t>(event.a & 0xFFFFFFFFU),
                               .updates = static_cast<std::int32_t>(event.a >> 32U)};
    std::string text;
    if (hook) {
      sample.engine = event.b;
      sample.object = event.c;
      sample.engine_is_update_engine = (event.value & 2U) != 0;
      text = state.time_probe.on_hook(sample);
    } else {
      sample.update_calls = event.b;
      text = state.time_probe.on_update(sample);
    }
    if (!text.empty()) state.sink(text);
  } catch (...) {  // NOLINT: diagnostics only
  }
}

// Caller holds `output`. Counts, reads the strings and writes the lines.
void handle_event(State& state, const LogEvent& event) noexcept {
  switch (event.kind) {
    case EventKind::ScriptRun:
      if (state.scripts.record(event.thread, event.value) == 1) {
        const std::string name = read_msvc_string(event.a, read_memory);
        const std::string detail = read_msvc_string(event.a + 0x20, read_memory);
        sink_line(state, "script first tid=%u id=%d name=%s | %s", event.thread,
                  static_cast<std::int32_t>(event.value), name.c_str(), detail.c_str());
      }
      break;
    case EventKind::Update:
      if (state.updates.record(event.thread, 0) == 1) {
        sink_line(state, "update first tid=%u", event.thread);
      }
      if (state.last_update_thread != event.thread) ++state.update_switches;
      state.last_update_thread = event.thread;
      break;
    case EventKind::LuaState:
      sink_line(state, "luastate tid=%u wrapper=0x%llx state=0x%llx", event.thread,
                static_cast<unsigned long long>(event.a), static_cast<unsigned long long>(event.b));
      break;
    case EventKind::ReseedCallback: {
      const std::string first = read_msvc_string(event.a, read_memory);
      const std::string second = read_msvc_string(event.a + 0x20, read_memory);
      sink_line(state, "reseed pending tid=%u counter=%llu seed=0x%08x ref=%s | %s", event.thread,
                static_cast<unsigned long long>(event.b), event.value, first.c_str(),
                second.c_str());
      break;
    }
    case EventKind::GameTimeEntity:
      sink_line(state, "gametime entity=%u tid=%u", event.value, event.thread);
      break;
    case EventKind::GameTimeSample:
      sink_line(state, "gametime sample n=%u known=%u tickCount=%llu updateCount=%llu", event.extra,
                event.value, static_cast<unsigned long long>(event.a),
                static_cast<unsigned long long>(event.b));
      break;
    case EventKind::ReseedNonce:
      sink_line(state, "reseed nonce=%llu", static_cast<unsigned long long>(event.a));
      break;
    case EventKind::GameTimeCall:
    case EventKind::GameTimeUpdate:
      handle_time_probe_event(state, event);
      break;
  }
}

// Caller holds `output`.
void write_samples(State& state) {
  std::array<LogEvent, kDrainBatch> batch{};
  for (std::size_t count = state.events.drain(batch); count != 0;
       count = state.events.drain(batch)) {
    for (const LogEvent& event : std::span(batch).first(count)) handle_event(state, event);
  }
  std::deque<std::unique_ptr<CommandSample>> samples;
  {
    const std::lock_guard lock(state.data);
    samples.swap(state.pending);
  }
  const auto base = reinterpret_cast<std::uint64_t>(state.image.data());
  for (const auto& sample : samples) {
    state.sink(format_sample(*sample, state.image, base, CommandSampler::kSamplesPerKey));
  }
}

std::uint64_t counted_total(const State& state, const CommandSampler& sampler) noexcept {
  return sampler.total() + state.scripts.total() + state.updates.total() +
         state.reseed_callbacks.load();
}

// Caller holds `output` (and, if `sampler` is the state's, `data`). Allocation free.
void write_counts(State& state, const CommandSampler& sampler, std::uint64_t dropped) noexcept {
  std::array<char, 320> line{};
  const auto emit = [&](int size) {
    if (size > 0) state.sink({line.data(), static_cast<std::size_t>(size)});
  };
  emit(std::snprintf(line.data(), line.size(),
                     "counts total=%llu keys=%zu dropped=%llu events_dropped=%llu\n",
                     static_cast<unsigned long long>(sampler.total()), sampler.entries().size(),
                     static_cast<unsigned long long>(dropped),
                     static_cast<unsigned long long>(state.events.dropped())));
  for (const CommandSampler::Entry& entry : sampler.entries()) {
    emit(std::snprintf(line.data(), line.size(), "count caller=0x%x type=%u n=%llu\n", entry.caller,
                       unsigned{entry.type}, static_cast<unsigned long long>(entry.count)));
  }
  if (state.scripts.total() != 0) {
    emit(std::snprintf(line.data(), line.size(), "scripts total=%llu keys=%zu\n",
                       static_cast<unsigned long long>(state.scripts.total()),
                       state.scripts.entries().size()));
    for (const PairCounter::Entry& entry : state.scripts.entries()) {
      emit(std::snprintf(line.data(), line.size(), "scriptcount tid=%u id=%d n=%llu\n", entry.first,
                         static_cast<std::int32_t>(entry.second),
                         static_cast<unsigned long long>(entry.count)));
    }
  }
  if (state.updates.total() != 0) {
    emit(std::snprintf(line.data(), line.size(), "updates total=%llu switches=%llu\n",
                       static_cast<unsigned long long>(state.updates.total()),
                       static_cast<unsigned long long>(state.update_switches)));
    for (const PairCounter::Entry& entry : state.updates.entries()) {
      emit(std::snprintf(line.data(), line.size(), "updatecount tid=%u n=%llu\n", entry.first,
                         static_cast<unsigned long long>(entry.count)));
    }
  }
  if (state.reseed_callbacks.load() != 0) {
    emit(std::snprintf(
        line.data(), line.size(),
        "reseed callbacks=%llu applied=%llu refused=%llu explicit=%llu unnamed=%llu stale=%llu "
        "nocounter=%llu\n",
        static_cast<unsigned long long>(state.reseed_callbacks.load()),
        static_cast<unsigned long long>(state.reseed_applied.load()),
        static_cast<unsigned long long>(state.reseed_refused.load()),
        static_cast<unsigned long long>(state.reseed_explicit.load()),
        static_cast<unsigned long long>(state.reseed_unnamed.load()),
        static_cast<unsigned long long>(state.reseed_stale.load()),
        static_cast<unsigned long long>(state.reseed_no_counter.load())));
    const OsTimeCounts os = os_time_counts();
    emit(std::snprintf(
        line.data(), line.size(),
        "ostime clock=%llu time=%llu mktime=%llu zone=%llu local=%llu getenv=%llu outside=%llu "
        "failed=%llu\n",
        static_cast<unsigned long long>(os.clock), static_cast<unsigned long long>(os.time),
        static_cast<unsigned long long>(os.mktime), static_cast<unsigned long long>(os.zone),
        static_cast<unsigned long long>(os.local), static_cast<unsigned long long>(os.getenv),
        static_cast<unsigned long long>(os.outside), static_cast<unsigned long long>(os.failed)));
  }
  if (script_pool_hook_active()) {
    const ScriptPoolStats sp = script_pool_stats();
    emit(std::snprintf(line.data(), line.size(),
                       "det_script_pool branch_overrides=%llu count_overrides=%llu\n",
                       static_cast<unsigned long long>(sp.branch_overrides),
                       static_cast<unsigned long long>(sp.count_overrides)));
  }
  if (sim_step_hook_active()) {
    const SimStepStats ss = sim_step_stats();
    const SimStepWorldState ws = sim_step_world_state();
    emit(
        std::snprintf(line.data(), line.size(),
                      "det_sim_step gen=%llu stops=%llu steps=%llu speed_sim=%llu speed_other=%llu "
                      "read_fail=%llu\n",
                      static_cast<unsigned long long>(ws.world_generation),
                      static_cast<unsigned long long>(ws.world_stop_count),
                      static_cast<unsigned long long>(ss.step_calls),
                      static_cast<unsigned long long>(ss.get_speed_sim_calls),
                      static_cast<unsigned long long>(ss.get_speed_other_calls),
                      static_cast<unsigned long long>(ss.read_failures)));
  }
  if (auto* stepper = active_tick_stepper(); stepper != nullptr) {
    const mf3::sync::TickStepperStats ts = stepper->stats();
    const TickStepHookStats th = tick_step_hook_stats();
    // Three lines: the 320-byte buffer must hold each one whole.
    emit(std::snprintf(line.data(), line.size(),
                       "det_tick_step engaged=%d queued=%llu enq_ticks=%llu enq_steps=%llu "
                       "granted=%llu completed=%llu short=%llu resets=%llu orphaned=%llu\n",
                       stepper->engaged() ? 1 : 0, static_cast<unsigned long long>(ts.queued),
                       static_cast<unsigned long long>(ts.enqueued_ticks),
                       static_cast<unsigned long long>(ts.enqueued_steps),
                       static_cast<unsigned long long>(ts.granted_steps),
                       static_cast<unsigned long long>(ts.completed_steps),
                       static_cast<unsigned long long>(ts.short_batches),
                       static_cast<unsigned long long>(ts.resets),
                       static_cast<unsigned long long>(ts.orphaned)));
    emit(std::snprintf(
        line.data(), line.size(),
        "det_tick_step batches grant=%llu idle_ticks=%llu idle=%llu skipped=%llu hook_skipped=%llu "
        "first=%llu pass=%llu gate_waits=%llu swaps=%llu hook_swaps=%llu decided=%llu\n",
        static_cast<unsigned long long>(ts.granting_batches),
        static_cast<unsigned long long>(ts.idle_ticks),
        static_cast<unsigned long long>(ts.idle_grants),
        static_cast<unsigned long long>(ts.skipped_batches),
        static_cast<unsigned long long>(th.skipped_batches),
        static_cast<unsigned long long>(th.first_batches),
        static_cast<unsigned long long>(ts.passthrough_batches),
        static_cast<unsigned long long>(ts.gate_waits), static_cast<unsigned long long>(ts.swaps),
        static_cast<unsigned long long>(th.swaps), static_cast<unsigned long long>(th.overrides)));
    emit(std::snprintf(line.data(), line.size(),
                       "det_tick_step hooks tick_count_reads=%llu gui_frame_pins=%llu "
                       "adds_off_thread=%llu\n",
                       static_cast<unsigned long long>(th.tick_count_reads),
                       static_cast<unsigned long long>(th.gui_frame_pins),
                       static_cast<unsigned long long>(th.adds_off_thread)));
  }
  if (free_id_sort_hook_active()) {
    const FreeIdSortStats fi = free_id_sort_stats();
    emit(std::snprintf(line.data(), line.size(),
                       "det_free_id_sort calls=%llu sorted_batches=%llu sorted_ids=%llu\n",
                       static_cast<unsigned long long>(fi.insert_calls),
                       static_cast<unsigned long long>(fi.sorted_batches),
                       static_cast<unsigned long long>(fi.sorted_ids)));
  }
  if (get_local_time_hook_active()) {
    const GetLocalTimeStats gl = get_local_time_stats();
    emit(std::snprintf(
        line.data(), line.size(), "det_getlocaltime applied=%llu outside=%llu nocounter=%llu\n",
        static_cast<unsigned long long>(gl.applied), static_cast<unsigned long long>(gl.outside),
        static_cast<unsigned long long>(gl.no_counter)));
  }
  state.dumped_total = counted_total(state, sampler);
}

// Caller holds `output`: the counts of the sampler are copied, the file is written
// without holding `data`.
void write_counts_now(State& state) {
  const auto sampler = std::make_unique<CommandSampler>();
  std::uint64_t dropped = 0;
  {
    const std::lock_guard lock(state.data);
    *sampler = state.sampler;
    dropped = state.dropped;
  }
  write_counts(state, *sampler, dropped);
}

DWORD WINAPI writer(void* /*unused*/) {
  State& state = *g_state;
  ULONGLONG last_counts = GetTickCount64();
  ULONGLONG last_probe = last_counts;
  for (;;) {
    WaitForSingleObject(state.wake, kWriterPeriodMs);
    try {
      const std::lock_guard output(state.output);
      write_samples(state);
      if (state.probe_time.load(std::memory_order_relaxed) &&
          GetTickCount64() - last_probe >= kProbePeriodMs) {
        last_probe = GetTickCount64();
        const std::string text = state.time_probe.take_summary();
        if (!text.empty()) state.sink(text);
      }
      if (GetTickCount64() - last_counts >= kCountsPeriodMs) {
        last_counts = GetTickCount64();
        std::uint64_t sampled = 0;
        {
          const std::lock_guard lock(state.data);
          sampled = state.sampler.total();
        }
        if (sampled + state.scripts.total() + state.updates.total() +
                state.reseed_callbacks.load() !=
            state.dumped_total) {
          write_counts_now(state);
        }
      }
    } catch (...) {  // NOLINT: keep logging after a failed block
    }
  }
}

void report(LogFn log, const char* part, core::Errc error, const char* what) noexcept {
  const auto reason = core::to_string(error);
  std::array<char, 256> line{};
  std::snprintf(line.data(), line.size(), "%s DISABLED: %s (%.*s)", part, what,
                static_cast<int>(reason.size()), reason.data());
  log(line.data());
}

// The shared state and the writer thread; created by the first part that is switched on.
State* ensure_state(std::span<std::byte> image, SinkFn sink) noexcept {
  if (g_state != nullptr) return g_state;
  try {
    auto state = std::make_unique<State>();
    state->image = image;
    state->sink = sink;
    state->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (state->wake == nullptr) return nullptr;
    State* raw = state.release();
    // Published before any hook exists. Not freed on later errors: the writer
    // thread may already hold it.
    g_state = raw;
    const HANDLE thread = CreateThread(nullptr, 0, writer, nullptr, 0, nullptr);
    if (thread == nullptr) {
      g_state = nullptr;
      CloseHandle(raw->wake);
      delete raw;  // NOLINT: no thread was started
      return nullptr;
    }
    CloseHandle(thread);
    return raw;
  } catch (...) {
    return nullptr;
  }
}

void on_sim_step_world_stopped() noexcept {
  State* state = g_state;
  if (state == nullptr) return;
  state->update_count.store(-1, std::memory_order_release);
  state->published_updates.store(-1, std::memory_order_release);
  state->published_ticks.store(-1, std::memory_order_release);
}

bool is_script_update_thread() noexcept {
  if (sim_step_hook_active()) return sim_step_is_simulation_thread();
  const State* state = g_state;
  if (state == nullptr) return false;
  const std::uint32_t tid = state->last_update_tid.load(std::memory_order_acquire);
  return tid != 0 && static_cast<std::uint32_t>(GetCurrentThreadId()) == tid;
}

std::optional<std::int64_t> latest_update_count_for_getlocaltime() noexcept {
  if (sim_step_hook_active()) return sim_step_live_update_count();
  const State* state = g_state;
  if (state == nullptr) return std::nullopt;
  if (const std::int64_t value = state->update_count.load(std::memory_order_acquire); value >= 0) {
    return value;
  }
  if (const std::int64_t value = state->published_updates.load(std::memory_order_acquire);
      value >= 0) {
    return value;
  }
  return std::nullopt;
}

template <class Target, class Fn>
safetyhook::MidHook make_hook(Target target, Fn fn, bool& failed) {
  auto hook = safetyhook::MidHook::create(target, fn, safetyhook::MidHook::StartDisabled);
  if (!hook) {
    failed = true;
    return {};
  }
  return std::move(*hook);
}

}  // namespace

core::Result<CommandAddTargets> activate_command_log(std::span<std::byte> image, LogFn log,
                                                     SinkFn sink) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    report(log, "command log", error, what);
    return core::fail(error);
  };
  try {
    if (g_state != nullptr && g_state->hook) return stop(core::Errc::BadValue, "already active");
    const char* step = "image";
    const auto targets =
        resolve_command_list_add(image, reinterpret_cast<std::uint64_t>(image.data()), &step);
    if (!targets) return stop(targets.error(), step);

    State* state = ensure_state(image, sink);
    if (state == nullptr) return stop(core::Errc::BadValue, "writer thread");
    auto hook = safetyhook::MidHook::create(image.data() + targets->add_rva, on_add,
                                            safetyhook::MidHook::StartDisabled);
    if (!hook) return stop(core::Errc::BadValue, "hook could not be created");
    state->hook = std::move(*hook);
    if (!state->hook.enable()) {
      state->hook = safetyhook::MidHook{};
      return stop(core::Errc::BadValue, "hook could not be enabled");
    }
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "command log active: CommandList::Add rva=0x%x lambda rva=0x%x callers=%u",
                  targets->add_rva, targets->lambda_rva, targets->callers);
    log(line.data());
    return targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

core::Result<ScriptTargets> activate_script_log(std::span<std::byte> image, LogFn log,
                                                bool with_events) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    report(log, "script log", error, what);
    return core::fail(error);
  };
  try {
    if (g_state == nullptr || g_state->update_hook) {
      return stop(core::Errc::BadValue, "needs the shared state, once");
    }
    const char* step = "image";
    const auto targets = resolve_script_targets(image, &step);
    if (!targets) return stop(targets.error(), step);
    State& state = *g_state;
    bool failed = false;
    auto update = make_hook(image.data() + targets->update_rva, on_update, failed);
    safetyhook::MidHook script;
    safetyhook::MidHook random;
    if (with_events) {
      script = make_hook(image.data() + targets->script_update_rva, on_script_update, failed);
      random = make_hook(image.data() + targets->random_install_rva, on_random_install, failed);
    }
    if (failed) return stop(core::Errc::BadValue, "hooks could not be created");
    state.update_hook = std::move(update);
    state.script_hook = std::move(script);
    state.random_hook = std::move(random);
    // All or nothing: a hook that cannot be enabled takes the others down again.
    const bool enabled = state.update_hook.enable().has_value() &&
                         (!with_events || (state.script_hook.enable().has_value() &&
                                           state.random_hook.enable().has_value()));
    if (!enabled) {
      state.update_hook = safetyhook::MidHook{};
      state.script_hook = safetyhook::MidHook{};
      state.random_hook = safetyhook::MidHook{};
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "script log active (%s): Update rva=0x%x script update rva=0x%x random install "
                  "rva=0x%x",
                  with_events ? "events" : "update counter only", targets->update_rva,
                  targets->script_update_rva, targets->random_install_rva);
    log(line.data());
    return targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

core::Result<ReseedTargets> activate_reseed(std::span<std::byte> image, LogFn log,
                                            const ScriptTargets& scripts, std::uint64_t world_nonce,
                                            const BuildFingerprint& expected_build) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    report(log, "reseed", error, what);
    return core::fail(error);
  };
  try {
    if (g_state == nullptr || !g_state->update_hook || g_state->random_draw_hook) {
      return stop(core::Errc::BadValue, "needs the script update hook, once");
    }
    // The generator layout is hard coded: write only on the build it was checked on.
    if (!matches_build(image, expected_build)) {
      return stop(core::Errc::BadValue, "game build is not the one the layouts were checked on");
    }
    State& state = *g_state;
    const auto base = reinterpret_cast<std::uint64_t>(image.data());
    const char* step = "image";
    const auto targets = resolve_reseed_targets(image, base, scripts, &step);
    if (!targets) return stop(targets.error(), step);

    bool failed = false;
    std::array<safetyhook::MidHook, ReseedTargets::kMaxCallbacks> callbacks;
    for (std::uint32_t i = 0; i < targets->callback_count; ++i) {
      callbacks[i] = make_hook(image.data() + targets->callbacks[i], on_script_callback, failed);
    }
    auto draw = make_hook(image.data() + targets->random_call_rva, on_random_draw, failed);
    auto seed = make_hook(image.data() + targets->random_seed_call_rva, on_random_seed, failed);
    const bool use_sim_step = sim_step_hook_active();
    std::optional<GameTimeTargets> game_time;
    safetyhook::MidHook game_time_hook;
    if (!use_sim_step) {
      // The simulation counter of the game is required: the number of script updates
      // of this process is no substitute (it differs between instances).
      const char* time_step = "image";
      auto resolved_gt = resolve_game_time_targets(image, &time_step);
      if (!resolved_gt) return stop(resolved_gt.error(), time_step);
      game_time = *resolved_gt;
      game_time_hook =
          make_hook(image.data() + game_time->changed_rva, on_game_time_changed, failed);
    }
    if (failed) return stop(core::Errc::BadValue, "hooks could not be created");

    state.world_nonce.store(world_nonce);
    state.world_entity.store(-1);
    state.component_getter =
        use_sim_step
            ? nullptr
            : reinterpret_cast<State::ComponentGetter>(image.data() + game_time->getter_rva);
    state.callback_hooks = std::move(callbacks);
    state.random_draw_hook = std::move(draw);
    state.random_seed_hook = std::move(seed);
    state.game_time_hook = std::move(game_time_hook);
    // The closures first: a pending seed is only ever consumed by them.
    bool enabled =
        state.random_draw_hook.enable().has_value() && state.random_seed_hook.enable().has_value();
    for (std::uint32_t i = 0; enabled && i < targets->callback_count; ++i) {
      enabled = state.callback_hooks[i].enable().has_value();
    }
    if (!use_sim_step) {
      enabled = enabled && state.game_time_hook.enable().has_value();
    }
    const auto rollback = [&state] {
      // All or nothing: no partly reseeded game.
      state.callback_hooks = std::array<safetyhook::MidHook, ReseedTargets::kMaxCallbacks>{};
      state.random_draw_hook = safetyhook::MidHook{};
      state.random_seed_hook = safetyhook::MidHook{};
      state.game_time_hook = safetyhook::MidHook{};
      state.component_getter = nullptr;
    };
    if (!enabled) {
      rollback();
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    // The os.* functions of the scripts (time, clock, date, getenv) are part of the same
    // deterministic world: a game with a seeded generator but real clocks is not.
    if (const auto os_time = activate_os_time(image, log, expected_build); !os_time) {
      rollback();
      return stop(os_time.error(), "deterministic os functions");
    }
    std::array<char, 400> line{};
    if (use_sim_step) {
      std::snprintf(line.data(), line.size(),
                    "reseed ACTIVE: %u callbacks, math.random call rva=0x%x randomseed call "
                    "rva=0x%x nonce=%llu counter=GameSim::Step/CGameTime::GetUpdateCount",
                    targets->callback_count, targets->random_call_rva,
                    targets->random_seed_call_rva, static_cast<unsigned long long>(world_nonce));
    } else {
      std::snprintf(line.data(), line.size(),
                    "reseed ACTIVE: %u callbacks, math.random call rva=0x%x randomseed call "
                    "rva=0x%x nonce=%llu counter=GameTime.updateCount (GameTimeChanged rva=0x%x "
                    "getter rva=0x%x)",
                    targets->callback_count, targets->random_call_rva,
                    targets->random_seed_call_rva, static_cast<unsigned long long>(world_nonce),
                    game_time->changed_rva, game_time->getter_rva);
    }
    log(line.data());
    return targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

core::Result<GameTimeTargets> activate_game_time_counter(
    std::span<std::byte> image, LogFn log, const BuildFingerprint& expected_build) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    report(log, "game time counter", error, what);
    return core::fail(error);
  };
  try {
    if (g_state == nullptr || !g_state->update_hook || g_state->game_time_hook ||
        g_state->component_getter != nullptr) {
      return stop(core::Errc::BadValue, "needs the script update hook, once, without reseed");
    }
    // The component layout is hard coded: read it only on the build it was checked on.
    if (!matches_build(image, expected_build)) {
      return stop(core::Errc::BadValue, "game build is not the one the layouts were checked on");
    }
    State& state = *g_state;
    const char* step = "image";
    const auto game_time = resolve_game_time_targets(image, &step);
    if (!game_time) return stop(game_time.error(), step);
    bool failed = false;
    auto hook = make_hook(image.data() + game_time->changed_rva, on_game_time_changed, failed);
    if (failed) return stop(core::Errc::BadValue, "hook could not be created");
    state.world_entity.store(-1);
    state.component_getter =
        reinterpret_cast<State::ComponentGetter>(image.data() + game_time->getter_rva);
    state.game_time_hook = std::move(hook);
    if (!state.game_time_hook.enable()) {
      state.game_time_hook = safetyhook::MidHook{};
      state.component_getter = nullptr;
      return stop(core::Errc::BadValue, "hook could not be enabled");
    }
    state.published_updates.store(-1);
    state.published_ticks.store(-1);
    state.publish_counter.store(true);
    std::array<char, 200> line{};
    std::snprintf(line.data(), line.size(),
                  "game time counter ACTIVE: GameTimeChanged rva=0x%x getter rva=0x%x",
                  game_time->changed_rva, game_time->getter_rva);
    log(line.data());
    return *game_time;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

bool activate_gametime_probe(LogFn log) noexcept {
  State* state = g_state;
  if (state == nullptr || !state->update_hook ||
      (!sim_step_hook_active() && (!state->game_time_hook || state->component_getter == nullptr))) {
    log("gametime probe DISABLED: needs the script update hook and the GameTime counter hooks");
    return false;
  }
  state->probe_time.store(true, std::memory_order_release);
  log("gametime probe ACTIVE: logs GameTimeChanged and Update calls and a summary every 10 s "
      "(docs/testing/probes_alloc_gametime.md)");
  return true;
}

bool published_update_count_available() noexcept {
  if (sim_step_hook_active()) return true;
  const State* state = g_state;
  return state != nullptr && state->publish_counter.load() && state->component_getter != nullptr;
}

std::optional<std::int64_t> published_update_count() noexcept {
  if (sim_step_hook_active()) return sim_step_published_update_count();
  const State* state = g_state;
  if (state == nullptr || !state->publish_counter.load(std::memory_order_relaxed)) {
    return std::nullopt;
  }
  const std::int64_t value = state->published_updates.load(std::memory_order_acquire);
  if (value < 0) return std::nullopt;
  return value;
}

PublishedWorldState published_world_state() noexcept {
  PublishedWorldState out;
  const State* state = g_state;
  if (state != nullptr) {
    out.update_calls = state->update_calls.load(std::memory_order_acquire);
  }
  if (sim_step_hook_active()) {
    const SimStepWorldState sim = sim_step_world_state();
    out.available = sim.available;
    out.update_count = sim.update_count;
    out.update_calls = sim.step_calls;
    out.has_world_lifecycle = sim.available;
    out.world_active = sim.world_active;
    out.world_generation = sim.world_generation;
    out.world_stop_count = sim.world_stop_count;
    return out;
  }
  if (state == nullptr || !state->publish_counter.load(std::memory_order_acquire) ||
      state->component_getter == nullptr) {
    return out;
  }
  out.available = true;
  const std::int64_t updates = state->published_updates.load(std::memory_order_acquire);
  if (updates >= 0) out.update_count = updates;
  const std::int64_t ticks = state->published_ticks.load(std::memory_order_acquire);
  if (ticks >= 0) out.tick_count = ticks;
  const std::int64_t entity = state->world_entity.load(std::memory_order_acquire);
  if (entity >= 0) out.world_entity = entity;
  return out;
}

void publish_update_count() noexcept {
  if (g_state != nullptr) g_state->publish_counter.store(true);
}

bool set_reseed_world_nonce(std::uint64_t nonce) noexcept {
  State* state = g_state;
  if (state == nullptr || !state->random_draw_hook) return false;
  state->world_nonce.store(nonce);
  // A new world: the entity of its GameTime component is learned again and nothing of the
  // previous one is used for seeding until its first script update has read the counter.
  state->world_entity.store(-1);
  state->update_count.store(-1, std::memory_order_release);
  post(*state, {.kind = EventKind::ReseedNonce, .a = nonce});
  return true;
}

void activate_extras(std::span<std::byte> image, LogFn log, SinkFn sink,
                     const BridgeConfig& config) noexcept {
  if (!config.any()) return;
  const bool sync = config.sync != SyncMode::Off;
  if (config.log_commands && !sync) {
    static_cast<void>(activate_command_log(image, log, sink));
  } else if (ensure_state(image, sink) == nullptr) {
    log("diagnostics DISABLED: writer thread");
    return;
  } else if (config.log_commands) {
    log("log_commands ignored: with sync the sync detour owns CommandList::Add");
  }
  if (config.probe_alloc) static_cast<void>(activate_alloc_probe(image, log));

  const auto fail_det = [&](const char* hook_name, const char* step, core::Errc err) {
    record_host_join_block(hook_name, step, err);
    const auto reason = core::to_string(err);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "FAIL-CLOSED: %s failed at %s (%.*s); Host/Join blocked", hook_name, step,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
  };

  const auto rollback_det_fail_closed = [&] {
    deactivate_menu_tile_hook();
    deactivate_os_getenv_ipc();
    deactivate_get_local_time_hook();
    deactivate_free_id_sort_hook();
    deactivate_tick_step_hook();
    deactivate_sim_step_hook();
    deactivate_script_pool_hook();
    deactivate_os_time();
    if (g_state != nullptr) {
      g_state->callback_hooks = std::array<safetyhook::MidHook, ReseedTargets::kMaxCallbacks>{};
      g_state->random_draw_hook = safetyhook::MidHook{};
      g_state->random_seed_hook = safetyhook::MidHook{};
      g_state->game_time_hook = safetyhook::MidHook{};
      g_state->update_hook = safetyhook::MidHook{};
      g_state->script_hook = safetyhook::MidHook{};
      g_state->random_hook = safetyhook::MidHook{};
      g_state->component_getter = nullptr;
      g_state->publish_counter.store(false, std::memory_order_release);
    }
    if (config.resync_provider) {
      static_cast<void>(activate_resync_bridge(image, log, kBuild40444, {}, config.resync_debug));
    }
    if (config.sync == SyncMode::Host || config.sync == SyncMode::Join ||
        config.sync == SyncMode::Menu) {
      static_cast<void>(activate_sync(image, log, config));
    } else if (sync) {
      log("FAIL-CLOSED: skipping sync loopback after determinism hook failure");
    }
  };

  bool det_failed = false;
  bool menu_tile_ok = false;
  bool det_script_pool_ok = false;
  bool det_sim_step_ok = false;
  bool det_tick_step_ok = false;
  bool det_free_id_sort_ok = false;
  bool det_getlocaltime_ok = false;
  bool script_update_ok = false;
  bool reseed_ok = false;
  bool game_time_counter_ok = false;

  if (config.menu_tile || config.probe_menu) {
    const MenuTileHookMode mode = config.menu_tile ? (config.probe_menu ? MenuTileHookMode::ProbeM4
                                                                        : MenuTileHookMode::Inject)
                                                   : MenuTileHookMode::ProbeM3;
    const bool strict_menu = mode == MenuTileHookMode::Inject;
    const auto ipc_res = activate_os_getenv_ipc(image, log, kBuild40444);
    if (!ipc_res && strict_menu) {
      fail_det("menu_tile", "os_getenv_ipc", ipc_res.error());
      det_failed = true;
    } else {
      const char* step = "image";
      if (const auto res = activate_menu_tile_hook(image, log, mode, &step)) {
        if (strict_menu) menu_tile_ok = true;
      } else if (strict_menu) {
        fail_det("menu_tile", step, res.error());
        det_failed = true;
      }
    }
  }

  if (config.det_script_pool) {
    const char* step = "image";
    if (const auto res = activate_script_pool_hook(image, log, 0U, &step)) {
      det_script_pool_ok = true;
    } else {
      fail_det("det_script_pool", step, res.error());
      det_failed = true;
    }
  }
  if (config.det_sim_step) {
    const char* step = "image";
    if (const auto res = activate_sim_step_hook(image, log, &step)) {
      set_sim_step_world_stopped_callback(on_sim_step_world_stopped);
      det_sim_step_ok = true;
      if (config.det_tick_step) {
        // D-161: per-tick stepping drives hook 2's GetSpeed override; fail-closed like the rest.
        const char* tick_step = "image";
        TickCountProbe tick_probe;
        const auto tick_targets = resolve_tick_step_targets(image, &tick_step, &tick_probe);
        if (!tick_targets) {
          // The GetTickCount candidates, so a failed run names what the resolver saw.
          const std::string probe_line =
              "det_tick_step GetTickCount probe: " + describe_tick_count_probe(tick_probe);
          log(probe_line.c_str());
          fail_det("det_tick_step", tick_step, tick_targets.error());
          det_failed = true;
        } else if (const auto tick_res = activate_tick_step_hook(
                       image, log, *tick_targets, config.tick_step_max_per_batch, &tick_step)) {
          det_tick_step_ok = true;
        } else {
          fail_det("det_tick_step", tick_step, tick_res.error());
          det_failed = true;
        }
      }
    } else {
      fail_det("det_sim_step", step, res.error());
      det_failed = true;
    }
  } else if (config.det_tick_step) {
    fail_det("det_tick_step", "det_sim_step=1 required", core::Errc::BadValue);
    det_failed = true;
  }
  if (config.det_free_id_sort) {
    const char* step = "image";
    if (const auto res = activate_free_id_sort_hook(image, log, &step)) {
      det_free_id_sort_ok = true;
    } else {
      fail_det("det_free_id_sort", step, res.error());
      det_failed = true;
    }
  }

  if (det_failed) {
    rollback_det_fail_closed();
    return;
  }

  const bool need_script_log = config.log_scripts || config.reseed || config.probe_gametime ||
                               ((sync || config.det_getlocaltime) && !sim_step_hook_active());
  if (need_script_log) {
    const auto scripts = activate_script_log(image, log, config.log_scripts);
    if (scripts) {
      script_update_ok = true;
      if (config.reseed) {
        // Standalone the nonce is 0; a session sets the real one with set_reseed_world_nonce.
        if (activate_reseed(image, log, *scripts, 0)) {
          reseed_ok = true;
        } else if (config.det_getlocaltime && !sim_step_hook_active()) {
          fail_det("det_getlocaltime", "reseed_counter", core::Errc::NotFound);
          det_failed = true;
        }
        if (sync && reseed_ok) publish_update_count();
      } else if (!sim_step_hook_active() &&
                 (sync || config.probe_gametime || config.det_getlocaltime)) {
        if (const auto gt = activate_game_time_counter(image, log)) {
          game_time_counter_ok = true;
        } else if (config.det_getlocaltime) {
          fail_det("det_getlocaltime", "game_time_counter", gt.error());
          det_failed = true;
        }
      }
      if (!det_failed && config.probe_gametime) static_cast<void>(activate_gametime_probe(log));
    } else {
      if (config.det_getlocaltime && !sim_step_hook_active()) {
        fail_det("det_getlocaltime", "script_update", scripts.error());
        rollback_det_fail_closed();
        return;
      }
      if ((config.lua_bridge || config.resync_provider) && !sync) {
        // Standalone lua_bridge=1 / resync_provider=1 do not depend on script_log.
        if (config.lua_bridge) {
          static_cast<void>(
              activate_lua_bridge(image, log, kBuild40444, lua_bridge_config_from(config)));
        }
        if (config.resync_provider) {
          static_cast<void>(
              activate_resync_bridge(image, log, kBuild40444, {}, config.resync_debug));
        }
      }
      if (menu_tile_ok) note_active_hook("menu_tile");
      if (det_script_pool_ok) note_active_hook("det_script_pool");
      if (det_sim_step_ok) note_active_hook("det_sim_step");
      if (det_tick_step_ok) note_active_hook("det_tick_step");
      if (det_free_id_sort_ok) note_active_hook("det_free_id_sort");
      return;
    }
  }

  if (det_failed) {
    rollback_det_fail_closed();
    return;
  }

  if (config.det_getlocaltime) {
    const char* step = "image";
    if (const auto res = activate_get_local_time_hook(image, log, is_script_update_thread,
                                                      latest_update_count_for_getlocaltime,
                                                      /*with_localtime_utc=*/true, &step)) {
      det_getlocaltime_ok = true;
      if (!config.det_script_pool) {
        log("det_getlocaltime INFO: det_script_pool is off; script updates run on worker pool "
            "threads");
      }
    } else {
      fail_det("det_getlocaltime", step, res.error());
      rollback_det_fail_closed();
      return;
    }
  }

  // The hook ids of the handshake (hook_set_sha256): registered only after all requested hooks
  // succeed so failed fail-closed attempts never leave partial entries.
  if (menu_tile_ok) note_active_hook("menu_tile");
  if (det_script_pool_ok) note_active_hook("det_script_pool");
  if (det_sim_step_ok) note_active_hook("det_sim_step");
  if (det_tick_step_ok) note_active_hook("det_tick_step");
  if (det_free_id_sort_ok) note_active_hook("det_free_id_sort");
  if (script_update_ok) note_active_hook("script_update");
  if (reseed_ok) {
    note_active_hook("reseed");
    note_active_hook("os_time");
  }
  if (game_time_counter_ok) note_active_hook("game_time_counter");
  if (det_getlocaltime_ok) note_active_hook("det_getlocaltime");

  if (config.lua_bridge &&
      activate_lua_bridge(image, log, kBuild40444, lua_bridge_config_from(config))) {
    note_active_hook("lua_bridge");
  }
  if (config.resync_provider &&
      activate_resync_bridge(image, log, kBuild40444, {}, config.resync_debug)) {
    note_active_hook("resync_bridge");
  }
  if (sync) static_cast<void>(activate_sync(image, log, config));
}

void flush_command_log() noexcept {
  if (g_state == nullptr) return;
  try {
    const std::lock_guard output(g_state->output);
    write_samples(*g_state);
    if (g_state->probe_time.load(std::memory_order_relaxed)) {
      const std::string text = g_state->time_probe.take_summary();
      if (!text.empty()) g_state->sink(text);
    }
    write_counts_now(*g_state);
  } catch (...) {  // NOLINT: diagnostics only
  }
}

void dump_command_counts_at_exit() noexcept {
  if (g_state == nullptr) return;
  const std::unique_lock output(g_state->output, std::try_to_lock);
  const std::unique_lock data(g_state->data, std::try_to_lock);
  if (output.owns_lock() && data.owns_lock()) {
    write_counts(*g_state, g_state->sampler, g_state->dropped);
  }
}

}  // namespace mf3::bridge
