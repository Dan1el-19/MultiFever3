#include "mf3/core/modset/mod_manifest.hpp"

#include <algorithm>
#include <array>
#include <string_view>

#include "mf3/core/net/byte_io.hpp"

namespace mf3::core {

namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {'M', 'F', '3', 'M', 'S', 'E', 'T', 0};

bool has_duplicate_ids(std::vector<const PackageEntry*> entries) {
  std::ranges::sort(entries,
                    [](const PackageEntry* a, const PackageEntry* b) { return a->id < b->id; });
  return std::ranges::adjacent_find(entries, [](const PackageEntry* a, const PackageEntry* b) {
           return a->id == b->id;
         }) != entries.end();
}

std::vector<const PackageEntry*> pointers(std::span<const PackageEntry> entries) {
  std::vector<const PackageEntry*> out;
  out.reserve(entries.size());
  for (const PackageEntry& e : entries) {
    out.push_back(&e);
  }
  return out;
}

Result<void> write_entry(ByteWriter& w, const PackageEntry& e) {
  if (e.id.empty()) {
    return fail(Errc::BadValue);
  }
  std::vector<const PackageFile*> files;
  files.reserve(e.files.size());
  for (const PackageFile& f : e.files) {
    if (!is_valid_package_path(f.path)) {
      return fail(Errc::BadValue);
    }
    files.push_back(&f);
  }
  std::ranges::sort(files,
                    [](const PackageFile* a, const PackageFile* b) { return a->path < b->path; });
  if (std::ranges::adjacent_find(files, [](const PackageFile* a, const PackageFile* b) {
        return a->path == b->path;
      }) != files.end()) {
    return fail(Errc::BadValue);
  }
  w.string(e.id);
  w.u32(e.revision);
  w.hash(e.params_sha256);
  w.u32(static_cast<std::uint32_t>(files.size()));
  for (const PackageFile* f : files) {
    w.string(f->path);
    w.u64(f->size);
    w.hash(f->content_sha256);
  }
  return {};
}

}  // namespace

bool is_valid_package_path(std::string_view path) noexcept {
  if (path.empty() || path.front() == '/' || path.back() == '/') {
    return false;
  }
  std::size_t start = 0;
  while (start <= path.size()) {
    std::size_t end = path.find('/', start);
    if (end == std::string_view::npos) {
      end = path.size();
    }
    const std::string_view seg = path.substr(start, end - start);
    if (seg.empty() || seg == "." || seg == "..") {
      return false;
    }
    start = end + 1;
  }
  return path.find_first_of("\\:") == std::string_view::npos;
}

Result<Bytes> canonical_mod_manifest(const ModSetManifest& manifest) {
  if (has_duplicate_ids(pointers(manifest.mods)) || has_duplicate_ids(pointers(manifest.dlcs))) {
    return fail(Errc::BadValue);
  }
  if (manifest.mods.size() > 0xFFFFFFFFU || manifest.dlcs.size() > 0xFFFFFFFFU) {
    return fail(Errc::TooLarge);
  }
  Bytes out;
  ByteWriter w(out);
  w.raw(kMagic);
  w.u32(kModSetFormat);

  w.u32(static_cast<std::uint32_t>(manifest.mods.size()));
  for (const PackageEntry& m : manifest.mods) {
    if (auto r = write_entry(w, m); !r) {
      return fail(r.error());
    }
  }

  auto dlcs = pointers(manifest.dlcs);
  std::ranges::sort(dlcs,
                    [](const PackageEntry* a, const PackageEntry* b) { return a->id < b->id; });
  w.u32(static_cast<std::uint32_t>(dlcs.size()));
  for (const PackageEntry* d : dlcs) {
    if (auto r = write_entry(w, *d); !r) {
      return fail(r.error());
    }
  }
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  return out;
}

Result<Hash256> mod_manifest_hash(const ISha256& sha, const ModSetManifest& manifest) {
  auto bytes = canonical_mod_manifest(manifest);
  if (!bytes) {
    return fail(bytes.error());
  }
  return sha.compute(*bytes);
}

}  // namespace mf3::core
