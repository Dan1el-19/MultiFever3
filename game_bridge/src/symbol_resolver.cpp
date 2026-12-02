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
// Slot of `_Do_call` in the vtable of a std::function implementation.
constexpr std::uint64_t kDoCallSlotOffset = 16;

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

// The single element of `candidates`; NotFound or Ambiguous otherwise.
template <class Container>
Result<std::uint32_t> only(const Container& candidates) {
  if (candidates.empty()) return fail(Errc::NotFound);
  if (candidates.size() > 1) return fail(Errc::Ambiguous);
  return std::uint32_t{*candidates.begin()};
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
  const auto equals = [](std::string_view expected) {
    return [expected](std::string_view s) { return s == expected; };
  };
  const auto changed = only(
      functions_taking(image, *layout, functions,
                       find_strings(bytes, *layout, kGameTimeChanged, equals(kGameTimeChanged))));
  if (!changed) return stop(changed.error(), "GameTimeChanged string");
  const auto date = only(
      functions_taking(image, *layout, functions,
                       find_strings(bytes, *layout, kGameTimeGetDate, equals(kGameTimeGetDate))));
  if (!date) return stop(date.error(), "GetDate string");

  // The target of the first call in a function body (lowest address).
  const auto first_target = [&](std::uint32_t function) -> std::optional<std::uint32_t> {
    std::optional<std::uint32_t> best;
    std::uint32_t best_site = 0;
    for (const Range& range : functions.body(function)) {
      for (std::uint64_t at = range.begin; at + 5 <= range.end; ++at) {
        const std::uint8_t opcode = image.u8(at);
        if (opcode != kCallRel32) continue;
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

}  // namespace mf3::bridge
