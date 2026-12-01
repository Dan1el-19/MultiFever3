#include "mf3/bridge/command_log.hpp"

#include <windows.h>

#include <array>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <safetyhook.hpp>
#include <string>

#include "mf3/bridge/command_capture.hpp"

namespace mf3::bridge {
namespace {

constexpr std::size_t kMaxPending = 256;
constexpr DWORD kCountsPeriodMs = 10'000;

// Never destroyed: the hook and the writer thread live as long as the process.
struct State {
  std::span<const std::byte> image;
  SinkFn sink = nullptr;
  safetyhook::MidHook hook;
  HANDLE wake = nullptr;

  std::mutex data;  // guards everything below up to `output`
  CommandSampler sampler;
  std::deque<std::unique_ptr<CommandSample>> pending;
  std::uint64_t dropped = 0;

  std::mutex output;  // one writer at a time
  std::uint64_t dumped_total = 0;
};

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

// Caller holds `output`.
void write_samples(State& state) {
  std::deque<std::unique_ptr<CommandSample>> batch;
  {
    const std::lock_guard lock(state.data);
    batch.swap(state.pending);
  }
  const auto base = reinterpret_cast<std::uint64_t>(state.image.data());
  for (const auto& sample : batch) {
    state.sink(format_sample(*sample, state.image, base, CommandSampler::kSamplesPerKey));
  }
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
  state.dumped_total = state.sampler.total();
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
        if (state.sampler.total() != state.dumped_total) write_counts(state);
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
