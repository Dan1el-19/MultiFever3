#include "mf3/bridge/menu_lobby_service.hpp"

#include <utility>

namespace mf3::bridge {

namespace {

constexpr std::size_t kMaxSaveNameBytes = 255;

bool refused_save_char(char c) noexcept {
  const auto u = static_cast<unsigned char>(c);
  return u < 0x20U || u == 0x7FU || c == '/' || c == '\\' || c == ':';
}

}  // namespace

std::optional<std::filesystem::path> menu_save_file(const std::filesystem::path& save_dir,
                                                    std::string_view name) {
  if (name.empty() || name == "." || name == ".." || name.size() > kMaxSaveNameBytes ||
      save_dir.empty()) {
    return std::nullopt;
  }
  for (const char c : name) {
    if (refused_save_char(c)) return std::nullopt;
  }
  std::string file(name);
  constexpr std::string_view kExt = ".sav";
  if (file.size() <= kExt.size() ||
      file.compare(file.size() - kExt.size(), kExt.size(), kExt) != 0) {
    file += kExt;
  }
  return save_dir / std::filesystem::path(file);
}

std::optional<mf3::core::Hash256> menu_save_sha256(const IFileHasher& hasher,
                                                   const std::filesystem::path& save_dir,
                                                   std::string_view name) {
  const auto file = menu_save_file(save_dir, name);
  if (!file) return std::nullopt;
  auto digest = hasher.hash_file(*file);
  if (!digest) return std::nullopt;
  return digest->sha256;
}

NetMenuLobby::Options MenuLobbyService::lobby_options(Options& options) {
  NetMenuLobby::Options lo;
  lo.host_config = options.host_config;
  lo.client_config = options.client_config;
  const IFileHasher* hasher = options.hasher;
  lo.save_sha256 = [hasher, dir = options.save_dir](
                       const std::string& name) -> std::optional<mf3::core::Hash256> {
    if (hasher == nullptr) return std::nullopt;
    return menu_save_sha256(*hasher, dir, name);
  };
  if (options.clock) lo.clock = options.clock;
  lo.save_provider = options.save_provider;
  lo.resync_sha256 = options.resync_sha256;
  lo.lobby_save_source =
      [dir = options.save_dir](
          const std::string& name,
          const mf3::core::Hash256& hash) -> std::unique_ptr<mf3::core::ILobbySaveSource> {
    const auto file = menu_save_file(dir, name);
    if (!file) return nullptr;
    return std::make_unique<FileLobbySaveSource>(*file, hash);
  };
  lo.lobby_save_sink = &save_sink_;
  lo.lobby_save_sha256 = options.sha;
  lo.run_thread = options.run_threads;
  return lo;
}

MenuLobbyService::MenuLobbyService(Options options)
    : index_(*options.sha, *options.hasher, options.roots, options.modhub_dir),
      save_sink_(options.save_dir),
      lobby_(std::move(options.transport), lobby_options(options)),
      routes_(*options.sha, index_, &lobby_),
      worker_(options.run_threads ? std::make_unique<IndexWorker>(index_) : nullptr) {}

MenuLobbyService::~MenuLobbyService() {
  worker_.reset();  // before the index and the routes that read it
}

std::string MenuLobbyService::handle(std::string_view body) { return routes_.handle(body); }

void MenuLobbyService::pump_once(mf3::net::TimeMs now_ms) {
  while (index_.pump()) {
  }
  lobby_.pump_once(now_ms);
}

MenuSession MenuLobbyService::take_started_session() { return lobby_.take_started_session(); }

bool MenuLobbyService::session_pending() const { return lobby_.session_pending(); }

}  // namespace mf3::bridge
