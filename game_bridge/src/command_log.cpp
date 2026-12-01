#include "mf3/bridge/command_log.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <safetyhook.hpp>
#include <string>

#include "mf3/bridge/command_capture.hpp"
#include "mf3/bridge/reseed.hpp"

namespace mf3::bridge {
namespace {

constexpr std::size_t kMaxPending = 256;
constexpr DWORD kCountsPeriodMs = 10'000;

// Never destroyed: the hook and the writer thread live as long as the process.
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
  HANDLE wake = nullptr;

  std::mutex data;  // guards everything below up to `output`
  CommandSampler sampler;
  std::deque<std::unique_ptr<CommandSample>> pending;
  std::deque<std::string> lines;  // finished text lines of the script hooks
  std::uint64_t dropped = 0;
  PairCounter scripts;  // (thread, script entity)
  PairCounter updates;  // (thread, 0): callers of the script update
  std::uint32_t last_update_thread = 0;
  std::uint64_t update_switches = 0;

  std::atomic<std::uint64_t> update_calls{0};  // calls of the script update so far

  // Reseeding. The counters are only read for the dump.
  std::uint64_t world_nonce = 0;
  std::atomic<std::uint64_t> reseed_callbacks{0};
  std::atomic<std::uint64_t> reseed_applied{0};
  std::atomic<std::uint64_t> reseed_refused{0};   // generator did not look as expected
  std::atomic<std::uint64_t> reseed_explicit{0};  // the callback seeded it itself
  std::atomic<std::uint64_t> reseed_unnamed{0};   // callback without a readable name
  std::atomic<std::uint32_t> reseed_logged{0};

  std::mutex output;  // one writer at a time
  std::uint64_t dumped_total = 0;
};

// What the next draw of this thread has to be seeded with, if anything.
struct PendingSeed {
  bool pending = false;
  std::uint32_t seed = 0;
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

// Runs on the game thread at the entry of CommandList::Add.
void on_add(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    AddCall call{.list = context.rcx, .command = context.r8, .callback = context.r9};
    read_memory(context.rsp, &call.return_address, sizeof call.return_address);
    // 5th argument: above the return address and the 32 byte shadow space.
    read_memory(context.rsp + 0x28, &call.progress, sizeof call.progress);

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

void queue_line(State& state, const char* format, ...) noexcept;

// Entry of the function that runs one script (many threads, every tick).
void on_script_update(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    const std::uint32_t thread = GetCurrentThreadId();
    std::uint32_t script = 0;
    std::uint64_t key = 0;
    // 5th and 6th arguments: the script entity and the resource name of the script.
    read_memory(context.rsp + 0x28, &script, sizeof script);
    read_memory(context.rsp + 0x30, &key, sizeof key);
    std::uint64_t count = 0;
    {
      const std::lock_guard lock(state.data);
      count = state.scripts.record(thread, script);
    }
    if (count == 1) {
      const std::string name = read_msvc_string(key, read_memory);
      const std::string detail = read_msvc_string(key + 0x20, read_memory);
      queue_line(state, "script first tid=%u id=%d name=%s | %s", thread,
                 static_cast<std::int32_t>(script), name.c_str(), detail.c_str());
    }
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
  }
  SetLastError(last_error);
}

// Entry of GameScriptSystem::Update.
void on_update(safetyhook::Context& /*context*/) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    state.update_calls.fetch_add(1);
    const std::uint32_t thread = GetCurrentThreadId();
    std::uint64_t count = 0;
    {
      const std::lock_guard lock(state.data);
      count = state.updates.record(thread, 0);
      if (state.last_update_thread != thread) ++state.update_switches;
      state.last_update_thread = thread;
    }
    if (count == 1) queue_line(state, "update first tid=%u", thread);
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
  }
  SetLastError(last_error);
}

// Entry of the function that installs math.random in a new Lua state.
void on_random_install(safetyhook::Context& context) noexcept {
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    std::uint64_t lua_state = 0;
    read_memory(context.rcx, &lua_state, sizeof lua_state);
    queue_line(state, "luastate tid=%u wrapper=0x%llx state=0x%llx", GetCurrentThreadId(),
               static_cast<unsigned long long>(context.rcx),
               static_cast<unsigned long long>(lua_state));
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
  }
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
    if (first.empty() && second.empty()) {
      state.reseed_unnamed.fetch_add(1);
      t_pending.pending = false;
    } else {
      const std::uint64_t counter = state.update_calls.load();
      t_pending = {.pending = true,
                   .seed = reseed_value(state.world_nonce, first, second, counter)};
      if (state.reseed_logged.fetch_add(1) < 400) {
        queue_line(state, "reseed pending tid=%u counter=%llu seed=0x%08x ref=%s | %s",
                   GetCurrentThreadId(), static_cast<unsigned long long>(counter), t_pending.seed,
                   first.c_str(), second.c_str());
      }
    }
  } catch (...) {  // NOLINT: a diagnostic must never take the game down
    t_pending.pending = false;
  }
  SetLastError(last_error);
}

// Entry of the math.random closure: rcx is the closure, whose second field
// points to the generator.
void on_random_draw(safetyhook::Context& context) noexcept {
  if (!t_pending.pending) return;
  t_pending.pending = false;
  State& state = *g_state;
  const DWORD last_error = GetLastError();
  try {
    std::uint64_t generator = 0;
    std::uint64_t position = 0;
    const bool looks_valid = read_memory(context.rcx + 8, &generator, sizeof generator) &&
                             generator >= 0x10000 && (generator & 7U) == 0 &&
                             read_memory(generator + kMtIndexOffset, &position, sizeof position) &&
                             position <= kMtWords;
    if (!looks_valid) {
      state.reseed_refused.fetch_add(1);
    } else {
      std::array<std::uint32_t, kMtWords> words{};
      mt19937_state(t_pending.seed, words);
      const std::uint64_t fresh = kMtWords;
      SIZE_T done = 0;
      const HANDLE self = GetCurrentProcess();
      if (WriteProcessMemory(self, reinterpret_cast<void*>(generator), words.data(),
                             words.size() * sizeof(std::uint32_t), &done) != FALSE &&
          WriteProcessMemory(self, reinterpret_cast<void*>(generator + kMtIndexOffset), &fresh,
                             sizeof fresh, &done) != FALSE) {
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
  t_pending.pending = false;
  g_state->reseed_explicit.fetch_add(1);
}

void queue_line(State& state, const char* format, ...) noexcept {
  try {
    std::array<char, 512> text{};
    va_list args;
    va_start(args, format);
    const int size = std::vsnprintf(text.data(), text.size() - 1, format, args);
    va_end(args);
    if (size <= 0) return;
    {
      const std::lock_guard lock(state.data);
      if (state.lines.size() < kMaxPending) state.lines.emplace_back(text.data());
    }
    SetEvent(state.wake);
  } catch (...) {  // NOLINT: diagnostics only
  }
}

// Caller holds `output`.
void write_samples(State& state) {
  std::deque<std::unique_ptr<CommandSample>> batch;
  std::deque<std::string> lines;
  {
    const std::lock_guard lock(state.data);
    batch.swap(state.pending);
    lines.swap(state.lines);
  }
  const auto base = reinterpret_cast<std::uint64_t>(state.image.data());
  for (const auto& sample : batch) {
    state.sink(format_sample(*sample, state.image, base, CommandSampler::kSamplesPerKey));
  }
  for (const std::string& line : lines) state.sink(line + '\n');
}

// Caller holds `output` and `data`. Allocation free.
void write_counts(State& state) noexcept {
  std::array<char, 128> line{};
  const auto emit = [&](int size) {
    if (size > 0) state.sink({line.data(), static_cast<std::size_t>(size)});
  };
  emit(std::snprintf(line.data(), line.size(), "counts total=%llu keys=%zu dropped=%llu\n",
                     static_cast<unsigned long long>(state.sampler.total()),
                     state.sampler.entries().size(),
                     static_cast<unsigned long long>(state.dropped)));
  for (const CommandSampler::Entry& entry : state.sampler.entries()) {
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
        "reseed callbacks=%llu applied=%llu refused=%llu explicit=%llu unnamed=%llu\n",
        static_cast<unsigned long long>(state.reseed_callbacks.load()),
        static_cast<unsigned long long>(state.reseed_applied.load()),
        static_cast<unsigned long long>(state.reseed_refused.load()),
        static_cast<unsigned long long>(state.reseed_explicit.load()),
        static_cast<unsigned long long>(state.reseed_unnamed.load())));
  }
  state.dumped_total = state.sampler.total() + state.scripts.total() + state.updates.total() +
                       state.reseed_callbacks.load();
}

DWORD WINAPI writer(void* /*unused*/) {
  State& state = *g_state;
  ULONGLONG last_counts = GetTickCount64();
  for (;;) {
    WaitForSingleObject(state.wake, kCountsPeriodMs);
    try {
      const std::lock_guard output(state.output);
      write_samples(state);
      if (GetTickCount64() - last_counts >= kCountsPeriodMs) {
        const std::lock_guard data(state.data);
        const std::uint64_t total = state.sampler.total() + state.scripts.total() +
                                    state.updates.total() + state.reseed_callbacks.load();
        if (total != state.dumped_total) write_counts(state);
        last_counts = GetTickCount64();
      }
    } catch (...) {  // NOLINT: keep logging after a failed block
    }
  }
}

core::Result<CommandAddTargets> disabled(LogFn log, core::Errc error, const char* what) noexcept {
  const auto reason = core::to_string(error);
  std::array<char, 256> line{};
  std::snprintf(line.data(), line.size(), "command log DISABLED: %s (%.*s)", what,
                static_cast<int>(reason.size()), reason.data());
  log(line.data());
  return core::fail(error);
}

}  // namespace

core::Result<CommandAddTargets> activate_command_log(std::span<std::byte> image, LogFn log,
                                                     SinkFn sink) noexcept {
  try {
    if (g_state != nullptr) return disabled(log, core::Errc::BadValue, "already active");
    const char* step = "image";
    const auto targets =
        resolve_command_list_add(image, reinterpret_cast<std::uint64_t>(image.data()), &step);
    if (!targets) return disabled(log, targets.error(), step);

    auto state = std::make_unique<State>();
    state->image = image;
    state->sink = sink;
    state->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (state->wake == nullptr) return disabled(log, core::Errc::BadValue, "event");
    auto hook = safetyhook::MidHook::create(image.data() + targets->add_rva, on_add,
                                            safetyhook::MidHook::StartDisabled);
    if (!hook) return disabled(log, core::Errc::BadValue, "hook could not be created");
    state->hook = std::move(*hook);

    // Published before the first call of the detour. Not freed on later errors:
    // the writer thread may already hold it.
    g_state = state.release();
    const HANDLE thread = CreateThread(nullptr, 0, writer, nullptr, 0, nullptr);
    if (thread == nullptr) return disabled(log, core::Errc::BadValue, "writer thread");
    CloseHandle(thread);
    if (!g_state->hook.enable()) {
      return disabled(log, core::Errc::BadValue, "hook could not be enabled");
    }
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "command log active: CommandList::Add rva=0x%x lambda rva=0x%x callers=%u",
                  targets->add_rva, targets->lambda_rva, targets->callers);
    log(line.data());
    return targets;
  } catch (...) {
    return disabled(log, core::Errc::BadValue, "unexpected exception");
  }
}

core::Result<ScriptTargets> activate_script_log(std::span<std::byte> image, LogFn log) noexcept {
  const auto disabled_scripts = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "script log DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };
  try {
    if (g_state == nullptr || g_state->script_hook) {
      return disabled_scripts(core::Errc::BadValue, "needs the command log, once");
    }
    const char* step = "image";
    const auto targets = resolve_script_targets(image, &step);
    if (!targets) return disabled_scripts(targets.error(), step);
    State& state = *g_state;
    auto script = safetyhook::MidHook::create(image.data() + targets->script_update_rva,
                                              on_script_update, safetyhook::MidHook::StartDisabled);
    auto update = safetyhook::MidHook::create(image.data() + targets->update_rva, on_update,
                                              safetyhook::MidHook::StartDisabled);
    auto random =
        safetyhook::MidHook::create(image.data() + targets->random_install_rva, on_random_install,
                                    safetyhook::MidHook::StartDisabled);
    if (!script || !update || !random) {
      return disabled_scripts(core::Errc::BadValue, "hooks could not be created");
    }
    state.script_hook = std::move(*script);
    state.update_hook = std::move(*update);
    state.random_hook = std::move(*random);
    if (!state.script_hook.enable() || !state.update_hook.enable() || !state.random_hook.enable()) {
      return disabled_scripts(core::Errc::BadValue, "hooks could not be enabled");
    }
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "script log active: Update rva=0x%x script update rva=0x%x random install "
                  "rva=0x%x",
                  targets->update_rva, targets->script_update_rva, targets->random_install_rva);
    log(line.data());
    return targets;
  } catch (...) {
    return disabled_scripts(core::Errc::BadValue, "unexpected exception");
  }
}

core::Result<ReseedTargets> activate_reseed(std::span<std::byte> image, LogFn log,
                                            std::uint64_t world_nonce) noexcept {
  const auto disabled_reseed = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "reseed DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };
  try {
    if (g_state == nullptr || !g_state->update_hook || g_state->random_draw_hook) {
      return disabled_reseed(core::Errc::BadValue, "needs the script log, once");
    }
    State& state = *g_state;
    const auto base = reinterpret_cast<std::uint64_t>(image.data());
    const auto scripts = resolve_script_targets(image);
    if (!scripts) return disabled_reseed(scripts.error(), "script targets");
    const char* step = "image";
    const auto targets = resolve_reseed_targets(image, base, *scripts, &step);
    if (!targets) return disabled_reseed(targets.error(), step);

    std::array<safetyhook::MidHook, ReseedTargets::kMaxCallbacks> callbacks;
    for (std::uint32_t i = 0; i < targets->callback_count; ++i) {
      auto hook =
          safetyhook::MidHook::create(image.data() + targets->callbacks[i], on_script_callback,
                                      safetyhook::MidHook::StartDisabled);
      if (!hook) return disabled_reseed(core::Errc::BadValue, "callback hook could not be created");
      callbacks[i] = std::move(*hook);
    }
    auto draw = safetyhook::MidHook::create(image.data() + targets->random_call_rva, on_random_draw,
                                            safetyhook::MidHook::StartDisabled);
    auto seed = safetyhook::MidHook::create(image.data() + targets->random_seed_call_rva,
                                            on_random_seed, safetyhook::MidHook::StartDisabled);
    if (!draw || !seed) return disabled_reseed(core::Errc::BadValue, "closure hooks");

    state.world_nonce = world_nonce;
    state.callback_hooks = std::move(callbacks);
    state.random_draw_hook = std::move(*draw);
    state.random_seed_hook = std::move(*seed);
    // The closures first: a pending seed is only ever consumed by them.
    bool enabled =
        state.random_draw_hook.enable().has_value() && state.random_seed_hook.enable().has_value();
    for (std::uint32_t i = 0; enabled && i < targets->callback_count; ++i) {
      enabled = state.callback_hooks[i].enable().has_value();
    }
    if (!enabled) return disabled_reseed(core::Errc::BadValue, "hooks could not be enabled");
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "reseed ACTIVE: %u callbacks, math.random call rva=0x%x randomseed call rva=0x%x "
                  "nonce=%llu",
                  targets->callback_count, targets->random_call_rva, targets->random_seed_call_rva,
                  static_cast<unsigned long long>(world_nonce));
    log(line.data());
    return targets;
  } catch (...) {
    return disabled_reseed(core::Errc::BadValue, "unexpected exception");
  }
}

void flush_command_log() noexcept {
  if (g_state == nullptr) return;
  try {
    const std::lock_guard output(g_state->output);
    write_samples(*g_state);
    const std::lock_guard data(g_state->data);
    write_counts(*g_state);
  } catch (...) {  // NOLINT: diagnostics only
  }
}

void dump_command_counts_at_exit() noexcept {
  if (g_state == nullptr) return;
  const std::unique_lock output(g_state->output, std::try_to_lock);
  const std::unique_lock data(g_state->data, std::try_to_lock);
  if (output.owns_lock() && data.owns_lock()) write_counts(*g_state);
}

}  // namespace mf3::bridge
