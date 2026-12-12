#include "mf3/bridge/os_hooks.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <safetyhook.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mf3/bridge/lua_ipc.hpp"
#include "mf3/bridge/os_time.hpp"
#include "mf3/bridge/reseed.hpp"

namespace mf3::bridge {
namespace {

// What a hook stands for: the CRT call it sits on.
enum Kind : std::size_t { kClock, kTime, kMktime, kStrftime, kLocal, kGetenv, kKinds };

// Sites per kind: the sites of one function (CallSites::kMax), twice for `_time64`,
// which is called in os.time and in os.date.
constexpr std::size_t kSlots = 2 * CallSites::kMax;
constexpr std::size_t kMaxFormat = 255;
// Script callbacks of one thread that can be running at once (a callback calls
// another one): the innermost live one gives the counter.
constexpr std::size_t kDepth = 4;
constexpr std::uint8_t kCallRel32 = 0xE8;
constexpr std::uint8_t kGroup5 = 0xFF;  // FF 15 rel32: call qword ptr [rip+x]

struct Shared {
  std::mutex lifecycle_mutex;
  std::atomic<bool> active{false};         // full os.* determinism active (reseed=1)
  std::atomic<bool> getenv_hooked{false};  // kGetenv call site(s) hooked
  std::atomic<bool> ipc_hook_requested{false};
  std::atomic<bool> local_hooked{false};  // kLocal call site(s) hooked
  std::atomic<bool> local_utc_requested{false};
  std::atomic<LocalTimeThreadPredicate> local_predicate{nullptr};
  LuaIpcDispatcher ipc_dispatcher;
  std::array<std::array<std::uint64_t, kSlots>, kKinds> resume{};  // address after each site
  std::array<std::atomic<std::uint64_t>, kKinds> applied{};
  std::atomic<std::uint64_t> outside{0};
  std::atomic<std::uint64_t> failed{0};
  std::atomic<std::uint64_t> ipc{0};
  std::uint64_t gmtime_address = 0;  // the CRT's `_gmtime64`, from its import slot
  CallSites getenv_sites{};
  CallSites local_sites{};
  std::uint64_t getenv_wrapper = 0;  // what every getenv site calls (read before hooking)
  std::uint64_t cached_image_base = 0;
  std::optional<OsTimeTargets> cached_targets;
  std::vector<safetyhook::MidHook> os_time_hooks;  // kClock..kStrftime (reseed=1 only)
  std::vector<safetyhook::MidHook> local_hooks;    // kLocal (shared by reseed + det_getlocaltime)
  std::vector<safetyhook::MidHook> getenv_hooks;   // kGetenv (shared by reseed + all IPC routes)
};

// The function that all the `call rel32` sites call, as an address, or 0 when a site is not a
// direct call, they call different functions or the target is outside the image. It must be read
// BEFORE the sites are hooked: a MidHook overwrites the start of the instruction (with a jump),
// so the bytes at the site no longer say what the game called.
std::uint64_t common_call_target(std::span<const std::byte> image, std::uint64_t base,
                                 const CallSites& sites) noexcept {
  std::uint64_t common = 0;
  for (const std::uint32_t site : sites.sites()) {
    if (site + 5ULL > image.size() || std::to_integer<std::uint8_t>(image[site]) != kCallRel32) {
      return 0;
    }
    std::int32_t relative = 0;
    std::memcpy(&relative, image.data() + site + 1, sizeof relative);
    const std::uint64_t target =
        static_cast<std::uint64_t>(static_cast<std::int64_t>(base + site + 5ULL) + relative);
    if (target < base || target - base >= image.size()) return 0;
    if (common != 0 && target != common) return 0;
    common = target;
  }
  return common;
}

// Never destroyed: unhooking during process exit would race the game's threads.
Shared* g_shared = nullptr;

struct CallbackContext {
  PendingSeed pending;
  std::uint64_t counter = 0;
};
thread_local std::array<CallbackContext, kDepth> t_contexts{};
thread_local std::size_t t_next = 0;
thread_local std::array<char, kMaxFormat + 1> t_format{};

// ReadProcessMemory and WriteProcessMemory fail on unmapped or protected pages
// instead of faulting.
bool read_memory(std::uint64_t address, void* out, std::size_t size) noexcept {
  SIZE_T done = 0;
  return address != 0 &&
         ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size,
                           &done) != FALSE &&
         done == size;
}

bool write_memory(std::uint64_t address, const void* data, std::size_t size) noexcept {
  SIZE_T done = 0;
  return address != 0 &&
         WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), data, size,
                            &done) != FALSE &&
         done == size;
}

// Reads a framed IPC string from `address` if and only if it begins with kLuaIpcPrefix.
// Fast single-byte bailout for normal os.getenv calls (e.g. "PATH").
std::optional<std::string> try_read_ipc_request(std::uint64_t address) {
  char first = '\0';
  if (!read_memory(address, &first, 1) || first != kLuaIpcPrefix.front()) {
    return std::nullopt;
  }
  std::string header;
  header.reserve(kMaxLuaIpcHeaderBytes);
  header.push_back(first);
  int colons = 0;
  for (std::size_t i = 1; i < kMaxLuaIpcHeaderBytes; ++i) {
    char ch = '\0';
    if (!read_memory(address + i, &ch, 1) || ch == '\0') {
      return std::nullopt;
    }
    header.push_back(ch);
    if (header.size() <= kLuaIpcPrefix.size() && ch != kLuaIpcPrefix[header.size() - 1U]) {
      return std::nullopt;
    }
    if (ch == ':') {
      ++colons;
      if (colons == 2) {
        break;
      }
    }
  }
  const auto parsed = parse_lua_ipc_header(header);
  if (!parsed) {
    if (header.starts_with(kLuaIpcPrefix)) {
      return header;
    }
    return std::nullopt;
  }
  const std::size_t total = parsed->body_offset + parsed->body_len;
  std::string full(total, '\0');
  if (!read_memory(address, full.data(), total)) {
    return header;
  }
  char terminator = '!';
  if (!read_memory(address + total, &terminator, 1) || terminator != '\0') {
    full.push_back('?');
  }
  return full;
}

// A MSVC x64 std::string, as the game's getenv wrapper passes it ([STAT] build 40444;
// PR 19 in-game test): 16 bytes of SSO buffer or a pointer, size at +0x10, capacity at
// +0x18 (the data is inline when the capacity is below 16).
struct MsvcString {
  std::uint8_t buffer[16];
  std::uint64_t size;
  std::uint64_t capacity;
};
static_assert(sizeof(MsvcString) == 32);
constexpr std::uint64_t kSsoCapacity = 15;
// MSVC STL allocations of this many bytes or more are over-aligned by hand: the block
// pointer is stored right before the aligned one and `deallocate` reads it back.
constexpr std::uint64_t kBigAllocation = 4096;
constexpr std::uint64_t kBigAlignment = 32;
constexpr std::uint64_t kBigPadding = kBigAlignment + sizeof(void*) - 1;

// Where the characters of the std::string at `string_address` are.
std::optional<std::uint64_t> msvc_string_data(std::uint64_t string_address) noexcept {
  MsvcString value{};
  if (!read_memory(string_address, &value, sizeof value)) return std::nullopt;
  if (value.capacity < kSsoCapacity) return std::nullopt;  // never below the SSO size
  if (value.capacity == kSsoCapacity) return string_address;
  std::uint64_t pointer = 0;
  std::memcpy(&pointer, value.buffer, sizeof pointer);
  return pointer;
}

// Writes `text` into the (uninitialized) std::string at `result` so that the game's own
// destructor can release it. Up to 15 characters sit inline. A longer text goes to the
// process heap, which is where the CRT of the game allocates, with the same layout as
// the STL's (over-aligned by hand from 4096 bytes). [GRA] The game's allocator is the process
// heap: probe A1 (probe_alloc=1) answered `RESULT process_heap`, bad=0, no crash, with thousands
// of replies longer than 15 characters (docs/re_notes/session_lifecycle_40444.md section 7,
// docs/re_notes/probes_alloc_gametime_40444.md). Not covered by the probe: the over-aligned
// layout from 4096 bytes in real use [HIPOTEZA].
bool write_msvc_string(std::uint64_t result, std::string_view text) noexcept {
  MsvcString value{};
  value.size = text.size();
  if (text.size() <= kSsoCapacity) {
    value.capacity = kSsoCapacity;
    std::memcpy(value.buffer, text.data(), text.size());
    return write_memory(result, &value, sizeof value);
  }
  const std::uint64_t bytes = text.size() + 1;
  value.capacity = text.size();
  void* block = nullptr;
  char* data = nullptr;
  if (bytes < kBigAllocation) {
    block = HeapAlloc(GetProcessHeap(), 0, bytes);
    data = static_cast<char*>(block);
  } else {
    block = HeapAlloc(GetProcessHeap(), 0, bytes + kBigPadding);
    if (block != nullptr) {
      const auto aligned =
          (reinterpret_cast<std::uint64_t>(block) + kBigPadding) & ~(kBigAlignment - 1);
      data = reinterpret_cast<char*>(aligned);
      std::memcpy(data - sizeof(void*), &block, sizeof(void*));
    }
  }
  if (data == nullptr) return false;
  std::memcpy(data, text.data(), text.size());
  data[text.size()] = '\0';
  const auto pointer = reinterpret_cast<std::uint64_t>(data);
  std::memcpy(value.buffer, &pointer, sizeof pointer);
  if (!write_memory(result, &value, sizeof value)) {
    HeapFree(GetProcessHeap(), 0, block);
    return false;
  }
  return true;
}

// A NUL terminated string of up to out.size() - 1 characters. Reads page by page, so a
// short string at the end of a mapping is not a failure.
std::optional<std::string_view> read_text(std::uint64_t address, std::span<char> out) noexcept {
  constexpr std::uint64_t kPage = 0x1000;
  std::size_t used = 0;
  while (used + 1 < out.size()) {
    const std::uint64_t at = address + used;
    const std::size_t chunk =
        std::min<std::size_t>(kPage - (at & (kPage - 1)), out.size() - 1 - used);
    if (!read_memory(at, out.data() + used, chunk)) return std::nullopt;
    if (const void* end = std::memchr(out.data() + used, 0, chunk)) {
      const auto length = static_cast<std::size_t>(static_cast<const char*>(end) - out.data());
      return std::string_view(out.data(), length);
    }
    used += chunk;
  }
  return std::nullopt;  // longer than the buffer
}

// The counter of the innermost script callback of this thread that is still running,
// from where `rsp` is (the stack pointer at the hooked call).
std::optional<std::uint64_t> live_counter(std::uint64_t rsp) noexcept {
  for (std::size_t i = 0; i < kDepth; ++i) {
    const CallbackContext& context = t_contexts[(t_next + kDepth - 1 - i) % kDepth];
    if (context.pending.pending && pending_is_live(context.pending, rsp, read_memory)) {
      return context.counter;
    }
  }
  return std::nullopt;
}

// What the hook does with the call it sits on: leave it (the call runs, possibly with
// changed arguments) or replace it (the call is skipped; the registers hold its result).
enum class Action { Pass, Replace };

template <Kind K>
Action apply(safetyhook::Context& context, [[maybe_unused]] std::uint64_t counter) noexcept {
  [[maybe_unused]] Shared& shared = *g_shared;
  if constexpr (K == kClock) {
    // clock(): milliseconds, a 32 bit value in eax.
    context.rax = static_cast<std::uint32_t>(game_clock_ticks(counter));
    return Action::Replace;
  } else if constexpr (K == kTime) {
    // _time64(time_t* out): the value in rax and, if given, at *out.
    const std::int64_t value = game_unix_time(counter);
    if (context.rcx != 0 && !write_memory(context.rcx, &value, sizeof value)) {
      shared.failed.fetch_add(1);
      return Action::Pass;
    }
    context.rax = static_cast<std::uint64_t>(value);
    return Action::Replace;
  } else if constexpr (K == kMktime) {
    // _mktime64(struct tm*): read as UTC, the fields are normalized in place.
    CivilTime time;
    if (!read_memory(context.rcx, &time, sizeof time)) {
      shared.failed.fetch_add(1);
      return Action::Pass;
    }
    CivilTime normalized = time;
    const std::int64_t value = unix_from_civil(normalized);
    if (value != -1 && !write_memory(context.rcx, &normalized, sizeof normalized)) {
      shared.failed.fetch_add(1);
      return Action::Pass;
    }
    context.rax = static_cast<std::uint64_t>(value);
    return Action::Replace;
  } else if constexpr (K == kStrftime) {
    // strftime(buffer, size, format, struct tm*): the zone of the format is pinned.
    std::array<char, kMaxFormat + 1> raw{};
    const auto format = read_text(context.r8, raw);
    if (!format || !format_has_zone(*format)) return Action::Pass;
    if (!pin_zone_in_format(*format, t_format)) {
      shared.failed.fetch_add(1);
      return Action::Pass;
    }
    context.r8 = reinterpret_cast<std::uint64_t>(t_format.data());
    shared.applied[kStrftime].fetch_add(1);
    return Action::Pass;
  } else if constexpr (K == kLocal) {
    // _localtime64(const time_t*) becomes _gmtime64: the same buffer, in UTC.
    using GmTime = std::uint64_t (*)(const std::int64_t*);
    const auto gmtime = reinterpret_cast<GmTime>(shared.gmtime_address);
    context.rax = gmtime(reinterpret_cast<const std::int64_t*>(context.rcx));
    return Action::Replace;
  } else {
    // The getenv wrapper returns a std::string through a hidden pointer ([STAT] build 40444,
    // PR 19 in-game test: rcx = result, rdx = const std::string* with the name). No
    // variable = an empty MSVC std::string (32 bytes: SSO buffer of 16, size at +0x10,
    // capacity at +0x18), which os.getenv turns into nil. The result must be written, or
    // the destructor of the uninitialized string takes the game down.
    if (!write_msvc_string(context.rcx, {})) {
      shared.failed.fetch_add(1);
      return Action::Pass;
    }
    context.rax = context.rcx;
    return Action::Replace;
  }
}

template <Kind K, std::size_t I>
void on_site(safetyhook::Context& context) noexcept {
  Shared& shared = *g_shared;
  if constexpr (K == kGetenv) {
    if (!shared.getenv_hooked.load(std::memory_order_acquire)) return;
  } else if constexpr (K == kLocal) {
    if (!shared.local_hooked.load(std::memory_order_acquire)) return;
  } else {
    if (!shared.active.load(std::memory_order_acquire)) return;
  }
  const DWORD last_error = GetLastError();
  try {
    if constexpr (K == kGetenv) {
      if (shared.ipc_dispatcher.route_count() > 0 ||
          shared.ipc_hook_requested.load(std::memory_order_acquire)) {
        // The name is the std::string in rdx; the answer goes into the one in rcx.
        const auto name = msvc_string_data(context.rdx);
        if (const auto req = name ? try_read_ipc_request(*name) : std::nullopt) {
          if (const auto reply = shared.ipc_dispatcher.dispatch(
                  *req, static_cast<std::uint32_t>(GetCurrentThreadId()))) {
            if (write_msvc_string(context.rcx, *reply)) {
              shared.ipc.fetch_add(1);
              context.rax = context.rcx;
              context.rip = shared.resume[K][I];
            } else {
              shared.failed.fetch_add(1);
            }
            SetLastError(last_error);
            return;
          }
        }
      }
      if (!shared.active.load(std::memory_order_acquire)) {
        SetLastError(last_error);
        return;
      }
    }
    if constexpr (K == kLocal) {
      const bool callback_active =
          shared.active.load(std::memory_order_acquire) && live_counter(context.rsp).has_value();
      const LocalTimeThreadPredicate pred = shared.local_predicate.load(std::memory_order_acquire);
      const bool sim_utc_active =
          shared.local_utc_requested.load(std::memory_order_acquire) && pred != nullptr && pred();
      if (callback_active || sim_utc_active) {
        if (apply<kLocal>(context, 0) == Action::Replace) {
          shared.applied[kLocal].fetch_add(1);
          context.rip = shared.resume[kLocal][I];
        }
      } else {
        shared.outside.fetch_add(1);
      }
      SetLastError(last_error);
      return;
    }
    if (const auto counter = live_counter(context.rsp)) {
      if (apply<K>(context, *counter) == Action::Replace) {
        shared.applied[K].fetch_add(1);
        context.rip = shared.resume[K][I];
      }
    } else {
      shared.outside.fetch_add(1);
    }
  } catch (...) {  // NOLINT: never take the game down
  }
  SetLastError(last_error);
}

using Detour = void (*)(safetyhook::Context&);

template <Kind K, std::size_t... I>
std::array<Detour, kSlots> detours_of(std::index_sequence<I...> /*slots*/) {
  return {{&on_site<K, I>...}};
}

// A distinct function per kind and slot: a mid hook does not say which one it is, and
// a call site is skipped by jumping to the address behind it, which is known per site.
const std::array<std::array<Detour, kSlots>, kKinds>& detour_table() {
  static const std::array<std::array<Detour, kSlots>, kKinds> table = {{
      detours_of<kClock>(std::make_index_sequence<kSlots>{}),
      detours_of<kTime>(std::make_index_sequence<kSlots>{}),
      detours_of<kMktime>(std::make_index_sequence<kSlots>{}),
      detours_of<kStrftime>(std::make_index_sequence<kSlots>{}),
      detours_of<kLocal>(std::make_index_sequence<kSlots>{}),
      detours_of<kGetenv>(std::make_index_sequence<kSlots>{}),
  }};
  return table;
}

Shared& shared_state() {
  if (g_shared == nullptr) g_shared = new Shared();  // NOLINT: never freed, see above
  return *g_shared;
}

void maybe_clear_cached_targets_locked(Shared& shared) {
  if (shared.os_time_hooks.empty() && shared.local_hooks.empty() && shared.getenv_hooks.empty()) {
    shared.cached_targets.reset();
    shared.cached_image_base = 0;
  }
}

void maybe_release_getenv_hooks_locked(Shared& shared) {
  if (shared.active.load(std::memory_order_acquire) ||
      shared.ipc_hook_requested.load(std::memory_order_acquire) ||
      shared.ipc_dispatcher.route_count() > 0) {
    return;
  }
  shared.getenv_hooked.store(false, std::memory_order_release);
  shared.getenv_hooks.clear();
  shared.getenv_wrapper = 0;
  maybe_clear_cached_targets_locked(shared);
}

void maybe_release_local_hooks_locked(Shared& shared) {
  if (shared.active.load(std::memory_order_acquire) ||
      shared.local_utc_requested.load(std::memory_order_acquire)) {
    return;
  }
  shared.local_hooked.store(false, std::memory_order_release);
  shared.local_hooks.clear();
  shared.local_sites = {};
  shared.local_predicate.store(nullptr, std::memory_order_release);
  maybe_clear_cached_targets_locked(shared);
}

}  // namespace

void os_time_enter_callback(std::uint64_t counter, std::uint64_t frame,
                            std::uint64_t return_address) noexcept {
  t_contexts[t_next] = {
      .pending = {.pending = true, .seed = 0, .frame = frame, .return_address = return_address},
      .counter = counter};
  t_next = (t_next + 1) % kDepth;
}

void os_time_leave_callback() noexcept {
  t_contexts = {};
  t_next = 0;
}

OsTimeCounts os_time_counts() noexcept {
  OsTimeCounts counts;
  if (g_shared == nullptr) return counts;
  const Shared& shared = *g_shared;
  counts.clock = shared.applied[kClock].load();
  counts.time = shared.applied[kTime].load();
  counts.mktime = shared.applied[kMktime].load();
  counts.zone = shared.applied[kStrftime].load();
  counts.local = shared.applied[kLocal].load();
  counts.getenv = shared.applied[kGetenv].load();
  counts.outside = shared.outside.load();
  counts.failed = shared.failed.load();
  counts.ipc = shared.ipc.load();
  return counts;
}

void register_os_getenv_ipc_route(std::string prefix, LuaIpcDispatcher::Handler handler) {
  shared_state().ipc_dispatcher.register_handler(std::move(prefix), std::move(handler));
}

void unregister_os_getenv_ipc_route(std::string_view prefix) noexcept {
  if (g_shared == nullptr) return;
  try {
    g_shared->ipc_dispatcher.unregister_handler(prefix);
  } catch (...) {  // NOLINT: noexcept cleanup
  }
}

std::size_t os_getenv_ipc_route_count() noexcept {
  if (g_shared == nullptr) return 0;
  return g_shared->ipc_dispatcher.route_count();
}

core::Result<OsTimeTargets> activate_os_time(std::span<std::byte> image, LogFn log,
                                             const BuildFingerprint& expected_build) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "os time DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };
  try {
    Shared& shared = shared_state();
    const std::lock_guard lock(shared.lifecycle_mutex);
    if (shared.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    // The instructions at the sites are checked below, but what the game does with the
    // results is only known for this build.
    if (!matches_build(image, expected_build)) {
      return stop(core::Errc::BadValue, "game build is not the one the call sites were checked on");
    }
    const auto base = reinterpret_cast<std::uint64_t>(image.data());
    const char* step = "image";
    const core::Result<OsTimeTargets> targets =
        ((!shared.getenv_hooks.empty() || !shared.local_hooks.empty()) &&
         shared.cached_targets.has_value() && shared.cached_image_base == base)
            ? core::Result<OsTimeTargets>(*shared.cached_targets)
            : resolve_os_time_targets(image, base, &step);
    if (!targets) return stop(targets.error(), step);

    struct Planned {
      Kind kind;
      std::size_t slot;
      std::uint32_t site;
      std::uint64_t resume;
    };
    std::vector<Planned> planned_time;
    std::vector<Planned> planned_local;
    std::vector<Planned> planned_getenv;
    std::array<std::size_t, kKinds> used{};
    // `direct`: a `call rel32` (5 bytes), otherwise a `call [rip+x]` (6 bytes). The
    // bytes are read again here: the resolver found the site, this checks the length.
    const auto plan = [&](std::vector<Planned>& out, Kind kind, const CallSites& sites,
                          bool direct) {
      for (const std::uint32_t site : sites.sites()) {
        const auto byte = [&](std::uint32_t at) {
          return at < image.size() ? std::to_integer<std::uint8_t>(image[at]) : std::uint8_t{0};
        };
        std::uint32_t length = 0;
        if (direct) {
          length = byte(site) == kCallRel32 ? 5 : 0;
        } else {
          length = (byte(site) == kGroup5 && byte(site + 1) == 0x15) ? 6 : 0;
        }
        if (length == 0 || site + length > image.size() || used[kind] == kSlots) return false;
        out.push_back(
            {.kind = kind, .slot = used[kind]++, .site = site, .resume = base + site + length});
      }
      return true;
    };
    const bool need_local_hooks = shared.local_hooks.empty();
    const bool need_getenv_hooks = shared.getenv_hooks.empty();
    if (!plan(planned_time, kClock, targets->clock, false) ||
        !plan(planned_time, kTime, targets->time_in_time, false) ||
        !plan(planned_time, kTime, targets->time_in_date, false) ||
        !plan(planned_time, kMktime, targets->mktime, false) ||
        !plan(planned_time, kStrftime, targets->strftime, false) ||
        (need_local_hooks && !plan(planned_local, kLocal, targets->local, false)) ||
        (need_getenv_hooks && !plan(planned_getenv, kGetenv, targets->getenv, true))) {
      return stop(core::Errc::BadValue, "unexpected instruction at a call site");
    }

    std::uint64_t gmtime = 0;
    if (!read_memory(base + targets->gmtime_slot, &gmtime, sizeof gmtime) || gmtime < 0x10000) {
      return stop(core::Errc::BadValue, "_gmtime64 import is not bound");
    }

    // Before any hook exists: the hooks change the bytes at the sites.
    const std::uint64_t new_wrapper =
        need_getenv_hooks ? common_call_target(image, base, targets->getenv) : 0;

    std::vector<safetyhook::MidHook> time_hooks;
    time_hooks.reserve(planned_time.size());
    for (const Planned& p : planned_time) {
      auto hook = safetyhook::MidHook::create(image.data() + p.site, detour_table()[p.kind][p.slot],
                                              safetyhook::MidHook::StartDisabled);
      if (!hook) return stop(core::Errc::BadValue, "hook could not be created");
      shared.resume[p.kind][p.slot] = p.resume;
      time_hooks.push_back(std::move(*hook));
    }

    std::vector<safetyhook::MidHook> new_local_hooks;
    if (need_local_hooks) {
      new_local_hooks.reserve(planned_local.size());
      for (const Planned& p : planned_local) {
        auto hook =
            safetyhook::MidHook::create(image.data() + p.site, detour_table()[p.kind][p.slot],
                                        safetyhook::MidHook::StartDisabled);
        if (!hook) return stop(core::Errc::BadValue, "hook could not be created");
        shared.resume[p.kind][p.slot] = p.resume;
        new_local_hooks.push_back(std::move(*hook));
      }
    }

    std::vector<safetyhook::MidHook> new_getenv_hooks;
    if (need_getenv_hooks) {
      new_getenv_hooks.reserve(planned_getenv.size());
      for (const Planned& p : planned_getenv) {
        auto hook =
            safetyhook::MidHook::create(image.data() + p.site, detour_table()[p.kind][p.slot],
                                        safetyhook::MidHook::StartDisabled);
        if (!hook) return stop(core::Errc::BadValue, "hook could not be created");
        shared.resume[p.kind][p.slot] = p.resume;
        new_getenv_hooks.push_back(std::move(*hook));
      }
    }

    shared.gmtime_address = gmtime;
    shared.getenv_sites = targets->getenv;
    shared.local_sites = targets->local;
    shared.cached_image_base = base;
    shared.cached_targets = *targets;
    shared.os_time_hooks = std::move(time_hooks);
    if (need_local_hooks) {
      shared.local_hooks = std::move(new_local_hooks);
    }
    if (need_getenv_hooks) {
      shared.getenv_hooks = std::move(new_getenv_hooks);
      shared.getenv_wrapper = new_wrapper;
    }
    shared.local_hooked.store(true, std::memory_order_release);
    shared.getenv_hooked.store(true, std::memory_order_release);
    shared.active.store(true, std::memory_order_release);  // before the first hook can run
    bool enabled = true;
    for (safetyhook::MidHook& hook : shared.os_time_hooks) {
      enabled = enabled && hook.enable().has_value();
    }
    if (need_local_hooks) {
      for (safetyhook::MidHook& hook : shared.local_hooks) {
        enabled = enabled && hook.enable().has_value();
      }
    }
    if (need_getenv_hooks) {
      for (safetyhook::MidHook& hook : shared.getenv_hooks) {
        enabled = enabled && hook.enable().has_value();
      }
    }
    if (!enabled) {
      // All or nothing: no partly deterministic game.
      shared.active.store(false, std::memory_order_release);
      shared.os_time_hooks.clear();
      maybe_release_local_hooks_locked(shared);
      maybe_release_getenv_hooks_locked(shared);
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    const std::size_t local_count = need_local_hooks ? used[kLocal] : targets->local.count;
    const std::size_t getenv_count = need_getenv_hooks ? used[kGetenv] : targets->getenv.count;
    std::array<char, 320> line{};
    std::snprintf(line.data(), line.size(),
                  "os time ACTIVE: os.clock rva=0x%x os.time rva=0x%x os.date rva=0x%x os.getenv "
                  "rva=0x%x local calendar rva=0x%x sites: clock=%zu time=%zu mktime=%zu "
                  "strftime=%zu local=%zu getenv=%zu",
                  targets->os_clock, targets->os_time, targets->os_date, targets->os_getenv,
                  targets->local_time, used[kClock], used[kTime], used[kMktime], used[kStrftime],
                  local_count, getenv_count);
    log(line.data());
    return *targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

core::Result<CallSites> activate_os_getenv_ipc(std::span<std::byte> image, LogFn log,
                                               const BuildFingerprint& expected_build) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "os.getenv IPC DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };
  try {
    Shared& shared = shared_state();
    const std::lock_guard lock(shared.lifecycle_mutex);
    if (!matches_build(image, expected_build)) {
      return stop(core::Errc::BadValue, "game build is not the one the call sites were checked on");
    }
    const auto base = reinterpret_cast<std::uint64_t>(image.data());
    // If activate_os_time (reseed=1) or another IPC subsystem already hooked os.getenv
    // on this image, reuse its hook(s) without double-hooking.
    if (!shared.getenv_hooks.empty()) {
      if (shared.cached_image_base != base) {
        return stop(core::Errc::BadValue, "os.getenv already hooked on another image");
      }
      shared.ipc_hook_requested.store(true, std::memory_order_release);
      shared.ipc_dispatcher.set_auto_log_sink(log);
      return shared.getenv_sites;
    }
    const char* step = "image";
    const core::Result<OsTimeTargets> targets =
        (shared.cached_targets.has_value() && shared.cached_image_base == base)
            ? core::Result<OsTimeTargets>(*shared.cached_targets)
            : resolve_os_time_targets(image, base, &step);
    if (!targets) return stop(targets.error(), step);

    // Before any hook exists: the hooks change the bytes at the sites.
    const std::uint64_t wrapper = common_call_target(image, base, targets->getenv);

    std::vector<safetyhook::MidHook> hooks;
    hooks.reserve(targets->getenv.count);
    std::size_t slot = 0;
    for (const std::uint32_t site : targets->getenv.sites()) {
      if (site + 5U > image.size() || std::to_integer<std::uint8_t>(image[site]) != kCallRel32 ||
          slot >= kSlots) {
        return stop(core::Errc::BadValue, "unexpected instruction at os.getenv call site");
      }
      auto hook = safetyhook::MidHook::create(image.data() + site, detour_table()[kGetenv][slot],
                                              safetyhook::MidHook::StartDisabled);
      if (!hook) return stop(core::Errc::BadValue, "hook could not be created");
      shared.resume[kGetenv][slot] = base + site + 5U;
      hooks.push_back(std::move(*hook));
      ++slot;
    }
    shared.getenv_sites = targets->getenv;
    shared.getenv_wrapper = wrapper;
    shared.cached_image_base = base;
    shared.cached_targets = *targets;
    shared.getenv_hooks = std::move(hooks);
    shared.ipc_hook_requested.store(true, std::memory_order_release);
    shared.ipc_dispatcher.set_auto_log_sink(log);
    shared.getenv_hooked.store(true, std::memory_order_release);
    bool enabled = true;
    for (safetyhook::MidHook& hook : shared.getenv_hooks) {
      enabled = enabled && hook.enable().has_value();
    }
    if (!enabled) {
      shared.ipc_hook_requested.store(false, std::memory_order_release);
      maybe_release_getenv_hooks_locked(shared);
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    std::array<char, 200> line{};
    std::snprintf(line.data(), line.size(), "os.getenv IPC ACTIVE: os.getenv rva=0x%x sites=%u",
                  targets->os_getenv, targets->getenv.count);
    log(line.data());
    return targets->getenv;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_os_time() noexcept {
  if (g_shared == nullptr) return;
  try {
    const std::lock_guard lock(g_shared->lifecycle_mutex);
    g_shared->active.store(false, std::memory_order_release);
    g_shared->os_time_hooks.clear();
    maybe_release_local_hooks_locked(*g_shared);
    maybe_release_getenv_hooks_locked(*g_shared);
  } catch (...) {  // NOLINT: nothing to do
  }
}

std::uint64_t os_getenv_wrapper_address() noexcept {
  try {
    Shared& shared = shared_state();
    const std::lock_guard lock(shared.lifecycle_mutex);
    return shared.getenv_hooks.empty() ? 0 : shared.getenv_wrapper;
  } catch (...) {
    return 0;
  }
}

void deactivate_os_getenv_ipc() noexcept {
  if (g_shared == nullptr) return;
  try {
    const std::lock_guard lock(g_shared->lifecycle_mutex);
    if (g_shared->ipc_dispatcher.route_count() > 0) {
      return;
    }
    g_shared->ipc_hook_requested.store(false, std::memory_order_release);
    maybe_release_getenv_hooks_locked(*g_shared);
  } catch (...) {  // NOLINT: nothing to do
  }
}

core::Result<CallSites> activate_os_localtime_utc(std::span<std::byte> image, LogFn log,
                                                  LocalTimeThreadPredicate predicate) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "os._localtime64 UTC DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };
  try {
    if (predicate == nullptr) return stop(core::Errc::BadValue, "null thread predicate");
    Shared& shared = shared_state();
    const std::lock_guard lock(shared.lifecycle_mutex);
    const auto base = reinterpret_cast<std::uint64_t>(image.data());
    if (!shared.local_hooks.empty()) {
      if (shared.cached_image_base != base) {
        return stop(core::Errc::BadValue, "_localtime64 already hooked on another image");
      }
      shared.local_predicate.store(predicate, std::memory_order_release);
      shared.local_utc_requested.store(true, std::memory_order_release);
      shared.local_hooked.store(true, std::memory_order_release);
      return shared.local_sites;
    }
    const char* step = "image";
    const core::Result<OsTimeTargets> targets =
        (shared.cached_targets.has_value() && shared.cached_image_base == base)
            ? core::Result<OsTimeTargets>(*shared.cached_targets)
            : resolve_os_time_targets(image, base, &step);
    if (!targets) return stop(targets.error(), step);

    std::uint64_t gmtime = 0;
    if (!read_memory(base + targets->gmtime_slot, &gmtime, sizeof gmtime) || gmtime < 0x10000) {
      return stop(core::Errc::BadValue, "_gmtime64 import is not bound");
    }

    std::vector<safetyhook::MidHook> hooks;
    hooks.reserve(targets->local.count);
    std::size_t slot = 0;
    for (const std::uint32_t site : targets->local.sites()) {
      const auto byte = [&](std::uint32_t at) {
        return at < image.size() ? std::to_integer<std::uint8_t>(image[at]) : std::uint8_t{0};
      };
      if (site + 6U > image.size() || byte(site) != kGroup5 || byte(site + 1) != 0x15 ||
          slot >= kSlots) {
        return stop(core::Errc::BadValue, "unexpected instruction at _localtime64 call site");
      }
      auto hook = safetyhook::MidHook::create(image.data() + site, detour_table()[kLocal][slot],
                                              safetyhook::MidHook::StartDisabled);
      if (!hook) return stop(core::Errc::BadValue, "hook could not be created");
      shared.resume[kLocal][slot] = base + site + 6U;
      hooks.push_back(std::move(*hook));
      ++slot;
    }

    shared.gmtime_address = gmtime;
    shared.local_sites = targets->local;
    shared.cached_image_base = base;
    shared.cached_targets = *targets;
    shared.local_hooks = std::move(hooks);
    shared.local_predicate.store(predicate, std::memory_order_release);
    shared.local_utc_requested.store(true, std::memory_order_release);
    shared.local_hooked.store(true, std::memory_order_release);
    bool enabled = true;
    for (safetyhook::MidHook& hook : shared.local_hooks) {
      enabled = enabled && hook.enable().has_value();
    }
    if (!enabled) {
      shared.local_utc_requested.store(false, std::memory_order_release);
      maybe_release_local_hooks_locked(shared);
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    std::array<char, 200> line{};
    std::snprintf(line.data(), line.size(),
                  "os._localtime64 UTC ACTIVE: local calendar rva=0x%x sites=%u",
                  targets->local_time, targets->local.count);
    log(line.data());
    return targets->local;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_os_localtime_utc() noexcept {
  if (g_shared == nullptr) return;
  try {
    const std::lock_guard lock(g_shared->lifecycle_mutex);
    g_shared->local_utc_requested.store(false, std::memory_order_release);
    g_shared->local_predicate.store(nullptr, std::memory_order_release);
    maybe_release_local_hooks_locked(*g_shared);
  } catch (...) {  // NOLINT: nothing to do
  }
}

}  // namespace mf3::bridge
