#include "mf3/bridge/alloc_probe.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>

#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/probe_report.hpp"

namespace mf3::bridge {
namespace {

// A MSVC x64 std::string as the game's wrapper passes it (see os_hooks.cpp).
struct MsvcString {
  std::uint8_t buffer[16];
  std::uint64_t size;
  std::uint64_t capacity;
};
static_assert(sizeof(MsvcString) == 32);

// The game's getenv wrapper: the result string through a hidden pointer (rcx), the name
// as a const std::string* (rdx). [STAT] build 40444, PR 19 in-game test.
using Wrapper = void* (*)(MsvcString* result, const MsvcString* name);
using PutEnv = int (*)(const char* name, const char* value);  // _putenv_s
using GetHeapHandle = std::intptr_t (*)();                    // _get_heap_handle

constexpr std::size_t kLong = 40;
constexpr std::size_t kMid = 200;
constexpr std::size_t kHuge = 5000;
constexpr std::uint32_t kLogEvery = 2000;  // replies between two progress lines

struct Probe {
  std::uint64_t wrapper = 0;
  LogFn log = nullptr;
  std::atomic<bool> direct_started{false};
  std::atomic<std::uint32_t> served_long{0};
  std::atomic<std::uint32_t> served_mid{0};
  std::atomic<std::uint32_t> served_huge{0};
  std::atomic<std::uint32_t> served_total{0};
};

// Never freed: the route can be called as long as the process lives.
Probe* g_probe = nullptr;

void say(const Probe& probe, const std::string& text) noexcept {
  try {
    probe.log(text.c_str());
  } catch (...) {  // NOLINT: diagnostics only
  }
}

// The text of a variable or of a reply: 'a'..'z' repeated, so that a wrong copy shows.
std::string pattern(std::size_t length) {
  std::string text(length, 'a');
  for (std::size_t i = 0; i < length; ++i) text[i] = static_cast<char>('a' + i % 26);
  return text;
}

bool read_memory(std::uint64_t address, void* out, std::size_t size) noexcept {
  SIZE_T done = 0;
  return address != 0 &&
         ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size,
                           &done) != FALSE &&
         done == size;
}

// HeapSize of a block of the process heap; -1 when it is not one (or the call faults).
#if defined(_MSC_VER) || (defined(__clang__) && defined(__MINGW32__))
std::int64_t process_heap_size(std::uint64_t address) noexcept {
  __try {
    const SIZE_T size = HeapSize(GetProcessHeap(), 0, reinterpret_cast<const void*>(address));
    return size == static_cast<SIZE_T>(-1) ? -1 : static_cast<std::int64_t>(size);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}
#else
std::int64_t process_heap_size(std::uint64_t address) noexcept {
  const SIZE_T size = HeapSize(GetProcessHeap(), 0, reinterpret_cast<const void*>(address));
  return size == static_cast<SIZE_T>(-1) ? -1 : static_cast<std::int64_t>(size);
}
#endif

template <class Fn>
Fn function_of(HMODULE module, const char* name) noexcept {
  if (module == nullptr) return nullptr;
  const FARPROC found = GetProcAddress(module, name);
  Fn result = nullptr;
  static_assert(sizeof result == sizeof found);
  std::memcpy(&result, &found, sizeof result);  // no function pointer cast
  return result;
}

// Sets `variable` to `length` characters in the game's CRT, lets the game's own wrapper read
// it into a std::string and looks at that string.
AllocProbeCase probe_variable(const Probe& probe, PutEnv put_env, const char* case_name,
                              const char* variable, std::size_t length) noexcept {
  AllocProbeCase result{.name = case_name, .expected_size = length};
  try {
    const std::string value = pattern(length);
    if (put_env(variable, value.c_str()) != 0) return result;

    MsvcString name{};
    const std::size_t name_size = std::min<std::size_t>(std::strlen(variable), 15);
    std::memcpy(name.buffer, variable, name_size);
    name.size = name_size;
    name.capacity = 15;

    // Leaked on purpose: only the game's destructor may release what its allocator made.
    auto* out = new MsvcString{};  // NOLINT(cppcoreguidelines-owning-memory)
    reinterpret_cast<Wrapper>(probe.wrapper)(out, &name);
    put_env(variable, "");  // removes the variable again

    result.size = out->size;
    result.capacity = out->capacity;
    std::uint64_t data = 0;
    if (out->capacity > kProbeSsoCapacity) {
      std::memcpy(&data, out->buffer, sizeof data);
      result.data = data;
    }
    // The text: inside the string or at `data`.
    std::string text(static_cast<std::size_t>(std::min<std::uint64_t>(out->size, length)), '\0');
    bool read = true;
    if (out->capacity > kProbeSsoCapacity) {
      read = read_memory(data, text.data(), text.size());
    } else {
      std::memcpy(text.data(), out->buffer, std::min<std::size_t>(text.size(), sizeof out->buffer));
    }
    result.content_ok = read && out->size == length && text == value;

    if (out->capacity > kProbeSsoCapacity && data != 0) {
      if (out->capacity + 1 < kProbeBigAllocation) {
        result.heap_size_data = process_heap_size(data);
      } else {
        std::uint64_t block = 0;
        if (read_memory(data - sizeof block, &block, sizeof block)) {
          result.stored_block = block;
          result.heap_size_block = process_heap_size(block);
        }
      }
    }
  } catch (...) {  // NOLINT: the probe never takes the game down
  }
  return result;
}

void run_direct(Probe& probe) noexcept {
  if (probe.direct_started.exchange(true)) return;
  try {
    say(probe, "alloc probe: direct run begins (the game's getenv wrapper on long variables)");
    const HMODULE ucrt = GetModuleHandleW(L"ucrtbase.dll");
    const auto put_env = function_of<PutEnv>(ucrt, "_putenv_s");
    const auto heap_handle = function_of<GetHeapHandle>(ucrt, "_get_heap_handle");
    if (put_env == nullptr) {
      say(probe,
          "alloc probe RESULT inconclusive: ucrtbase.dll or _putenv_s not found, so the "
          "game's CRT is not the one we can set variables in");
      return;
    }
    {
      const auto process_heap = reinterpret_cast<std::intptr_t>(GetProcessHeap());
      const std::intptr_t crt_heap = heap_handle != nullptr ? heap_handle() : 0;
      const char* same = "unknown";
      if (heap_handle != nullptr) same = crt_heap == process_heap ? "yes" : "NO";
      std::array<char, 200> line{};
      std::snprintf(line.data(), line.size(),
                    "alloc probe: ucrtbase=0x%llx process_heap=0x%llx crt_heap=0x%llx "
                    "crt_heap_is_process_heap=%s",
                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(ucrt)),
                    static_cast<unsigned long long>(static_cast<std::uintptr_t>(process_heap)),
                    static_cast<unsigned long long>(static_cast<std::uintptr_t>(crt_heap)), same);
      say(probe, line.data());
    }
    std::array<AllocProbeCase, 3> cases = {
        probe_variable(probe, put_env, "long", "MF3_PROBE_LONG", kLong),
        probe_variable(probe, put_env, "mid", "MF3_PROBE_MID", kMid),
        probe_variable(probe, put_env, "huge", "MF3_PROBE_HUGE", kHuge)};
    std::array<AllocVerdict, 3> verdicts{};
    for (std::size_t i = 0; i < cases.size(); ++i) {
      verdicts[i] = classify_alloc_case(cases[i]);
      say(probe, format_alloc_case(cases[i], verdicts[i]));
    }
    const AllocVerdict overall = combine_alloc_verdicts(verdicts);
    const std::string_view text = alloc_verdict_text(overall);
    const std::string_view advice = alloc_verdict_advice(overall);
    say(probe, "alloc probe RESULT " + std::string(text) + ": " + std::string(advice));
  } catch (...) {  // NOLINT: the probe never takes the game down
  }
}

std::string reply_for(Probe& probe, std::string_view body) {
  std::string reply;
  if (body == "probe.long") {
    reply = pattern(kLong);
    probe.served_long.fetch_add(1);
  } else if (body == "probe.mid") {
    reply = pattern(kMid);
    probe.served_mid.fetch_add(1);
  } else if (body == "probe.huge") {
    reply = pattern(kHuge);
    probe.served_huge.fetch_add(1);
  } else if (body == "probe.direct") {
    run_direct(probe);
    return "OK:direct";
  } else {
    return "ERR:probe:unknown";
  }
  const std::uint32_t total = probe.served_total.fetch_add(1) + 1;
  if (total == 1 || total % kLogEvery == 0) {
    std::array<char, 160> line{};
    std::snprintf(line.data(), line.size(), "alloc probe: replies served long=%u mid=%u huge=%u",
                  probe.served_long.load(), probe.served_mid.load(), probe.served_huge.load());
    say(probe, line.data());
  }
  return reply;
}

}  // namespace

core::Result<void> activate_alloc_probe(std::span<std::byte> image, LogFn log,
                                        const BuildFingerprint& expected_build) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "alloc probe DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };
  try {
    if (g_probe != nullptr) return stop(core::Errc::BadValue, "already active");
    const auto sites = activate_os_getenv_ipc(image, log, expected_build);
    if (!sites) return stop(sites.error(), "os.getenv hook");

    // The wrapper is what every site calls: `call rel32` (E8) to the same function.
    const auto base = reinterpret_cast<std::uint64_t>(image.data());
    std::uint64_t wrapper = 0;
    for (const std::uint32_t site : sites->sites()) {
      std::int32_t relative = 0;
      if (site + 5U > image.size() || std::to_integer<std::uint8_t>(image[site]) != 0xE8) {
        return stop(core::Errc::BadValue, "os.getenv site is not a direct call");
      }
      std::memcpy(&relative, image.data() + site + 1, sizeof relative);
      const auto target =
          static_cast<std::uint64_t>(static_cast<std::int64_t>(base + site + 5U) + relative);
      if (wrapper != 0 && target != wrapper) {
        return stop(core::Errc::BadValue, "os.getenv sites call different functions");
      }
      wrapper = target;
    }
    if (wrapper < base || wrapper - base >= image.size()) {
      return stop(core::Errc::BadValue, "wrapper is outside the image");
    }

    auto probe = std::make_unique<Probe>();
    probe->wrapper = wrapper;
    probe->log = log;
    g_probe = probe.release();
    register_os_getenv_ipc_route("probe.", [](std::string_view body, std::uint32_t /*thread*/) {
      return reply_for(*g_probe, body);
    });
    std::array<char, 200> line{};
    std::snprintf(line.data(), line.size(),
                  "alloc probe ACTIVE: route probe.* on os.getenv (sites=%u, wrapper rva=0x%llx); "
                  "run the Lua side (docs/testing/probes_alloc_gametime.md)",
                  sites->count, static_cast<unsigned long long>(wrapper - base));
    log(line.data());
    return {};
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

}  // namespace mf3::bridge
