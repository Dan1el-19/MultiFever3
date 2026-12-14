#include "mf3/bridge/symbol_resolver.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/bridge/command_capture.hpp"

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
constexpr std::uint8_t kJmpRel32 = 0xE9;
constexpr std::uint8_t kGroup5 = 0xFF;
constexpr std::uint8_t kCallRipMemory = 0x15;
constexpr std::uint8_t kJmpRipMemory = 0x25;
// A `boost::function` thunk is a few instructions: its jump starts this close.
constexpr std::uint32_t kMaxThunkPrefix = 15;
constexpr std::string_view kAddLambdaName = "CommandList::Add::<lambda_1>::operator ()";
constexpr std::string_view kCrossCheckFile = "Bulldozer.cpp";
constexpr std::string_view kScriptDescLookup =
    "ResTypeRep<struct GameScriptDesc,int>::FindExisting";
constexpr std::string_view kThreadPoolFile = "framework/core/ThreadPool.h";
constexpr std::string_view kGameTimeChanged = "CGameTime::GameTimeChanged";
constexpr std::string_view kGameTimeGetDate = "CGameTime::GetDate";
constexpr std::string_view kScriptCallbackMarker = "UseFunctionAndCallScriptCreateParamFn";
constexpr std::string_view kScriptRepFile = "ScriptRep.cpp";
// UI::CGameUI::AutoSave (docs/re_notes/game_autosave_40444.md, D-160).
constexpr std::string_view kAutoSaveName = "UI::CGameUI::AutoSave";
constexpr std::string_view kAutoSaveAssertion = "!IsCurrentlySaving()";
constexpr std::string_view kAutoSaveOverlay = "Autosave...";
constexpr std::string_view kAutoSaveLambda = "UI::CGameUI::AutoSave::<lambda_1>::operator ()";
constexpr std::string_view kAutoSaveLambdaAssertion = "IsCurrentlySaving()";
// Slot of `_Do_call` in the vtable of a std::function implementation.
constexpr std::uint64_t kDoCallSlotOffset = 16;

// Bounds-checked little-endian reads; out of range reads yield nothing.
class Image {
 public:
  explicit Image(std::span<const std::byte> bytes) noexcept : bytes_(bytes) {}

  // `width` may exceed 8 when the call only checks that a range is inside the image (a header or
  // table entry); only the first 8 bytes enter the value, as a shift by 64 or more is undefined.
  [[nodiscard]] std::optional<std::uint64_t> read(std::uint64_t at, unsigned width) const noexcept {
    if (at > bytes_.size() || bytes_.size() - at < width) return std::nullopt;
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width && i < 8; ++i) {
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
  std::vector<Range> data;  // every non-executable section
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
    const bool executable = (image.u32(header + 36) & kExecutable) != 0;
    const std::uint64_t begin = image.u32(header + 12);
    const std::uint64_t end = std::min<std::uint64_t>(begin + image.u32(header + 8), image.size());
    if (begin < end) {
      (executable ? layout.code : layout.data)
          .push_back(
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

// RVAs of the NUL terminated strings in the data sections for which `match`
// holds and that contain `needle`.
template <class Match>
std::set<std::uint32_t> find_strings(std::span<const std::byte> bytes, const Layout& layout,
                                     std::string_view needle, Match match) {
  std::set<std::uint32_t> found;
  const std::string_view all(reinterpret_cast<const char*>(bytes.data()),  // NOLINT: bytes as text
                             bytes.size());
  for (const Range& range : layout.data) {
    const std::string_view section = all.substr(range.begin, range.end - range.begin);
    for (auto at = section.find(needle); at != std::string_view::npos;
         at = section.find(needle, at + 1)) {
      std::size_t start = at;
      while (start > 0 && section[start - 1] != '\0') --start;
      const std::size_t end = section.find('\0', at);
      if (end == std::string_view::npos) break;
      if (match(section.substr(start, end - start))) {
        found.insert(range.begin + static_cast<std::uint32_t>(start));
      }
    }
  }
  return found;
}

// Functions that take the address of one of `targets` with `lea`.
std::set<std::uint32_t> functions_taking(const Image& image, const Layout& layout,
                                         const Functions& functions,
                                         const std::set<std::uint32_t>& targets) {
  std::set<std::uint32_t> owners;
  for (const Range& range : layout.code) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      if (image.u8(at + 1) != 0x8D) continue;
      const std::uint8_t rex = image.u8(at);
      if ((rex != 0x48 && rex != 0x4C) || (unsigned{image.u8(at + 2)} & 0xC7U) != 0x05U) continue;
      if (!targets.contains(image.rel32_target(static_cast<std::uint32_t>(at + 3)))) continue;
      if (const auto owner = functions.owner(static_cast<std::uint32_t>(at))) owners.insert(*owner);
    }
  }
  return owners;
}

// Sites of `call rel32` and `jmp rel32` to `target`.
std::vector<std::uint32_t> branches_to(const Image& image, const Layout& layout,
                                       std::uint32_t target) {
  std::vector<std::uint32_t> sites;
  for (const Range& range : layout.code) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const std::uint8_t opcode = image.u8(at);
      if (opcode != kCallRel32 && opcode != kJmpRel32) continue;
      const auto rva = static_cast<std::uint32_t>(at);
      if (image.rel32_target(rva + 1) == target) sites.push_back(rva);
    }
  }
  return sites;
}

// Other functions with a direct call or tail jump to `target`.
std::set<std::uint32_t> callers_of(const Image& image, const Layout& layout,
                                   const Functions& functions, std::uint32_t target) {
  std::set<std::uint32_t> callers;
  for (const std::uint32_t site : branches_to(image, layout, target)) {
    const auto owner = functions.owner(site);
    if (owner && *owner != target) callers.insert(*owner);
  }
  return callers;
}

// For each of `targets`, the functions with a direct call or tail jump to it.
std::map<std::uint32_t, std::set<std::uint32_t>> callers_of_each(
    const Image& image, const Layout& layout, const Functions& functions,
    const std::set<std::uint32_t>& targets) {
  std::map<std::uint32_t, std::set<std::uint32_t>> callers;
  for (const Range& range : layout.code) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const std::uint8_t opcode = image.u8(at);
      if (opcode != kCallRel32 && opcode != kJmpRel32) continue;
      const auto rva = static_cast<std::uint32_t>(at);
      const std::uint32_t target = image.rel32_target(rva + 1);
      if (!targets.contains(target)) continue;
      const auto owner = functions.owner(rva);
      if (owner && *owner != target) callers[target].insert(*owner);
    }
  }
  return callers;
}

// Exact-match NUL-terminated string predicate.
auto equals_str(std::string_view expected) {
  return [expected](std::string_view s) { return s == expected; };
}

// Functions that reference any of `targets` via RIP-relative `LEA` or RIP-relative
// SIMD load (`VMOVUPS`/`VMOVDQU`/`MOVUPS`/`MOVDQU`, emitted by MSVC for inline
// short-string initialization such as `"GameScriptSystem Pool"`).
std::set<std::uint32_t> functions_referencing_data(const Image& image, const Layout& layout,
                                                   const Functions& functions,
                                                   const std::set<std::uint32_t>& targets) {
  std::set<std::uint32_t> owners;
  const auto record = [&](std::uint32_t site, std::uint32_t disp_at) {
    if (!targets.contains(image.rel32_target(disp_at))) return;
    if (const auto owner = functions.owner(site)) owners.insert(*owner);
  };
  for (const Range& range : layout.code) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      const auto rva = static_cast<std::uint32_t>(at);
      const std::uint8_t b0 = image.u8(at);
      const std::uint8_t b1 = image.u8(at + 1);
      if ((((b0 == 0x48 || b0 == 0x4C) && b1 == 0x8D) ||
           (b0 == 0x0F && (b1 == 0x10 || b1 == 0x6F))) &&
          (unsigned{image.u8(at + 2)} & 0xC7U) == 0x05U) {
        record(rva, rva + 3);
      } else if (b0 == 0xC5 && at + 8 <= range.end) {
        const std::uint8_t op = image.u8(at + 2);
        if ((op == 0x10 || op == 0x6F) && (unsigned{image.u8(at + 3)} & 0xC7U) == 0x05U) {
          record(rva, rva + 4);
        }
      } else if (b0 == 0xC4 && at + 9 <= range.end && (unsigned{b1} & 0x1FU) == 0x01U) {
        const std::uint8_t op = image.u8(at + 3);
        if ((op == 0x10 || op == 0x6F) && (unsigned{image.u8(at + 4)} & 0xC7U) == 0x05U) {
          record(rva, rva + 5);
        }
      }
    }
  }
  return owners;
}

// Sorted (site, target) pairs for all RIP-relative `LEA` instructions in `fn`.
std::vector<std::pair<std::uint32_t, std::uint32_t>> leas_in_function(const Image& image,
                                                                      const Functions& functions,
                                                                      std::uint32_t fn) {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> leas;
  for (const Range& range : functions.body(fn)) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      if (image.u8(at + 1) != 0x8D) continue;
      const std::uint8_t rex = image.u8(at);
      if ((rex != 0x48 && rex != 0x4C) || (unsigned{image.u8(at + 2)} & 0xC7U) != 0x05U) continue;
      leas.emplace_back(static_cast<std::uint32_t>(at),
                        image.rel32_target(static_cast<std::uint32_t>(at + 3)));
    }
  }
  std::ranges::sort(leas);
  return leas;
}

// `jmp qword ptr [rip + disp32]` thunks pointing to IAT slot `slot`.
std::vector<std::uint32_t> jmp_iat_thunks(const Image& image, const Layout& layout,
                                          std::uint32_t slot) {
  std::vector<std::uint32_t> out;
  for_each_opcode(image, layout, kGroup5, kJmpRipMemory, 6, [&](std::uint32_t at) {
    if (image.rel32_target(at + 2) == slot) out.push_back(at);
  });
  std::ranges::sort(out);
  return out;
}

// Direct `.pdata` callees of `fn`: `(site, target)` in ascending site order.
std::vector<std::pair<std::uint32_t, std::uint32_t>> direct_callees_of(
    const Image& image, const Functions& functions, std::uint32_t fn,
    bool include_tail_jmp = false) {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> found;
  for (const Range& range : functions.body(fn)) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const std::uint8_t opcode = image.u8(at);
      if (opcode != kCallRel32 && !(include_tail_jmp && opcode == kJmpRel32)) continue;
      const std::uint32_t target = image.rel32_target(static_cast<std::uint32_t>(at + 1));
      const auto owner = functions.owner(target);
      if (owner && *owner == target && target != fn) {
        found.emplace_back(static_cast<std::uint32_t>(at), target);
      }
    }
  }
  std::ranges::sort(found);
  return found;
}

bool function_calls_target(const Image& image, const Functions& functions, std::uint32_t fn,
                           std::uint32_t target_rva) {
  for (const Range& range : functions.body(fn)) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      if (image.u8(at) == kCallRel32 &&
          image.rel32_target(static_cast<std::uint32_t>(at + 1)) == target_rva) {
        return true;
      }
    }
  }
  return false;
}

bool function_calls_import(const Image& image, const Functions& functions, std::uint32_t fn,
                           std::uint32_t slot, const std::vector<std::uint32_t>& iat_thunks) {
  for (const Range& range : functions.body(fn)) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const std::uint8_t op = image.u8(at);
      if (op == kCallRel32) {
        const std::uint32_t target = image.rel32_target(static_cast<std::uint32_t>(at + 1));
        if (std::ranges::find(iat_thunks, target) != iat_thunks.end()) return true;
      } else if (op == kGroup5 && at + 6 <= range.end) {
        const std::uint8_t modrm = image.u8(at + 1);
        if ((modrm == kCallRipMemory || modrm == kJmpRipMemory) &&
            image.rel32_target(static_cast<std::uint32_t>(at + 2)) == slot) {
          return true;
        }
      }
    }
  }
  return false;
}

// The single element of `candidates`; NotFound or Ambiguous otherwise.
template <class Container>
Result<std::uint32_t> only(const Container& candidates) {
  if (candidates.empty()) return fail(Errc::NotFound);
  if (candidates.size() > 1) return fail(Errc::Ambiguous);
  return std::uint32_t{*candidates.begin()};
}

// Resolves exact string `name` (must occur once in data sections) and its unique
// enclosing `.pdata` function via RIP-relative `LEA` (or SIMD load when `allow_simd`).
Result<std::uint32_t> resolve_unique_string_fn(std::span<const std::byte> bytes, const Image& image,
                                               const Layout& layout, const Functions& functions,
                                               std::string_view name, bool allow_simd = false) {
  const auto strings = find_strings(bytes, layout, name, equals_str(name));
  const auto str_rva = only(strings);
  if (!str_rva) return fail(str_rva.error());
  const std::set<std::uint32_t> single{*str_rva};
  const auto fns = allow_simd ? functions_referencing_data(image, layout, functions, single)
                              : functions_taking(image, layout, functions, single);
  return only(fns);
}

// Sites of RIP-relative `lea r64, [target]` anywhere in the code.
std::vector<std::uint32_t> lea_sites(const Image& image, const Layout& layout,
                                     std::uint32_t target) {
  std::vector<std::uint32_t> sites;
  for (const Range& range : layout.code) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      if (image.u8(at + 1) != 0x8D) continue;
      const std::uint8_t rex = image.u8(at);
      if ((rex != 0x48 && rex != 0x4C) || (unsigned{image.u8(at + 2)} & 0xC7U) != 0x05U) continue;
      if (image.rel32_target(static_cast<std::uint32_t>(at + 3)) == target) {
        sites.push_back(static_cast<std::uint32_t>(at));
      }
    }
  }
  return sites;
}

// Exact string `name` once in the data sections, one `lea` of it in the code: the `.pdata`
// function that holds that `lea`.
Result<std::uint32_t> function_of_single_lea(std::span<const std::byte> bytes, const Image& image,
                                             const Layout& layout, const Functions& functions,
                                             std::string_view name) {
  const auto str_rva = only(find_strings(bytes, layout, name, equals_str(name)));
  if (!str_rva) return fail(str_rva.error());
  const auto site = only(lea_sites(image, layout, *str_rva));
  if (!site) return fail(site.error());
  const auto owner = functions.owner(*site);
  if (!owner) return fail(Errc::NotFound);
  return *owner;
}

Result<GameTimeTargets> resolve_game_time_targets_impl(std::span<const std::byte> bytes,
                                                       const Image& image, const Layout& layout,
                                                       const Functions& functions,
                                                       const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const auto changed = resolve_unique_string_fn(bytes, image, layout, functions, kGameTimeChanged);
  if (!changed) return stop(changed.error(), "GameTimeChanged string");
  const auto date = resolve_unique_string_fn(bytes, image, layout, functions, kGameTimeGetDate);
  if (!date) return stop(date.error(), "GetDate string");

  const auto first_target = [&](std::uint32_t function) -> std::optional<std::uint32_t> {
    std::optional<std::uint32_t> best;
    std::uint32_t best_site = 0;
    for (const Range& range : functions.body(function)) {
      for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
        if (image.u8(at) != kCallRel32) continue;
        const auto rva = static_cast<std::uint32_t>(at);
        if (!best || rva < best_site) {
          best = image.rel32_target(rva + 1);
          best_site = rva;
        }
        break;
      }
    }
    return best;
  };
  const auto from_changed = first_target(*changed);
  const auto from_date = first_target(*date);
  if (!from_changed || !from_date) return stop(Errc::NotFound, "component getter call");
  if (*from_changed != *from_date) return stop(Errc::Ambiguous, "component getter differs");
  return GameTimeTargets{.changed_rva = *changed, .getter_rva = *from_changed};
}

}  // namespace

core::Result<CommandAddTargets> resolve_command_list_add(std::span<const std::byte> bytes,
                                                         std::uint64_t image_base,
                                                         const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  const auto names = find_strings(bytes, *layout, kAddLambdaName,
                                  [](std::string_view s) { return s == kAddLambdaName; });
  const auto lambda = only(functions_taking(image, *layout, functions, names));
  if (!lambda) return stop(lambda.error(), "lambda name string");

  const auto jump = only(branches_to(image, *layout, *lambda));
  if (!jump) return stop(jump.error(), "jump to the lambda");

  // Pointers in the data sections to the thunk that ends in that jump.
  std::vector<std::uint32_t> slots;
  for (const Range& range : layout->data) {
    const std::uint64_t first = (std::uint64_t{range.begin} + 7) & ~std::uint64_t{7};
    for (std::uint64_t at = first; at + 8 <= range.end; at += 8) {
      const std::uint64_t pointed = image.u64(at) - image_base;
      if (pointed <= *jump && *jump - pointed <= kMaxThunkPrefix) {
        slots.push_back(static_cast<std::uint32_t>(at));
      }
    }
  }
  const auto slot = only(slots);
  if (!slot) return stop(slot.error(), "pointer to the thunk");
  if (*slot < 8) return stop(Errc::NotFound, "pointer to the thunk");

  // The invoker is the second field of the vtable; code refers to the first.
  const auto builder = only(functions_taking(image, *layout, functions, {*slot - 8}));
  if (!builder) return stop(builder.error(), "function using the vtable");
  const auto wrapper = only(callers_of(image, *layout, functions, *builder));
  if (!wrapper) return stop(wrapper.error(), "caller of the vtable user");
  const auto add = only(callers_of(image, *layout, functions, *wrapper));
  if (!add) return stop(add.error(), "caller of the caller");
  if (*add == *lambda || *add == *builder || *add == *wrapper) {
    return stop(Errc::NotFound, "call chain loops");
  }

  const auto callers = callers_of(image, *layout, functions, *add);
  if (callers.size() < kMinAddCallers) return stop(Errc::NotFound, "too few callers");

  const auto paths = find_strings(bytes, *layout, kCrossCheckFile, [](std::string_view s) {
    if (!s.ends_with(kCrossCheckFile)) return false;
    if (s.size() == kCrossCheckFile.size()) return true;
    const char before = s[s.size() - kCrossCheckFile.size() - 1];
    return before == '\\' || before == '/';
  });
  const auto bulldozer = functions_taking(image, *layout, functions, paths);
  if (std::ranges::none_of(bulldozer, [&](std::uint32_t f) { return callers.contains(f); })) {
    return stop(Errc::NotFound, "no Bulldozer.cpp function calls it");
  }

  return CommandAddTargets{.add_rva = *add,
                           .lambda_rva = *lambda,
                           .callers = static_cast<std::uint32_t>(callers.size())};
}

core::Result<ScriptTargets> resolve_script_targets(std::span<const std::byte> bytes,
                                                   const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  const auto equals = [](std::string_view expected) {
    return [expected](std::string_view s) { return s == expected; };
  };
  const auto lookup = only(
      functions_taking(image, *layout, functions,
                       find_strings(bytes, *layout, kScriptDescLookup, equals(kScriptDescLookup))));
  if (!lookup) return stop(lookup.error(), "script lookup string");
  const auto pool_users = functions_taking(
      image, *layout, functions,
      find_strings(bytes, *layout, kThreadPoolFile,
                   [](std::string_view s) { return s.ends_with(kThreadPoolFile); }));

  // Update -> (the loop starter, which refers to ThreadPool.h) -> the loop -> the
  // script runner, each with exactly one caller.
  const auto of_lookup = callers_of_each(image, *layout, functions, {*lookup});
  const auto lookup_callers = of_lookup.find(*lookup);
  if (lookup_callers == of_lookup.end()) return stop(Errc::NotFound, "callers of the lookup");
  const std::set<std::uint32_t>& runners = lookup_callers->second;
  const auto runner_callers = callers_of_each(image, *layout, functions, runners);
  std::set<std::uint32_t> loops;
  for (const auto& [runner, callers] : runner_callers) {
    if (callers.size() == 1) loops.insert(*callers.begin());
  }
  const auto loop_callers = callers_of_each(image, *layout, functions, loops);
  std::vector<std::uint32_t> found;  // runner
  std::uint32_t starter = 0;
  for (const auto& [runner, callers] : runner_callers) {
    if (callers.size() != 1) continue;
    const auto starters = loop_callers.find(*callers.begin());
    if (starters == loop_callers.end() || starters->second.size() != 1) continue;
    if (!pool_users.contains(*starters->second.begin())) continue;
    found.push_back(runner);
    starter = *starters->second.begin();
  }
  const auto runner = only(found);
  if (!runner) return stop(runner.error(), "script runner chain");
  const auto update_callers = callers_of_each(image, *layout, functions, {starter});
  const auto update_found = update_callers.find(starter);
  if (update_found == update_callers.end()) {
    return stop(Errc::NotFound, "caller of the loop starter");
  }
  const auto update = only(update_found->second);
  if (!update) return stop(update.error(), "caller of the loop starter");

  const auto random = functions_taking(image, *layout, functions,
                                       find_strings(bytes, *layout, "random", equals("random")));
  const auto random_seed = functions_taking(
      image, *layout, functions, find_strings(bytes, *layout, "randomseed", equals("randomseed")));
  std::vector<std::uint32_t> both;
  std::ranges::set_intersection(random, random_seed, std::back_inserter(both));
  const auto install = only(both);
  if (!install) return stop(install.error(), "math.random installer");

  return ScriptTargets{
      .update_rva = *update, .script_update_rva = *runner, .random_install_rva = *install};
}

core::Result<GameTimeTargets> resolve_game_time_targets(std::span<const std::byte> bytes,
                                                        const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);
  return resolve_game_time_targets_impl(bytes, image, *layout, functions, failed_step);
}

core::Result<ReseedTargets> resolve_reseed_targets(std::span<const std::byte> bytes,
                                                   std::uint64_t image_base,
                                                   const ScriptTargets& scripts,
                                                   const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);
  const auto equals = [](std::string_view expected) {
    return [expected](std::string_view s) { return s == expected; };
  };

  ReseedTargets targets;
  // The callbacks: they call at least two functions of ScriptRep.cpp.
  const auto markers = functions_taking(
      image, *layout, functions,
      find_strings(bytes, *layout, kScriptCallbackMarker, equals(kScriptCallbackMarker)));
  const auto script_rep = functions_taking(
      image, *layout, functions,
      find_strings(bytes, *layout, kScriptRepFile,
                   [](std::string_view s) { return s.ends_with(kScriptRepFile); }));
  std::map<std::uint32_t, std::set<std::uint32_t>> calls;
  for (const Range& range : layout->code) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const std::uint8_t opcode = image.u8(at);
      if (opcode != kCallRel32 && opcode != kJmpRel32) continue;
      const auto rva = static_cast<std::uint32_t>(at);
      const std::uint32_t target = image.rel32_target(rva + 1);
      if (!script_rep.contains(target)) continue;
      const auto owner = functions.owner(rva);
      if (owner && markers.contains(*owner)) calls[*owner].insert(target);
    }
  }
  for (const auto& [function, callees] : calls) {
    if (callees.size() < 2) continue;
    if (targets.callback_count == ReseedTargets::kMaxCallbacks) {
      return stop(Errc::Ambiguous, "too many script callbacks");
    }
    targets.callbacks[targets.callback_count++] = function;
  }
  if (targets.callback_count == 0) return stop(Errc::NotFound, "script callbacks");
  if (targets.callback_count != ReseedTargets::kExpectedCallbacks) {
    return stop(Errc::Ambiguous, "script callback count");
  }

  // The closures: leas of the installer in code order; a vtable is the nearest
  // earlier lea of something that has RTTI.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> leas;  // site, target
  for (const Range& range : functions.body(scripts.random_install_rva)) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      if (image.u8(at + 1) != 0x8D) continue;
      const std::uint8_t rex = image.u8(at);
      if ((rex != 0x48 && rex != 0x4C) || (unsigned{image.u8(at + 2)} & 0xC7U) != 0x05U) continue;
      leas.emplace_back(static_cast<std::uint32_t>(at),
                        image.rel32_target(static_cast<std::uint32_t>(at + 3)));
    }
  }
  std::ranges::sort(leas);
  const auto closure_of = [&](std::string_view name) -> Result<std::uint32_t> {
    const auto strings = find_strings(bytes, *layout, name, equals(name));
    std::set<std::uint32_t> found;
    for (std::size_t i = 0; i < leas.size(); ++i) {
      if (!strings.contains(leas[i].second)) continue;
      for (std::size_t j = i; j-- > 0;) {
        if (rtti_type_name(bytes, image_base, image_base + leas[j].second).empty()) continue;
        const std::uint64_t slot = image.u64(std::uint64_t{leas[j].second} + kDoCallSlotOffset);
        const std::uint64_t rva = slot - image_base;
        const bool executable = std::ranges::any_of(
            layout->code, [&](const Range& code) { return rva >= code.begin && rva < code.end; });
        if (executable) found.insert(static_cast<std::uint32_t>(rva));
        break;
      }
    }
    return only(found);
  };
  const auto random = closure_of("random");
  if (!random) return stop(random.error(), "math.random closure");
  const auto random_seed = closure_of("randomseed");
  if (!random_seed) return stop(random_seed.error(), "math.randomseed closure");
  if (*random == *random_seed) return stop(Errc::Ambiguous, "the two closures are one");
  targets.random_call_rva = *random;
  targets.random_seed_call_rva = *random_seed;
  return targets;
}

core::Result<OsTimeTargets> resolve_os_time_targets(std::span<const std::byte> bytes,
                                                    std::uint64_t image_base,
                                                    const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);
  const auto in_code = [&](std::uint64_t rva) {
    return std::ranges::any_of(
        layout->code, [&](const Range& code) { return rva >= code.begin && rva < code.end; });
  };

  // The luaL_Reg table of the `os` library: entries of {name pointer, function pointer}
  // from the entry of "clock" to the null entry.
  constexpr std::size_t kMaxEntries = 32;
  constexpr std::size_t kMaxNameLength = 24;
  constexpr std::array<std::string_view, 5> kNeeded = {"clock", "date", "difftime", "getenv",
                                                       "time"};
  std::map<std::string, std::uint32_t> table;  // name -> function rva
  std::size_t tables = 0;
  for (const Range& range : layout->data) {
    const std::uint64_t first = (std::uint64_t{range.begin} + 7) & ~std::uint64_t{7};
    for (std::uint64_t at = first; at + 16 <= range.end; at += 8) {
      if (!image.string_equals(image.u64(at) - image_base, "clock")) continue;
      std::map<std::string, std::uint32_t> entries;
      bool valid = false;
      for (std::size_t i = 0; i < kMaxEntries; ++i) {
        const std::uint64_t entry = at + 16 * i;
        if (!image.read(entry, 16)) break;
        const std::uint64_t name_pointer = image.u64(entry);
        if (name_pointer == 0) {
          valid = image.u64(entry + 8) == 0;
          break;
        }
        std::string name;
        for (std::uint64_t c = name_pointer - image_base; name.size() <= kMaxNameLength; ++c) {
          const auto byte = image.read(c, 1);
          if (!byte || *byte == 0) break;
          name.push_back(static_cast<char>(*byte));
        }
        const std::uint64_t function = image.u64(entry + 8) - image_base;
        if (name.empty() || name.size() > kMaxNameLength || !in_code(function) ||
            !entries.emplace(name, static_cast<std::uint32_t>(function)).second) {
          break;
        }
      }
      if (!valid || !std::ranges::all_of(kNeeded, [&](std::string_view name) {
            return entries.contains(std::string(name));
          })) {
        continue;
      }
      table = std::move(entries);
      ++tables;
    }
  }
  if (tables == 0) return stop(Errc::NotFound, "os library table");
  if (tables > 1) return stop(Errc::Ambiguous, "os library table");

  OsTimeTargets targets;
  const auto entry_function = [&](const char* name, std::uint32_t& out) {
    const std::uint32_t rva = table.at(name);
    const auto owner = functions.owner(rva);
    if (!owner || *owner != rva) return false;
    out = rva;
    return true;
  };
  if (!entry_function("clock", targets.os_clock) || !entry_function("time", targets.os_time) ||
      !entry_function("date", targets.os_date) || !entry_function("getenv", targets.os_getenv)) {
    return stop(Errc::NotFound, "os function without unwind data");
  }
  const std::set<std::uint32_t> distinct = {targets.os_clock, targets.os_time, targets.os_date,
                                            targets.os_getenv};
  if (distinct.size() != 4) return stop(Errc::Ambiguous, "os functions are not distinct");

  const auto slot_of = [&](std::string_view name) {
    return import_slot(image, layout->import_dir, name);
  };
  const auto clock_slot = slot_of("clock");
  const auto time_slot = slot_of("_time64");
  const auto mktime_slot = slot_of("_mktime64");
  const auto strftime_slot = slot_of("strftime");
  const auto localtime_slot = slot_of("_localtime64");
  const auto gmtime_slot = slot_of("_gmtime64");
  const auto getenv_slot = slot_of("getenv");
  if (!clock_slot || !time_slot || !mktime_slot || !strftime_slot || !localtime_slot ||
      !gmtime_slot || !getenv_slot) {
    return stop(Errc::NotFound, "CRT imports");
  }

  // `call qword ptr [rip+x]` to `slot` in the body of `function`, in code order.
  const auto sites_calling = [&](std::uint32_t function, std::uint32_t slot, CallSites& out) {
    std::vector<std::uint32_t> found;
    for (const Range& range : functions.body(function)) {
      for (std::uint64_t at = range.begin; at + 6 <= range.end; ++at) {
        if (image.u8(at) != kGroup5 || image.u8(at + 1) != kCallRipMemory) continue;
        if (image.rel32_target(static_cast<std::uint32_t>(at + 2)) == slot) {
          found.push_back(static_cast<std::uint32_t>(at));
        }
      }
    }
    std::ranges::sort(found);
    if (found.empty() || found.size() > CallSites::kMax) return false;
    std::ranges::copy(found, out.rva.begin());
    out.count = static_cast<std::uint32_t>(found.size());
    return true;
  };
  // A call or a jump through the import anywhere in the function.
  const auto uses_import = [&](std::uint32_t function, std::uint32_t slot) {
    for (const Range& range : functions.body(function)) {
      for (std::uint64_t at = range.begin; at + 6 <= range.end; ++at) {
        if (image.u8(at) != kGroup5) continue;
        const std::uint8_t modrm = image.u8(at + 1);
        if (modrm != kCallRipMemory && modrm != kJmpRipMemory) continue;
        if (image.rel32_target(static_cast<std::uint32_t>(at + 2)) == slot) return true;
      }
    }
    return false;
  };

  if (!sites_calling(targets.os_clock, *clock_slot, targets.clock)) {
    return stop(Errc::NotFound, "clock call in os.clock");
  }
  if (!sites_calling(targets.os_time, *time_slot, targets.time_in_time)) {
    return stop(Errc::NotFound, "_time64 call in os.time");
  }
  if (!sites_calling(targets.os_time, *mktime_slot, targets.mktime)) {
    return stop(Errc::NotFound, "_mktime64 call in os.time");
  }
  if (!sites_calling(targets.os_date, *time_slot, targets.time_in_date)) {
    return stop(Errc::NotFound, "_time64 call in os.date");
  }
  if (!sites_calling(targets.os_date, *strftime_slot, targets.strftime)) {
    return stop(Errc::NotFound, "strftime call in os.date");
  }

  // The direct callees of os.date and os.getenv (`call rel32`, where it is a call).
  const auto callees = [&](std::uint32_t function) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> found;  // site, callee start
    for (const Range& range : functions.body(function)) {
      for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
        const std::uint8_t opcode = image.u8(at);
        if (opcode != kCallRel32 && opcode != kJmpRel32) continue;
        const std::uint32_t target = image.rel32_target(static_cast<std::uint32_t>(at + 1));
        const auto owner = functions.owner(target);
        if (owner && *owner == target && target != function) {
          found.emplace_back(static_cast<std::uint32_t>(at), target);
        }
      }
    }
    return found;
  };

  std::set<std::uint32_t> local_candidates;
  bool gmtime_user = false;
  for (const auto& [site, callee] : callees(targets.os_date)) {
    if (uses_import(callee, *localtime_slot)) local_candidates.insert(callee);
    gmtime_user = gmtime_user || uses_import(callee, *gmtime_slot);
  }
  const auto local = only(local_candidates);
  if (!local) return stop(local.error(), "local calendar function of os.date");
  if (!gmtime_user) return stop(Errc::NotFound, "UTC calendar function of os.date");
  if (callers_of(image, *layout, functions, *local) != std::set<std::uint32_t>{targets.os_date}) {
    return stop(Errc::Ambiguous, "the local calendar function has other callers");
  }
  targets.local_time = *local;
  if (!sites_calling(targets.local_time, *localtime_slot, targets.local)) {
    return stop(Errc::NotFound, "_localtime64 call in the local calendar function");
  }

  std::vector<std::uint32_t> getenv_sites;
  for (const auto& [site, callee] : callees(targets.os_getenv)) {
    if (image.u8(site) == kCallRel32 && uses_import(callee, *getenv_slot)) {
      getenv_sites.push_back(site);
    }
  }
  std::ranges::sort(getenv_sites);
  if (getenv_sites.empty()) return stop(Errc::NotFound, "getenv call in os.getenv");
  if (getenv_sites.size() > CallSites::kMax)
    return stop(Errc::Ambiguous, "getenv calls in os.getenv");
  std::ranges::copy(getenv_sites, targets.getenv.rva.begin());
  targets.getenv.count = static_cast<std::uint32_t>(getenv_sites.size());

  targets.gmtime_slot = *gmtime_slot;
  return targets;
}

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

core::Result<ScriptPoolTargets> resolve_script_pool_targets(std::span<const std::byte> bytes,
                                                            std::uint32_t expected_update_rva,
                                                            const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  // MSVC inlines short string literals via VMOVUPS/MOVUPS as well as LEA.
  const auto pool_fn = resolve_unique_string_fn(bytes, image, *layout, functions,
                                                "GameScriptSystem Pool", /*allow_simd=*/true);
  if (!pool_fn) return stop(pool_fn.error(), "GameScriptSystem Pool string");

  const auto pool_callers = callers_of(image, *layout, functions, *pool_fn);
  if (pool_callers.size() < 2) return stop(Errc::NotFound, "GetGameScriptSystemPool callers");
  if (pool_callers.size() > 2) return stop(Errc::Ambiguous, "GetGameScriptSystemPool callers");
  if (expected_update_rva != 0 && !pool_callers.contains(expected_update_rva)) {
    return stop(Errc::NotFound, "GameScriptSystem::Update caller cross-check");
  }

  const auto tp_ctor =
      resolve_unique_string_fn(bytes, image, *layout, functions, "ThreadPool::ThreadPool");
  if (!tp_ctor) return stop(tp_ctor.error(), "ThreadPool::ThreadPool string");

  const auto hwc_slot = import_slot(image, layout->import_dir, "_Thrd_hardware_concurrency");
  if (!hwc_slot) return stop(Errc::NotFound, "_Thrd_hardware_concurrency import");
  const auto hwc_iat_thunk = only(jmp_iat_thunks(image, *layout, *hwc_slot));
  if (!hwc_iat_thunk) return stop(hwc_iat_thunk.error(), "_Thrd_hardware_concurrency IAT thunk");

  std::vector<std::uint32_t> hwc_wrappers;
  for (const std::uint32_t site : branches_to(image, *layout, *hwc_iat_thunk)) {
    if (image.u8(site) == kJmpRel32) hwc_wrappers.push_back(site);
  }
  if (hwc_wrappers.size() > 1) {
    return stop(Errc::Ambiguous, "_Thrd_hardware_concurrency wrapper");
  }
  const std::uint32_t hwc_target = hwc_wrappers.empty() ? *hwc_iat_thunk : hwc_wrappers.front();

  std::vector<std::pair<std::uint32_t, std::uint32_t>> hwc_calls;  // site, len
  std::vector<std::uint32_t> tp_calls;
  for (const Range& range : functions.body(*pool_fn)) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const auto rva = static_cast<std::uint32_t>(at);
      const std::uint8_t op = image.u8(at);
      if (op == kCallRel32) {
        const std::uint32_t target = image.rel32_target(rva + 1);
        if (target == hwc_target) hwc_calls.emplace_back(rva, 5U);
        if (target == *tp_ctor) tp_calls.push_back(rva);
      } else if (hwc_wrappers.empty() && op == kGroup5 && at + 6 <= range.end &&
                 image.u8(at + 1) == kCallRipMemory && image.rel32_target(rva + 2) == *hwc_slot) {
        hwc_calls.emplace_back(rva, 6U);
      }
    }
  }
  std::ranges::sort(hwc_calls);
  std::ranges::sort(tp_calls);
  if (hwc_calls.size() < 2) return stop(Errc::NotFound, "hardware_concurrency calls in pool fn");
  if (hwc_calls.size() > 2) return stop(Errc::Ambiguous, "hardware_concurrency calls in pool fn");
  const auto tp_call = only(tp_calls);
  if (!tp_call) return stop(tp_call.error(), "ThreadPool::ThreadPool call in pool fn");

  const std::uint32_t post1 = hwc_calls[0].first + hwc_calls[0].second;
  const std::uint32_t post2 = hwc_calls[1].first + hwc_calls[1].second;
  if (*tp_call <= post2 || hwc_calls[1].first < post1 + 14U || *tp_call < post2 + 14U ||
      functions.owner(post1) != *pool_fn || functions.owner(post2) != *pool_fn) {
    return stop(Errc::NotFound, "script pool hook window layout");
  }

  return ScriptPoolTargets{
      .pool_fn_rva = *pool_fn,
      .tp_ctor_rva = *tp_ctor,
      .hwc_call_1_rva = hwc_calls[0].first,
      .hwc_post_1_rva = post1,
      .hwc_call_2_rva = hwc_calls[1].first,
      .hwc_post_2_rva = post2,
  };
}

core::Result<SimStepTargets> resolve_sim_step_targets(std::span<const std::byte> bytes,
                                                      const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  const auto sim_loop =
      resolve_unique_string_fn(bytes, image, *layout, functions, "CGame::RunGameSimLoop");
  if (!sim_loop) return stop(sim_loop.error(), "CGame::RunGameSimLoop");
  const auto sync = resolve_unique_string_fn(bytes, image, *layout, functions, "CGame::Sync");
  if (!sync) return stop(sync.error(), "CGame::Sync");
  const auto sim_step = resolve_unique_string_fn(bytes, image, *layout, functions, "GameSim::Step");
  if (!sim_step) return stop(sim_step.error(), "GameSim::Step");
  const auto cmd_swap =
      resolve_unique_string_fn(bytes, image, *layout, functions, "CommandList::Swap");
  if (!cmd_swap) return stop(cmd_swap.error(), "CommandList::Swap");

  if (!function_calls_target(image, functions, *sync, *cmd_swap)) {
    return stop(Errc::NotFound, "CGame::Sync -> CommandList::Swap cross-check");
  }
  std::size_t step_sites_in_loop = 0;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *sim_loop)) {
    if (callee == *sim_step) ++step_sites_in_loop;
  }
  if (step_sites_in_loop < 2) return stop(Errc::NotFound, "RunGameSimLoop -> GameSim::Step calls");
  if (step_sites_in_loop > 2) return stop(Errc::Ambiguous, "RunGameSimLoop -> GameSim::Step calls");

  // Resolve CGameTime::GetSpeed as the unique shared non-assert callee of GameSim::Step and Sync.
  const auto step_strs = find_strings(bytes, *layout, "GameSim::Step", equals_str("GameSim::Step"));
  std::set<std::uint32_t> assert_fns;
  for (const auto& [site, target] : leas_in_function(image, functions, *sim_step)) {
    if (!step_strs.contains(target)) continue;
    for (const Range& range : functions.body(*sim_step)) {
      if (site < range.begin || site >= range.end) continue;
      const std::uint64_t limit = std::min<std::uint64_t>(range.end - 5, site + 32);
      for (std::uint64_t at = site + 7; at <= limit; ++at) {
        if (image.u8(at) != kCallRel32) continue;
        const std::uint32_t callee = image.rel32_target(static_cast<std::uint32_t>(at + 1));
        if (functions.owner(callee) == callee) {
          assert_fns.insert(callee);
          break;
        }
      }
      break;
    }
  }
  std::set<std::uint32_t> step_callees;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *sim_step)) {
    if (!assert_fns.contains(callee)) step_callees.insert(callee);
  }
  std::set<std::uint32_t> sync_callees;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *sync)) {
    sync_callees.insert(callee);
  }
  std::vector<std::uint32_t> shared_callees;
  std::ranges::set_intersection(step_callees, sync_callees, std::back_inserter(shared_callees));
  const auto get_speed = only(shared_callees);
  if (!get_speed) return stop(get_speed.error(), "CGameTime::GetSpeed");

  std::set<std::uint32_t> speed_callees;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *get_speed)) {
    speed_callees.insert(callee);
  }
  if (speed_callees.size() != 1) {
    return stop(speed_callees.empty() ? Errc::NotFound : Errc::Ambiguous,
                "CGameTime::GetSpeed structure");
  }
  std::vector<std::uint32_t> speed_call_sites;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *sim_step)) {
    if (callee == *get_speed) speed_call_sites.push_back(site);
  }
  const auto get_speed_call = only(speed_call_sites);
  if (!get_speed_call) return stop(get_speed_call.error(), "CALL GetSpeed in GameSim::Step");

  // Resolve CGameTime::GetUpdateCount via AnimalMoveSystem::Update2 and CGameTime::GetGameTime
  // via RunGameSimLoop, both filtered by calls to ecs::Engine::GetComponent<GameTime>.
  const auto gt_targets =
      resolve_game_time_targets_impl(bytes, image, *layout, functions, failed_step);
  if (!gt_targets) return fail(gt_targets.error());

  const auto animal_lambda = resolve_unique_string_fn(
      bytes, image, *layout, functions, "ecs::AnimalMoveSystem::Update2::<lambda_2>::operator ()");
  if (!animal_lambda) return stop(animal_lambda.error(), "AnimalMoveSystem lambda");
  const auto loop_impl_str = only(
      find_strings(bytes, *layout, "ThreadPool::LoopImpl", equals_str("ThreadPool::LoopImpl")));
  if (!loop_impl_str) return stop(loop_impl_str.error(), "ThreadPool::LoopImpl string");

  std::vector<std::uint32_t> animal_loops;
  for (const std::uint32_t caller : callers_of(image, *layout, functions, *animal_lambda)) {
    const auto leas = leas_in_function(image, functions, caller);
    if (std::ranges::any_of(leas, [&](const auto& p) { return p.second == *loop_impl_str; })) {
      animal_loops.push_back(caller);
    }
  }
  const auto animal_loop = only(animal_loops);
  if (!animal_loop) return stop(animal_loop.error(), "AnimalMoveSystem LoopImpl");
  const auto animal_update2 = only(callers_of(image, *layout, functions, *animal_loop));
  if (!animal_update2) return stop(animal_update2.error(), "AnimalMoveSystem::Update2");

  const auto unique_gt_callee = [&](std::uint32_t fn) -> Result<std::uint32_t> {
    std::set<std::uint32_t> cands;
    for (const auto& [site, callee] : direct_callees_of(image, functions, fn)) {
      if (function_calls_target(image, functions, callee, gt_targets->getter_rva)) {
        cands.insert(callee);
      }
    }
    return only(cands);
  };
  const auto get_update_count = unique_gt_callee(*animal_update2);
  if (!get_update_count) return stop(get_update_count.error(), "CGameTime::GetUpdateCount");
  const auto get_game_time = unique_gt_callee(*sim_loop);
  if (!get_game_time) return stop(get_game_time.error(), "CGameTime::GetGameTime");

  // World start/stop lifecycle functions.
  const auto replicate =
      resolve_unique_string_fn(bytes, image, *layout, functions, "GameState::Replicate");
  if (!replicate) return stop(replicate.error(), "GameState::Replicate");
  const auto start_sim =
      resolve_unique_string_fn(bytes, image, *layout, functions, "CGame::StartGameSim");
  if (!start_sim) return stop(start_sim.error(), "CGame::StartGameSim");
  if (!function_calls_target(image, functions, *start_sim, *replicate) ||
      callers_of(image, *layout, functions, *replicate) !=
          std::set<std::uint32_t>{*sim_loop, *start_sim}) {
    return stop(Errc::Ambiguous, "GameState::Replicate caller cross-check");
  }

  const auto cgame_dtor =
      resolve_unique_string_fn(bytes, image, *layout, functions, "CGame::~CGame");
  if (!cgame_dtor) return stop(cgame_dtor.error(), "CGame::~CGame");
  const auto tj_slot = import_slot(image, layout->import_dir, "_Thrd_join");
  if (!tj_slot) return stop(Errc::NotFound, "_Thrd_join import");
  const auto tj_thunks = jmp_iat_thunks(image, *layout, *tj_slot);
  if (tj_thunks.size() > 1) return stop(Errc::Ambiguous, "_Thrd_join IAT thunk");

  std::set<std::uint32_t> join_helpers;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *cgame_dtor)) {
    if (function_calls_import(image, functions, callee, *tj_slot, tj_thunks)) {
      join_helpers.insert(callee);
    }
  }
  const auto join_helper = only(join_helpers);
  if (!join_helper) return stop(join_helper.error(), "std::thread::join helper");

  const auto menu_stop =
      resolve_unique_string_fn(bytes, image, *layout, functions, "UI::CMenuUI::StopGame");
  if (!menu_stop) return stop(menu_stop.error(), "UI::CMenuUI::StopGame");
  std::set<std::uint32_t> stop_sim_cands;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *menu_stop)) {
    if (function_calls_target(image, functions, callee, *join_helper)) {
      stop_sim_cands.insert(callee);
    }
  }
  const auto stop_sim = only(stop_sim_cands);
  if (!stop_sim) return stop(stop_sim.error(), "CGame::StopGameSim");
  if (callers_of(image, *layout, functions, *stop_sim) != std::set<std::uint32_t>{*menu_stop}) {
    return stop(Errc::Ambiguous, "CGame::StopGameSim caller cross-check");
  }

  return SimStepTargets{
      .sim_loop_rva = *sim_loop,
      .sync_rva = *sync,
      .sim_step_rva = *sim_step,
      .get_speed_rva = *get_speed,
      .get_speed_call_rva = *get_speed_call,
      .get_update_count_rva = *get_update_count,
      .get_game_time_rva = *get_game_time,
      .replicate_rva = *replicate,
      .start_sim_rva = *start_sim,
      .stop_sim_rva = *stop_sim,
  };
}

core::Result<FreeIdSortTargets> resolve_free_id_sort_targets(std::span<const std::byte> bytes,
                                                             const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  const auto add_entity =
      resolve_unique_string_fn(bytes, image, *layout, functions, "ecs::Engine::AddEntity");
  if (!add_entity) return stop(add_entity.error(), "ecs::Engine::AddEntity");
  const auto remove_entity =
      resolve_unique_string_fn(bytes, image, *layout, functions, "ecs::Engine::RemoveEntity");
  if (!remove_entity) return stop(remove_entity.error(), "ecs::Engine::RemoveEntity");
  const auto end_mod =
      resolve_unique_string_fn(bytes, image, *layout, functions, "ecs::Engine::EndModification");
  if (!end_mod) return stop(end_mod.error(), "ecs::Engine::EndModification");

  std::set<std::uint32_t> end_callees;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *end_mod)) {
    end_callees.insert(callee);
  }
  const auto callers_map = callers_of_each(image, *layout, functions, end_callees);

  std::vector<std::uint32_t> unique_callees;
  for (const std::uint32_t callee : end_callees) {
    const auto it = callers_map.find(callee);
    if (it != callers_map.end() && it->second == std::set<std::uint32_t>{*end_mod}) {
      unique_callees.push_back(callee);
    }
  }
  const auto insert_fn = only(unique_callees);
  if (!insert_fn) return stop(insert_fn.error(), "EndModification bulk-insert callee");
  if (*insert_fn == *add_entity || *insert_fn == *remove_entity || *insert_fn == *end_mod) {
    return stop(Errc::Ambiguous, "EndModification insert callee aliases Engine method");
  }

  const auto all_insert_branches = branches_to(image, *layout, *insert_fn);
  const auto insert_call = only(all_insert_branches);
  if (!insert_call) return stop(insert_call.error(), "EndModification bulk-insert call site");
  if (image.u8(*insert_call) != kCallRel32 || functions.owner(*insert_call) != *end_mod) {
    return stop(Errc::NotFound, "EndModification bulk-insert call site");
  }

  return FreeIdSortTargets{
      .add_entity_rva = *add_entity,
      .remove_entity_rva = *remove_entity,
      .end_modification_rva = *end_mod,
      .insert_rva = *insert_fn,
      .insert_call_rva = *insert_call,
  };
}

core::Result<GetLocalTimeTargets> resolve_get_local_time_targets(std::span<const std::byte> bytes,
                                                                 const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  const auto glt_str =
      only(find_strings(bytes, *layout, "getLocalTime", equals_str("getLocalTime")));
  if (!glt_str) return stop(glt_str.error(), "getLocalTime string");
  const auto call_str = only(find_strings(bytes, *layout, "__call", equals_str("__call")));
  if (!call_str) return stop(call_str.error(), "__call string");
  const auto gc_str = only(find_strings(bytes, *layout, "__gc", equals_str("__gc")));
  if (!gc_str) return stop(gc_str.error(), "__gc string");
  const auto setup_marker =
      only(find_strings(bytes, *layout, "SetupCoreInterface", equals_str("SetupCoreInterface")));
  if (!setup_marker) return stop(setup_marker.error(), "SetupCoreInterface string");

  std::vector<std::pair<std::uint32_t, std::uint32_t>> glt_xrefs;  // site, fn
  for (const Range& range : layout->code) {
    for (std::uint64_t at = range.begin; at + 7 <= range.end; ++at) {
      if (image.u8(at + 1) != 0x8D) continue;
      const std::uint8_t rex = image.u8(at);
      if ((rex != 0x48 && rex != 0x4C) || (unsigned{image.u8(at + 2)} & 0xC7U) != 0x05U) continue;
      const auto rva = static_cast<std::uint32_t>(at);
      if (image.rel32_target(rva + 3) != *glt_str) continue;
      if (const auto owner = functions.owner(rva)) glt_xrefs.emplace_back(rva, *owner);
    }
  }
  if (glt_xrefs.empty()) return stop(Errc::NotFound, "getLocalTime xref");
  if (glt_xrefs.size() > 1) return stop(Errc::Ambiguous, "getLocalTime xref");
  const std::uint32_t site_lea = glt_xrefs.front().first;
  const std::uint32_t setup_core = glt_xrefs.front().second;

  const auto setup_leas = leas_in_function(image, functions, setup_core);
  if (std::ranges::none_of(setup_leas, [&](const auto& p) { return p.second == *setup_marker; })) {
    return stop(Errc::NotFound, "SetupCoreInterface cross-check");
  }

  const auto in_data = [&](std::uint32_t rva) {
    return std::ranges::any_of(layout->data,
                               [&](const Range& r) { return rva >= r.begin && rva < r.end; });
  };
  std::uint32_t window_end = 0;
  for (const Range& r : functions.body(setup_core)) {
    if (site_lea >= r.begin && site_lea < r.end) {
      window_end = r.end;
      break;
    }
  }
  for (const auto& [site, target] : setup_leas) {
    if (site > site_lea && site < window_end && in_data(target)) {
      window_end = site;
      break;
    }
  }

  std::set<std::uint32_t> reg_cands;
  for (const auto& [site, callee] : direct_callees_of(image, functions, setup_core)) {
    if (site <= site_lea || site >= window_end) continue;
    const auto cleas = leas_in_function(image, functions, callee);
    if (std::ranges::any_of(cleas, [&](const auto& p) { return p.second == *call_str; })) {
      reg_cands.insert(callee);
    }
  }
  const auto reg_fn = only(reg_cands);
  if (!reg_fn) return stop(reg_fn.error(), "getLocalTime registration function");
  if (callers_of(image, *layout, functions, *reg_fn) != std::set<std::uint32_t>{setup_core}) {
    return stop(Errc::Ambiguous, "getLocalTime registration caller cross-check");
  }

  const auto reg_leas = leas_in_function(image, functions, *reg_fn);
  std::vector<std::uint32_t> gc_sites;
  std::vector<std::uint32_t> call_sites;
  for (const auto& [site, target] : reg_leas) {
    if (target == *gc_str) gc_sites.push_back(site);
    if (target == *call_str) call_sites.push_back(site);
  }
  const auto gc_lea = only(gc_sites);
  if (!gc_lea) return stop(gc_lea.error(), "__gc LEA in registration");
  const auto call_lea = only(call_sites);
  if (!call_lea) return stop(call_lea.error(), "__call LEA in registration");
  if (*gc_lea >= *call_lea) return stop(Errc::NotFound, "__gc/__call order in registration");

  std::set<std::uint32_t> closure_cands;
  for (const auto& [site, target] : reg_leas) {
    if (site <= *gc_lea || site >= *call_lea) continue;
    if (functions.owner(target) == target) closure_cands.insert(target);
  }
  const auto closure = only(closure_cands);
  if (!closure) return stop(closure.error(), "getLocalTime __call closure");

  std::set<std::uint32_t> impl_cands;
  for (const Range& range : functions.body(*closure)) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      if (image.u8(at) != kJmpRel32) continue;
      const std::uint32_t target = image.rel32_target(static_cast<std::uint32_t>(at + 1));
      if (functions.owner(target) == target && target != *closure) impl_cands.insert(target);
    }
  }
  const auto impl = only(impl_cands);
  if (!impl) return stop(impl.error(), "getLocalTime impl tail jump");
  if (branches_to(image, *layout, *impl).size() != 1) {
    return stop(Errc::Ambiguous, "getLocalTime impl caller count");
  }

  const auto xtime_slot = import_slot(image, layout->import_dir, "_Xtime_get_ticks");
  if (!xtime_slot) return stop(Errc::NotFound, "_Xtime_get_ticks import");
  const auto xtime_thunks = jmp_iat_thunks(image, *layout, *xtime_slot);
  if (xtime_thunks.size() > 1) return stop(Errc::Ambiguous, "_Xtime_get_ticks IAT thunk");

  std::vector<std::pair<std::uint32_t, std::uint32_t>> xtime_calls;  // site, len
  for (const Range& range : functions.body(*impl)) {
    for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
      const auto rva = static_cast<std::uint32_t>(at);
      const std::uint8_t op = image.u8(at);
      if (op == kCallRel32) {
        const std::uint32_t target = image.rel32_target(rva + 1);
        if (std::ranges::find(xtime_thunks, target) != xtime_thunks.end()) {
          xtime_calls.emplace_back(rva, 5U);
        }
      } else if (op == kGroup5 && at + 6 <= range.end && image.u8(at + 1) == kCallRipMemory &&
                 image.rel32_target(rva + 2) == *xtime_slot) {
        xtime_calls.emplace_back(rva, 6U);
      }
    }
  }
  std::ranges::sort(xtime_calls);
  if (xtime_calls.empty()) return stop(Errc::NotFound, "_Xtime_get_ticks call in getLocalTime");
  if (xtime_calls.size() > 1) return stop(Errc::Ambiguous, "_Xtime_get_ticks call in getLocalTime");

  const std::uint32_t xtime_call = xtime_calls.front().first;
  const std::uint32_t post_call = xtime_call + xtime_calls.front().second;
  bool room_ok = false;
  for (const Range& r : functions.body(*impl)) {
    if (xtime_call >= r.begin && post_call + 16U <= r.end) {
      room_ok = true;
      break;
    }
  }
  if (!room_ok) return stop(Errc::NotFound, "getLocalTime post-call MidHook window");

  return GetLocalTimeTargets{
      .setup_core_rva = setup_core,
      .reg_rva = *reg_fn,
      .closure_rva = *closure,
      .impl_rva = *impl,
      .xtime_call_rva = xtime_call,
      .post_call_rva = post_call,
  };
}

core::Result<LuaLoadTargets> resolve_lua_load_targets(std::span<const std::byte> bytes,
                                                      const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);

  // 1. Unique read-only string "reader function must return a string".
  constexpr std::string_view kReaderErr = "reader function must return a string";
  const auto reader_str = only(find_strings(bytes, *layout, kReaderErr, equals_str(kReaderErr)));
  if (!reader_str) return stop(reader_str.error(), "reader error string");

  // 2. Unique function referencing that string (generic_reader).
  const auto generic_reader = only(functions_taking(image, *layout, functions, {*reader_str}));
  if (!generic_reader) return stop(generic_reader.error(), "generic_reader");

  // 3. Unique function with a RIP-relative LEA of generic_reader's entry (luaB_load).
  const auto lua_b_load = only(functions_taking(image, *layout, functions, {*generic_reader}));
  if (!lua_b_load) return stop(lua_b_load.error(), "luaB_load");
  if (*lua_b_load == *generic_reader) return stop(Errc::Ambiguous, "luaB_load aliases reader");

  // Require exactly one LEA of generic_reader inside luaB_load.
  std::vector<std::uint32_t> reader_leas;
  for (const auto& [site, target] : leas_in_function(image, functions, *lua_b_load)) {
    if (target == *generic_reader) reader_leas.push_back(site);
  }
  const auto lea_site = only(reader_leas);
  if (!lea_site) return stop(lea_site.error(), "generic_reader LEA in luaB_load");

  // Cross-check: luaB_load is also the unique function referencing "=(load)".
  constexpr std::string_view kEqLoad = "=(load)";
  const auto eq_load_str = only(find_strings(bytes, *layout, kEqLoad, equals_str(kEqLoad)));
  if (!eq_load_str) return stop(eq_load_str.error(), "=(load) string");
  const auto eq_load_fn = only(functions_taking(image, *layout, functions, {*eq_load_str}));
  if (!eq_load_fn) return stop(eq_load_fn.error(), "=(load) reference");
  if (*eq_load_fn != *lua_b_load) return stop(Errc::Ambiguous, "=(load) cross-check");

  // 4. First `call rel32` after the LEA within a short distance inside the same range.
  constexpr std::uint32_t kMaxCallDistance = 64;
  std::uint32_t lea_range_end = 0;
  for (const Range& r : functions.body(*lua_b_load)) {
    if (*lea_site >= r.begin && *lea_site < r.end) {
      lea_range_end = r.end;
      break;
    }
  }
  if (lea_range_end == 0) return stop(Errc::NotFound, "luaB_load LEA range");

  std::uint32_t call_site = 0;
  std::uint32_t lua_load = 0;
  bool found_call = false;
  for (const auto& [site, callee] : direct_callees_of(image, functions, *lua_b_load)) {
    if (site < *lea_site + 7U || site >= lea_range_end) continue;
    if (site - *lea_site > kMaxCallDistance) break;
    call_site = site;
    lua_load = callee;
    found_call = true;
    break;
  }
  if (!found_call) return stop(Errc::NotFound, "lua_load call after generic_reader LEA");
  if (lua_load == *generic_reader || lua_load == *lua_b_load) {
    return stop(Errc::Ambiguous, "lua_load target alias");
  }

  // 5. Sanity: lua_load has exactly four direct callers in .text.
  const auto callers = callers_of(image, *layout, functions, lua_load);
  if (!callers.contains(*lua_b_load)) {
    return stop(Errc::NotFound, "lua_load caller set missing luaB_load");
  }
  if (callers.size() < LuaLoadTargets::kExpectedCallers) {
    return stop(Errc::NotFound, "lua_load caller count");
  }
  if (callers.size() > LuaLoadTargets::kExpectedCallers) {
    return stop(Errc::Ambiguous, "lua_load caller count");
  }

  return LuaLoadTargets{
      .lua_load_rva = lua_load,
      .lua_b_load_rva = *lua_b_load,
      .generic_reader_rva = *generic_reader,
      .lua_load_call_rva = call_site,
      .callers = static_cast<std::uint32_t>(callers.size()),
  };
}

core::Result<GameAutosaveTargets> resolve_game_autosave_targets(std::span<const std::byte> bytes,
                                                                std::uint64_t image_base,
                                                                std::uint32_t add_rva,
                                                                const char** failed_step) {
  const auto stop = [&](Errc error, const char* step) {
    if (failed_step != nullptr) *failed_step = step;
    return fail(error);
  };
  const Image image(bytes);
  const Result<Layout> layout = parse_headers(image);
  if (!layout) return stop(layout.error(), "image headers");
  const Functions functions(image, *layout);
  if (add_rva == 0) return stop(Errc::BadValue, "CommandList::Add");

  // 1. AutoSave from its own name, cross-checked by its assertion and its overlay text.
  const auto auto_save = function_of_single_lea(bytes, image, *layout, functions, kAutoSaveName);
  if (!auto_save) return stop(auto_save.error(), "AutoSave name string");
  const auto assertion =
      function_of_single_lea(bytes, image, *layout, functions, kAutoSaveAssertion);
  if (!assertion) return stop(assertion.error(), "AutoSave assertion string");
  if (*assertion != *auto_save) return stop(Errc::Ambiguous, "AutoSave assertion string");
  const auto overlay = function_of_single_lea(bytes, image, *layout, functions, kAutoSaveOverlay);
  if (!overlay) return stop(overlay.error(), "AutoSave overlay string");
  if (*overlay != *auto_save) return stop(Errc::Ambiguous, "AutoSave overlay string");

  // 2. The completion lambda, its std::function vtable, and AutoSave building it.
  const auto lambda = function_of_single_lea(bytes, image, *layout, functions, kAutoSaveLambda);
  if (!lambda) return stop(lambda.error(), "AutoSave lambda name string");
  const auto lambda_check =
      function_of_single_lea(bytes, image, *layout, functions, kAutoSaveLambdaAssertion);
  if (!lambda_check) return stop(lambda_check.error(), "AutoSave lambda assertion string");
  if (*lambda_check != *lambda) return stop(Errc::Ambiguous, "AutoSave lambda assertion string");
  if (*lambda == *auto_save) return stop(Errc::Ambiguous, "AutoSave lambda name string");
  std::vector<std::uint32_t> slots;
  for (const Range& range : layout->data) {
    const std::uint64_t first = (std::uint64_t{range.begin} + 7) & ~std::uint64_t{7};
    for (std::uint64_t at = first; at + 8 <= range.end; at += 8) {
      if (image.u64(at) == image_base + *lambda) slots.push_back(static_cast<std::uint32_t>(at));
    }
  }
  const auto slot = only(slots);
  if (!slot) return stop(slot.error(), "pointer to the AutoSave lambda");
  if (*slot < kDoCallSlotOffset) return stop(Errc::NotFound, "pointer to the AutoSave lambda");
  const auto vtable = static_cast<std::uint32_t>(*slot - kDoCallSlotOffset);
  const auto vtable_leas = std::ranges::count_if(
      leas_in_function(image, functions, *auto_save),
      [&](const std::pair<std::uint32_t, std::uint32_t>& lea) { return lea.second == vtable; });
  if (vtable_leas != 1) {
    return stop(vtable_leas == 0 ? Errc::NotFound : Errc::Ambiguous,
                "AutoSave takes the lambda vtable");
  }

  // 3. The one callee of AutoSave that sends the command (AutoSave2), called from AutoSave only.
  std::set<std::uint32_t> senders;
  for (const auto& callee : direct_callees_of(image, functions, *auto_save)) {
    const auto sends = std::ranges::count_if(
        direct_callees_of(image, functions, callee.second),
        [&](const std::pair<std::uint32_t, std::uint32_t>& c) { return c.second == add_rva; });
    if (sends > 1) return stop(Errc::Ambiguous, "AutoSave2 calls CommandList::Add");
    if (sends == 1) senders.insert(callee.second);
  }
  const auto auto_save2 = only(senders);
  if (!auto_save2) return stop(auto_save2.error(), "AutoSave2 calls CommandList::Add");
  const auto auto_save2_sites = branches_to(image, *layout, *auto_save2);
  if (auto_save2_sites.size() != 1 || functions.owner(auto_save2_sites.front()) != *auto_save) {
    return stop(auto_save2_sites.empty() ? Errc::NotFound : Errc::Ambiguous,
                "callers of AutoSave2");
  }

  // 4. One direct call of AutoSave in the whole code (DoStep): an inlined copy or a second
  //    caller fails closed.
  const auto sites = branches_to(image, *layout, *auto_save);
  const auto site = only(sites);
  if (!site) return stop(site.error(), "callers of AutoSave");
  if (image.u8(*site) != kCallRel32) return stop(Errc::NotFound, "callers of AutoSave");
  const auto caller = functions.owner(*site);
  if (!caller || *caller == *auto_save) return stop(Errc::NotFound, "callers of AutoSave");

  return GameAutosaveTargets{.auto_save_rva = *auto_save,
                             .lambda_rva = *lambda,
                             .vtable_rva = vtable,
                             .auto_save2_rva = *auto_save2,
                             .call_site_rva = *site};
}

}  // namespace mf3::bridge
