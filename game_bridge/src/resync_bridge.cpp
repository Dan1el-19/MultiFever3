#include "mf3/bridge/resync_bridge.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "mf3/bridge/bcrypt_sha256.hpp"
#include "mf3/bridge/command_log.hpp"
#include "mf3/bridge/determinism.hpp"
#include "mf3/bridge/os_hooks.hpp"

namespace mf3::bridge {
namespace {

struct Shared {
  std::atomic<bool> active{false};
  std::unique_ptr<BcryptSha256> bcrypt;
  std::unique_ptr<SaveBridgeChannel> channel;
  std::unique_ptr<GameSaveProvider> provider;
  std::filesystem::path save_dir;
};

// Never freed on process exit: hooks and session objects outlive DllMain detach.
Shared* g_shared = nullptr;

Shared& shared_state() {
  if (g_shared == nullptr) {
    g_shared = new Shared();  // NOLINT: intentional process-lifetime singleton
  }
  return *g_shared;
}

std::filesystem::path default_save_dir() {
  std::array<wchar_t, 1024> appdata{};
  const DWORD len =
      GetEnvironmentVariableW(L"APPDATA", appdata.data(), static_cast<DWORD>(appdata.size()));
  if (len == 0 || len >= appdata.size()) {
    return {};
  }
  return std::filesystem::path(appdata.data()) / L"Transport Fever 3" / L"save";
}

}  // namespace

core::Result<CallSites> activate_resync_bridge(std::span<std::byte> image, LogFn log,
                                               const BuildFingerprint& expected_build,
                                               const std::filesystem::path& save_dir_override,
                                               bool keep_snapshot_on_failure) noexcept {
  const auto stop = [&](core::Errc error, const char* what) {
    const auto reason = core::to_string(error);
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(), "resync provider DISABLED: %s (%.*s)", what,
                  static_cast<int>(reason.size()), reason.data());
    log(line.data());
    return core::fail(error);
  };

  try {
    Shared& shared = shared_state();
    if (shared.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    if (!matches_build(image, expected_build)) {
      return stop(core::Errc::BadValue, "game build is not the one the call sites were checked on");
    }

    auto bcrypt = std::make_unique<BcryptSha256>();
    if (!bcrypt->available()) {
      return stop(core::Errc::NotFound, "BCrypt SHA-256 unavailable");
    }

    const std::filesystem::path save_dir =
        save_dir_override.empty() ? default_save_dir() : save_dir_override;
    if (save_dir.empty()) {
      return stop(core::Errc::NotFound, "APPDATA save directory unavailable");
    }

    // Attach to PR 25's single shared os.getenv IPC hook (no duplicate MidHook with reseed=1 or
    // lua_bridge=1).
    const auto sites = activate_os_getenv_ipc(image, log, expected_build);
    if (!sites) {
      return stop(sites.error(), "os.getenv IPC");
    }

    SaveBridgeChannelConfig ch_cfg;
    ch_cfg.read_engine_update_count = [] { return published_update_count(); };
    ch_cfg.read_fail_closed_reason = [] { return host_join_block_reason(); };
    auto channel = std::make_unique<SaveBridgeChannel>(std::move(ch_cfg));

    SaveProviderConfig cfg;
    cfg.save_dir = save_dir;
    cfg.process_id = static_cast<std::uint32_t>(GetCurrentProcessId());
    cfg.keep_snapshot_on_failure = keep_snapshot_on_failure;
    cfg.on_world_nonce = [log](core::WorldNonce nonce) {
      const bool applied = set_reseed_world_nonce(nonce);
      std::array<char, 128> line{};
      std::snprintf(line.data(), line.size(),
                    "resync: applied world_session_nonce=%llu (reseed=%s)",
                    static_cast<unsigned long long>(nonce), applied ? "updated" : "inactive");
      log(line.data());
    };
    cfg.log = [log](std::string_view msg) {
      const std::string copy(msg);
      log(copy.c_str());
    };
    auto provider = std::make_unique<GameSaveProvider>(*bcrypt, *channel, std::move(cfg));

    SaveBridgeChannel* raw_channel = channel.get();
    shared.bcrypt = std::move(bcrypt);
    shared.channel = std::move(channel);
    shared.provider = std::move(provider);
    shared.save_dir = save_dir;
    register_os_getenv_ipc_route("resync.",
                                 [raw_channel](std::string_view body, std::uint32_t /*thread_id*/) {
                                   return raw_channel->handle_ipc(body);
                                 });
    shared.active.store(true, std::memory_order_release);

    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "resync provider ACTIVE: shared os.getenv IPC sites=%u (BCrypt SHA-256 + B1 host "
                  "reload)",
                  sites->count);
    log(line.data());
    return *sites;
  } catch (...) {
    deactivate_resync_bridge();
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_resync_bridge() noexcept {
  if (g_shared == nullptr) {
    return;
  }
  g_shared->active.store(false, std::memory_order_release);
  try {
    unregister_os_getenv_ipc_route("resync.");
    deactivate_os_getenv_ipc();
    // Destroy provider before channel and bcrypt (reverse dependency order).
    g_shared->provider.reset();
    g_shared->channel.reset();
    g_shared->bcrypt.reset();
  } catch (...) {  // NOLINT: shutting down
  }
}

core::ISaveProvider* active_save_provider() noexcept {
  if (g_shared == nullptr || !g_shared->active.load(std::memory_order_acquire)) {
    return nullptr;
  }
  return g_shared->provider.get();
}

const core::ISha256* active_resync_sha256() noexcept {
  if (g_shared == nullptr || !g_shared->active.load(std::memory_order_acquire)) {
    return nullptr;
  }
  return g_shared->bcrypt.get();
}

std::filesystem::path active_save_dir() noexcept {
  if (g_shared == nullptr || !g_shared->active.load(std::memory_order_acquire)) {
    return {};
  }
  try {
    return g_shared->save_dir;
  } catch (...) {  // NOLINT: bad_alloc on the copy; empty means "unknown"
    return {};
  }
}

SaveBridgeChannel* active_save_bridge_channel() noexcept {
  if (g_shared == nullptr || !g_shared->active.load(std::memory_order_acquire)) {
    return nullptr;
  }
  return g_shared->channel.get();
}

}  // namespace mf3::bridge
