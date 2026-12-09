#include "mf3/bridge/mod_collect.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <map>
#include <string_view>
#include <system_error>

#include "mf3/bridge/mod_json.hpp"

namespace mf3::bridge {

namespace {

namespace fs = std::filesystem;
using mf3::core::Errc;
using mf3::core::fail;

std::string utf8(const fs::path& p) {
  std::string out;
  for (const char8_t c : p.generic_u8string()) {
    out.push_back(static_cast<char>(c));
  }
  return out;
}

bool read_small_file(const fs::path& p, std::string& out) {
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(p, ec);
  if (ec || size > kMaxModJsonBytes) {
    return false;
  }
  std::ifstream in(p, std::ios::binary);
  if (!in) {
    return false;
  }
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return !in.bad();
}

void scan_root(const fs::path& root, PackageSource source, Installed& out) {
  std::error_code ec;
  if (root.empty() || !fs::is_directory(root, ec)) {
    return;
  }
  std::vector<fs::path> dirs;
  for (fs::directory_iterator it(root, ec); !ec && it != fs::directory_iterator();
       it.increment(ec)) {
    std::error_code dec;
    if (it->is_directory(dec) && !dec) {
      dirs.push_back(it->path());
    }
  }
  std::ranges::sort(dirs);
  for (const fs::path& dir : dirs) {
    const fs::path json = dir / "mod.json";
    std::error_code fec;
    if (!fs::is_regular_file(json, fec)) {
      continue;  // not a package (e.g. texture_cache)
    }
    std::string text;
    if (!read_small_file(json, text)) {
      out.problems.push_back(utf8(json) + ": unreadable");
      continue;
    }
    const auto parsed = parse_mod_json(text);
    if (!parsed) {
      out.problems.push_back(utf8(json) + ": invalid mod.json");
      continue;
    }
    out.packages.push_back(
        InstalledPackage{parsed->mod_id, parsed->revision, parsed->auto_activate, source, dir});
  }
}

bool is_cache_name(std::string_view name) noexcept {
  return name == "_content.json" || name == "texture_metadata_cache.lua";
}

}  // namespace

Installed discover_installed(const ModRoots& roots) { return discover_installed(roots, {}); }

Installed discover_installed(const ModRoots& roots, const fs::path& modhub_dir) {
  Installed out;
  if (!roots.game_dir.empty()) {
    scan_root(roots.game_dir / "mods" / "release", PackageSource::BuiltIn, out);
    scan_root(roots.game_dir / "dlcs", PackageSource::Dlc, out);
  }
  scan_root(roots.user_dir / "mods", PackageSource::User, out);
  scan_root(modhub_dir, PackageSource::ModHub, out);
  std::ranges::sort(out.packages, [](const InstalledPackage& a, const InstalledPackage& b) {
    return a.dir < b.dir;
  });
  return out;
}

mf3::core::Result<FileDigest> WholeFileHasher::hash_file(const fs::path& file) const {
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(file, ec);
  if (ec) {
    return fail(Errc::NotFound);
  }
  if (size > max_bytes_) {
    return fail(Errc::TooLarge);
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    return fail(Errc::NotFound);
  }
  mf3::core::Bytes data(static_cast<std::size_t>(size));
  in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  if (in.bad() || static_cast<std::uintmax_t>(in.gcount()) != size) {
    return fail(Errc::NotFound);
  }
  return FileDigest{size, sha_.compute(data)};
}

bool is_hashed_package_file(std::string_view relative_path) noexcept {
  if (relative_path == "mod.json") {
    return true;
  }
  if (!relative_path.starts_with("content/")) {
    return false;
  }
  const std::size_t slash = relative_path.rfind('/');
  return !is_cache_name(relative_path.substr(slash + 1));
}

mf3::core::Result<std::vector<mf3::core::PackageFile>> hash_package_files(
    const fs::path& dir, const IFileHasher& hasher) {
  std::vector<std::pair<std::string, fs::path>> files;
  std::error_code ec;
  const fs::path json = dir / "mod.json";
  files.emplace_back("mod.json", json);
  const fs::path content = dir / "content";
  if (fs::is_directory(content, ec)) {
    fs::recursive_directory_iterator it(content, ec);
    if (ec) {
      return fail(Errc::NotFound);
    }
    for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) {
        return fail(Errc::NotFound);
      }
      std::error_code fec;
      if (!it->is_regular_file(fec) || fec) {
        continue;  // directories; symbolic links are not followed
      }
      std::string rel = utf8(it->path().lexically_relative(dir));
      if (is_hashed_package_file(rel)) {
        files.emplace_back(std::move(rel), it->path());
      }
    }
  }
  std::ranges::sort(files, [](const auto& a, const auto& b) { return a.first < b.first; });

  std::vector<mf3::core::PackageFile> out;
  out.reserve(files.size());
  for (const auto& [rel, path] : files) {
    if (!mf3::core::is_valid_package_path(rel)) {
      return fail(Errc::BadValue);
    }
    auto digest = hasher.hash_file(path);
    if (!digest) {
      return fail(digest.error());
    }
    out.push_back(mf3::core::PackageFile{rel, digest->size, digest->sha256});
  }
  return out;
}

mf3::core::Result<mf3::core::ModSetManifest> build_manifest(const Installed& installed,
                                                            std::span<const ActiveMod> active,
                                                            const IFileHasher& hasher,
                                                            const mf3::core::ISha256& sha,
                                                            CollectReport& report) {
  using mf3::core::PackageEntry;

  std::map<std::string, std::vector<const InstalledPackage*>> by_id;
  for (const InstalledPackage& p : installed.packages) {
    by_id[p.mod_id].push_back(&p);
  }

  // Resolves one id to exactly one installed package.
  const auto resolve = [&](const std::string& id) -> mf3::core::Result<const InstalledPackage*> {
    const auto it = by_id.find(id);
    if (it == by_id.end()) {
      report.problems.push_back("not installed: " + id);
      return fail(Errc::NotFound);
    }
    if (it->second.size() > 1) {
      report.problems.push_back("installed more than once: " + id);
      return fail(Errc::Ambiguous);
    }
    return it->second.front();
  };

  const auto make_entry = [&](const InstalledPackage& p,
                              const mf3::core::Bytes* params) -> mf3::core::Result<PackageEntry> {
    auto files = hash_package_files(p.dir, hasher);
    if (!files) {
      report.problems.push_back("cannot hash files of: " + p.mod_id);
      return fail(files.error());
    }
    PackageEntry e;
    e.id = p.mod_id;
    e.revision = p.revision;
    if (params != nullptr && !params->empty()) {
      e.params_sha256 = sha.compute(*params);
    }
    e.files = std::move(*files);
    return e;
  };

  mf3::core::ModSetManifest manifest;
  std::vector<std::string> seen;
  std::vector<std::string> dlc_listed;
  for (const ActiveMod& a : active) {
    if (std::ranges::find(seen, a.mod_id) != seen.end()) {
      report.problems.push_back("duplicate in the active list: " + a.mod_id);
      return fail(Errc::BadValue);
    }
    seen.push_back(a.mod_id);
    const auto pkg = resolve(a.mod_id);
    if (!pkg) {
      return fail(pkg.error());
    }
    if ((*pkg)->source == PackageSource::Dlc) {
      dlc_listed.push_back(a.mod_id);  // a DLC listed by the save is a DLC, not a mod
      continue;
    }
    auto entry = make_entry(**pkg, &a.params);
    if (!entry) {
      return fail(entry.error());
    }
    manifest.mods.push_back(std::move(*entry));
  }

  for (const InstalledPackage& p : installed.packages) {
    if (p.source != PackageSource::Dlc) {
      continue;
    }
    const bool listed = std::ranges::find(dlc_listed, p.mod_id) != dlc_listed.end();
    if (!p.auto_activate && !listed) {
      continue;
    }
    const auto pkg = resolve(p.mod_id);  // Ambiguous when the DLC id exists twice
    if (!pkg) {
      return fail(pkg.error());
    }
    auto entry = make_entry(**pkg, nullptr);
    if (!entry) {
      return fail(entry.error());
    }
    manifest.dlcs.push_back(std::move(*entry));
  }
  return manifest;
}

}  // namespace mf3::bridge
