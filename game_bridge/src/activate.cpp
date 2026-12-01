#include "mf3/bridge/activate.hpp"

#include <atomic>
#include <cstdio>
#include <safetyhook.hpp>

namespace mf3::bridge {
namespace {

std::atomic<bool> g_active{false};
std::atomic<std::uint32_t> g_seed{0};
std::atomic<std::uint32_t> g_calls{0};
LogFn g_log = nullptr;
// Never destroyed: unhooking during process exit would race the game's threads.
safetyhook::InlineHook* g_makeseed = nullptr;

template <class... Args>
void logf(LogFn log, const char* format, Args... args) noexcept {
  char line[256];
  std::snprintf(line, sizeof line, format, args...);
  log(line);
}

// `static unsigned int makeseed(lua_State* L)`.
unsigned int makeseed_detour(void* state) noexcept {
  const unsigned int original = g_makeseed->unsafe_call<unsigned int>(state);
  const std::uint32_t seed = g_seed.load();
  logf(g_log, "makeseed call=%u state=%p original=0x%08x forced=0x%08x", ++g_calls, state, original,
       seed);
  return seed;
}

core::Result<MakeSeedTargets> refuse(LogFn log, core::Errc error, const char* what) noexcept {
  const auto reason = core::to_string(error);
  logf(log, "FAIL-CLOSED: %s (%.*s); no hooks installed", what, static_cast<int>(reason.size()),
       reason.data());
  return core::fail(error);
}

}  // namespace

core::Result<MakeSeedTargets> activate(std::span<std::byte> image, std::uint32_t seed,
                                       LogFn log) noexcept {
  try {
    if (g_active.load()) return refuse(log, core::Errc::BadValue, "already active");
    const auto targets = resolve_makeseed(image);
    if (!targets) return refuse(log, targets.error(), "makeseed");

    g_seed.store(seed);
    g_log = log;
    auto hook = safetyhook::InlineHook::create(image.data() + targets->makeseed_rva,
                                               reinterpret_cast<void*>(&makeseed_detour),
                                               safetyhook::InlineHook::StartDisabled);
    if (!hook) return refuse(log, core::Errc::BadValue, "makeseed hook could not be created");
    // The trampoline pointer must be published before the first detour call.
    g_makeseed = new safetyhook::InlineHook(std::move(*hook));
    if (!g_makeseed->enable()) {
      return refuse(log, core::Errc::BadValue, "makeseed hook could not be enabled");
    }
    g_active.store(true);
    logf(log, "active: makeseed rva=0x%x lua_newstate rva=0x%x seed=0x%08x", targets->makeseed_rva,
         targets->lua_newstate_rva, seed);
    return targets;
  } catch (...) {
    return refuse(log, core::Errc::BadValue, "unexpected exception");
  }
}

}  // namespace mf3::bridge
