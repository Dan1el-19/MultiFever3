#include "mf3/bridge/symbol_resolver.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

namespace mf3::bridge {
namespace {

using core::Errc;
using core::fail;
using core::Result;

constexpr std::uint32_t kMaxMakeSeedSize = 0x200;
constexpr std::uint32_t kExecutable = 0x20000000;
constexpr int kMaxUnwindChain = 32;
// x64 opcodes and ModRM bytes; typed so they convert to uint8_t without warnings.
constexpr std::uint8_t kCallRel32 = 0xE8;
constexpr std::uint8_t kGroup5 = 0xFF;
constexpr std::uint8_t kCallRipMemory = 0x15;
constexpr std::uint8_t kJmpRipMemory = 0x25;

// Bounds-checked little-endian reads; out of range reads yield nothing.
class Image {
 public:
  explicit Image(std::span<const std::byte> bytes) noexcept : bytes_(bytes) {}

  [[nodiscard]] std::optional<std::uint64_t> read(std::uint64_t at, unsigned width) const noexcept {
    if (at > bytes_.size() || bytes_.size() - at < width) return std::nullopt;
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
      value |= std::to_integer<std::uint64_t>(bytes_[at + i]) << (8 * i);
    }
    return value;
  }
  // Zero when out of range: every use treats zero as "nothing there".
  [[nodiscard]] std::uint8_t u8(std::uint64_t at) const noexcept {
    return static_cast<std::uint8_t>(read(at, 1).value_or(0));
  }
  [[nodiscard]] std::uint16_t u16(std::uint64_t at) const noexcept {
    return static_cast<std::uint16_t>(read(at, 2).value_or(0));
  }
  [[nodiscard]] std::uint32_t u32(std::uint64_t at) const noexcept {
    return static_cast<std::uint32_t>(read(at, 4).value_or(0));
  }
  [[nodiscard]] std::uint64_t u64(std::uint64_t at) const noexcept {
    return read(at, 8).value_or(0);
  }
  [[nodiscard]] std::uint64_t size() const noexcept { return bytes_.size(); }

  // Target of a rel32 operand at `operand` for an instruction ending after it.
  [[nodiscard]] std::uint32_t rel32_target(std::uint32_t operand) const noexcept {
    return operand + 4 + u32(operand);
  }

  [[nodiscard]] bool string_equals(std::uint64_t at, std::string_view expected) const noexcept {
    for (const char c : expected) {
      if (u8(at++) != static_cast<std::uint8_t>(c)) return false;
    }
    return read(at, 1) == 0U;
  }

 private:
  std::span<const std::byte> bytes_;
};

struct Range {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
};

struct RuntimeFunction {
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  std::uint32_t unwind = 0;
};

struct Layout {
  std::vector<Range> code;
  std::uint32_t import_dir = 0;
  std::uint32_t exception_dir = 0;
  std::uint32_t exception_size = 0;
};

Result<Layout> parse_headers(const Image& image) {
  if (image.u16(0) != 0x5A4D) return fail(Errc::BadValue);
  const std::uint64_t pe = image.u32(0x3C);
  if (image.read(pe, 4) != 0x00004550U) return fail(Errc::BadValue);
  const std::uint16_t sections = image.u16(pe + 6);
  const std::uint16_t optional_size = image.u16(pe + 20);
  const std::uint64_t optional = pe + 24;
  if (image.u16(optional) != 0x20B || image.u32(optional + 108) < 4) return fail(Errc::BadValue);

  Layout layout;
  layout.import_dir = image.u32(optional + 112 + 8);
  layout.exception_dir = image.u32(optional + 112 + 24);
  layout.exception_size = image.u32(optional + 112 + 28);
  for (std::uint16_t i = 0; i < sections; ++i) {
    const std::uint64_t header = optional + optional_size + 40ULL * i;
    if (!image.read(header, 40)) return fail(Errc::BadValue);
    if ((image.u32(header + 36) & kExecutable) == 0) continue;
    const std::uint64_t begin = image.u32(header + 12);
    const std::uint64_t end = std::min<std::uint64_t>(begin + image.u32(header + 8), image.size());
    if (begin < end) {
      layout.code.push_back(
          {.begin = static_cast<std::uint32_t>(begin), .end = static_cast<std::uint32_t>(end)});
    }
  }
  return layout;
}

// RVA of the import address table slot of `name`, in any imported DLL.
std::optional<std::uint32_t> import_slot(const Image& image, std::uint32_t directory,
                                         std::string_view name) {
  if (directory == 0) return std::nullopt;
  for (std::uint64_t entry = directory; image.u32(entry + 12) != 0; entry += 20) {
    const std::uint32_t thunks = image.u32(entry + 16);
    // The lookup table keeps the names after the loader overwrites the IAT.
    const std::uint32_t lookup = image.u32(entry) != 0 ? image.u32(entry) : thunks;
    for (std::uint32_t i = 0;; ++i) {
      const std::uint64_t item = image.u64(std::uint64_t{lookup} + 8ULL * i);
      if (item == 0) break;
      const bool by_ordinal = (item >> 63U) != 0;
      if (!by_ordinal && image.string_equals((item & 0x7FFFFFFFU) + 2, name)) {
        return thunks + 8 * i;
      }
    }
  }
  return std::nullopt;
}

// Functions from .pdata, with chained chunks attributed to their primary entry.
class Functions {
 public:
  Functions(const Image& image, const Layout& layout) {
    const std::uint32_t count = layout.exception_size / 12;
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint64_t at = std::uint64_t{layout.exception_dir} + 12ULL * i;
      if (!image.read(at, 12)) break;
      const RuntimeFunction chunk = entry(image, at);
      if (chunk.begin == 0 || chunk.end <= chunk.begin) continue;
      chunks_.push_back(
          {.begin = chunk.begin, .end = chunk.end, .owner = primary(image, chunk).begin});
    }
    std::ranges::sort(chunks_, {}, &Chunk::begin);
    for (const Chunk& c : chunks_) bodies_[c.owner].push_back({.begin = c.begin, .end = c.end});
  }

  // Start of the function containing `rva`.
  [[nodiscard]] std::optional<std::uint32_t> owner(std::uint32_t rva) const {
    auto next = std::ranges::upper_bound(chunks_, rva, {}, &Chunk::begin);
    if (next == chunks_.begin()) return std::nullopt;
    --next;
    if (rva >= next->end) return std::nullopt;
    return next->owner;
  }

  [[nodiscard]] const std::vector<Range>& body(std::uint32_t start) const {
    return bodies_.at(start);
  }

 private:
  struct Chunk {
    std::uint32_t begin;
    std::uint32_t end;
    std::uint32_t owner;
  };

  static RuntimeFunction entry(const Image& image, std::uint64_t at) {
    return {.begin = image.u32(at), .end = image.u32(at + 4), .unwind = image.u32(at + 8)};
  }

  static RuntimeFunction primary(const Image& image, RuntimeFunction f) {
    constexpr unsigned kChainInfo = 0x4;  // UNW_FLAG_CHAININFO
    for (int depth = 0; depth < kMaxUnwindChain; ++depth) {
      const unsigned flags = unsigned{image.u8(f.unwind)} >> 3U;
      if ((flags & kChainInfo) == 0) break;
      const std::uint32_t codes = image.u8(std::uint64_t{f.unwind} + 2);
      const RuntimeFunction parent =
          entry(image, std::uint64_t{f.unwind} + 4 + 2ULL * ((codes + 1) & ~1U));
      if (parent.begin == 0) break;
      f = parent;
    }
    return f;
  }

  std::vector<Chunk> chunks_;
  std::map<std::uint32_t, std::vector<Range>> bodies_;
};

// Calls `visit(instruction_rva)` wherever the code holds `first` (and `second`).
template <class Visit>
void for_each_opcode(const Image& image, const Layout& layout, std::uint8_t first,
                     std::optional<std::uint8_t> second, std::uint32_t length, Visit visit) {
  for (const Range& range : layout.code) {
    for (std::uint64_t at = range.begin; at + length <= range.end; ++at) {
      const auto rva = static_cast<std::uint32_t>(at);
      if (image.u8(rva) != first) continue;
      if (second && image.u8(at + 1) != *second) continue;
      visit(rva);
    }
  }
}

// RIP-relative `lea r64, [target]` anywhere in the function body.
bool takes_address_of(const Image& image, const std::vector<Range>& body, std::uint32_t target) {
  for (const Range& range : body) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      const std::uint8_t rex = image.u8(at);
      if ((rex != 0x48 && rex != 0x4C) || image.u8(at + 1) != 0x8D) continue;
      if ((unsigned{image.u8(at + 2)} & 0xC7U) != 0x05U) continue;
      if (image.rel32_target(static_cast<std::uint32_t>(at + 3)) == target) return true;
    }
  }
  return false;
}

}  // namespace

core::Result<MakeSeedTargets> resolve_makeseed(std::span<const std::byte> bytes) {
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return fail(layout.error());
  const auto time_slot = import_slot(image, layout->import_dir, "_time64");
  if (!time_slot) return fail(Errc::NotFound);
  const std::uint32_t slot = *time_slot;
  const Functions functions(image, *layout);

  // Import thunks (`jmp [slot]`, optionally with a REX.W prefix).
  std::set<std::uint32_t> thunks;
  for_each_opcode(image, *layout, kGroup5, kJmpRipMemory, 6, [&](std::uint32_t at) {
    if (image.rel32_target(at + 2) != slot) return;
    thunks.insert(at);
    if (at > 0 && image.u8(at - 1) == 0x48) thunks.insert(at - 1);
  });

  // Functions calling _time64, directly or through a thunk.
  std::set<std::uint32_t> candidates;
  const auto add_candidate = [&](std::uint32_t site) {
    if (const auto start = functions.owner(site)) candidates.insert(*start);
  };
  for_each_opcode(image, *layout, kGroup5, kCallRipMemory, 6, [&](std::uint32_t at) {
    if (image.rel32_target(at + 2) == slot) add_candidate(at);
  });
  for_each_opcode(image, *layout, kCallRel32, std::nullopt, 5, [&](std::uint32_t at) {
    if (thunks.contains(image.rel32_target(at + 1))) add_candidate(at);
  });

  std::map<std::uint32_t, std::vector<std::uint32_t>> call_sites;
  for_each_opcode(image, *layout, kCallRel32, std::nullopt, 5, [&](std::uint32_t at) {
    const std::uint32_t target = image.rel32_target(at + 1);
    if (candidates.contains(target)) call_sites[target].push_back(at);
  });

  std::vector<MakeSeedTargets> matches;
  for (const std::uint32_t candidate : candidates) {
    const auto sites = call_sites.find(candidate);
    if (sites == call_sites.end() || sites->second.size() != 1) continue;
    const auto owner = functions.owner(sites->second.front());
    if (!owner || *owner == candidate) continue;
    const std::uint32_t caller = *owner;
    std::uint64_t size = 0;
    for (const Range& r : functions.body(candidate)) size += r.end - r.begin;
    if (size > kMaxMakeSeedSize) continue;
    if (!takes_address_of(image, functions.body(candidate), caller)) continue;
    matches.push_back({.makeseed_rva = candidate, .lua_newstate_rva = caller});
  }

  if (matches.empty()) return fail(Errc::NotFound);
  if (matches.size() > 1) return fail(Errc::Ambiguous);
  return matches.front();
}

}  // namespace mf3::bridge
