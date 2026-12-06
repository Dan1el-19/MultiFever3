#include "mf3/bridge/handshake_hashes.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <set>
#include <system_error>
#include <utility>

#include "mf3/core/modset/mod_manifest.hpp"
#include "mf3/core/net/handshake.hpp"

namespace mf3::bridge {
namespace {

std::mutex g_hooks_mutex;
std::set<std::string>& hook_set() {
  static std::set<std::string> ids;  // only touched under g_hooks_mutex
  return ids;
}

std::string_view trim(std::string_view text) noexcept {
  constexpr std::string_view kBlanks = " \t\r\n";
  const auto first = text.find_first_not_of(kBlanks);
  if (first == std::string_view::npos) return {};
  return text.substr(first, text.find_last_not_of(kBlanks) - first + 1);
}

// Streams the file through the hash: never held in memory whole (saves are tens of MB).
mf3::core::Result<mf3::core::Hash256> hash_save_file(const std::filesystem::path& path,
                                                     const mf3::core::ISha256& sha) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return mf3::core::fail(mf3::core::Errc::NotFound);
  auto stream = sha.create_stream();
  std::array<char, 1U << 16U> buffer{};
  while (in) {
    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = in.gcount();
    if (got > 0) {
      stream->update(std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(buffer.data()), static_cast<std::size_t>(got)));
    }
  }
  if (in.bad()) return mf3::core::fail(mf3::core::Errc::NotFound);
  return stream->finalize();
}

std::string join(const std::vector<std::string>& items, std::size_t limit) {
  std::string out;
  for (std::size_t i = 0; i < items.size() && i < limit; ++i) {
    if (i != 0) out += "; ";
    out += items[i];
  }
  if (items.size() > limit) out += "; ...";
  return out;
}

}  // namespace

void note_active_hook(std::string_view id) noexcept {
  if (id.empty()) return;
  try {
    const std::lock_guard lock(g_hooks_mutex);
    hook_set().emplace(id);
  } catch (...) {  // NOLINT(bugprone-empty-catch): a missing id makes the hash differ: fail-closed
  }
}

std::vector<std::string> active_hook_ids() {
  const std::lock_guard lock(g_hooks_mutex);
  return {hook_set().begin(), hook_set().end()};  // std::set: sorted
}

void clear_active_hooks_for_test() {
  const std::lock_guard lock(g_hooks_mutex);
  hook_set().clear();
}

ModSelection parse_mod_selection(std::string_view value) {
  ModSelection out;
  value = trim(value);
  if (value.empty() || value == "installed") return out;
  out.kind = ModSelection::Kind::List;
  if (value == "none") return out;
  while (!value.empty()) {
    const auto comma = value.find(',');
    const std::string_view item = trim(value.substr(0, comma));
    if (!item.empty()) out.ids.emplace_back(item);
    value.remove_prefix(comma == std::string_view::npos ? value.size() : comma + 1);
  }
  return out;
}

std::string short_hex(const mf3::core::Hash256& hash, std::size_t bytes) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < bytes && i < hash.size(); ++i) {
    out += kDigits[hash[i] >> 4U];
    out += kDigits[hash[i] & 0x0FU];
  }
  return out;
}

mf3::core::Result<HandshakeHashes> compute_handshake_hashes(const HandshakeInputs& inputs,
                                                            const mf3::core::ISha256& sha,
                                                            const IFileHasher& hasher,
                                                            std::string& error) {
  using mf3::core::Errc;
  HandshakeHashes out;

  // 1. Hooks.
  const auto hook =
      mf3::core::hook_set_hash(sha, inputs.game_build, inputs.mf3_version, inputs.hook_ids);
  if (!hook) {
    error = "hook set: invalid id list";
    return mf3::core::fail(hook.error());
  }
  out.hook_set = *hook;

  // 2. Mods.
  const Installed installed = discover_installed(inputs.roots);
  std::vector<ActiveMod> active;
  if (inputs.mods.kind == ModSelection::Kind::Installed) {
    for (const InstalledPackage& p : installed.packages) {
      if (p.source != PackageSource::Dlc) active.push_back(ActiveMod{p.mod_id, {}});
    }
    std::ranges::sort(active,
                      [](const ActiveMod& a, const ActiveMod& b) { return a.mod_id < b.mod_id; });
  } else {
    for (const std::string& id : inputs.mods.ids) active.push_back(ActiveMod{id, {}});
  }
  CollectReport report;
  auto manifest = build_manifest(installed, active, hasher, sha, report);
  if (!manifest) {
    error = "mod set: " + join(report.problems, 5);
    if (report.problems.empty()) error += "cannot collect";
    if (!installed.problems.empty()) error += " (unreadable: " + join(installed.problems, 3) + ")";
    return mf3::core::fail(manifest.error());
  }
  const auto mod_hash = mf3::core::mod_manifest_hash(sha, *manifest);
  if (!mod_hash) {
    error = "mod set: cannot build the digest";
    return mf3::core::fail(mod_hash.error());
  }
  out.mod_set = *mod_hash;
  out.mod_count = manifest->mods.size();
  out.dlc_count = manifest->dlcs.size();
  for (const auto& e : manifest->mods) out.mod_file_count += e.files.size();
  for (const auto& e : manifest->dlcs) out.mod_file_count += e.files.size();

  // 3. Save.
  if (!inputs.save_path.empty()) {
    const auto digest = hash_save_file(inputs.save_path, sha);
    if (!digest) {
      error = "save: cannot read " + inputs.save_path.string();
      return mf3::core::fail(Errc::NotFound);
    }
    out.save = *digest;
    out.save_verified = true;
  }
  return out;
}

AsyncHandshakeHashes::AsyncHandshakeHashes(HandshakeInputs inputs, const mf3::core::ISha256& sha,
                                           const IFileHasher& hasher)
    : worker_([this, in = std::move(inputs), &sha, &hasher]() { run(in, sha, hasher); }) {}

AsyncHandshakeHashes::~AsyncHandshakeHashes() {
  if (worker_.joinable()) worker_.join();
}

void AsyncHandshakeHashes::run(const HandshakeInputs& inputs, const mf3::core::ISha256& sha,
                               const IFileHasher& hasher) {
  HashPoll poll;
  try {
    std::string error;
    auto hashes = compute_handshake_hashes(inputs, sha, hasher, error);
    if (hashes) {
      poll.state = HashPollState::Ready;
      poll.hashes = *hashes;
    } else {
      poll.state = HashPollState::Failed;
      poll.error = error.empty() ? "handshake hashes failed" : std::move(error);
    }
  } catch (...) {
    poll.state = HashPollState::Failed;
    poll.error = "handshake hashes: exception";
  }
  const std::lock_guard lock(mutex_);
  result_ = std::move(poll);
}

HashPoll AsyncHandshakeHashes::poll() {
  const std::lock_guard lock(mutex_);
  return result_;
}

}  // namespace mf3::bridge
