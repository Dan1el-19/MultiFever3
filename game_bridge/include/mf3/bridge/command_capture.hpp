#pragma once

// Diagnostic snapshot of one `CommandList::Add` call: what is copied out of the
// game and how it is printed. Read only; the game memory is reached through a
// caller-supplied reader that reports unreadable addresses.
//
// The layout constants come from static analysis of build 40444
// (docs/spike_40444.md §8). They are used for logging only, never to find a hook
// target, and every read is checked, so a changed layout yields odd log lines,
// not a fault.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace mf3::bridge {

constexpr std::size_t kCommandSize = 0x38;
// `Command` +0 points to the std::variant with the command data.
constexpr std::size_t kCommandDataSize = 0x9C0;
constexpr std::size_t kCommandTypeOffset = 0x9B8;
// `Command` +8: std::vector with 16 byte elements.
constexpr std::size_t kVectorElementSize = 16;
constexpr std::size_t kMaxVectorElements = 64;
// Contents of the std::vector members of the command data, one level deep: at
// most this many bytes per command, from at most this many vectors. The largest
// build command seen needed about 11 KB.
constexpr std::size_t kVectorBudget = std::size_t{16} * 1024;
constexpr std::size_t kMaxVectors = 64;
// Object a captured pointer leads to, when its first qword points into the image.
constexpr std::size_t kMaxIndirect = 64;
constexpr std::uint8_t kUnknownType = 0xFF;
// GameSave: saving the game does not change the simulation, so it is a local action
// (docs/re_notes/missing_cmd_types_40444.md; PR 14 in-game test: holding it back hangs
// the autosave).
constexpr std::uint8_t kGameSaveType = 13;
// GameSave fields in the variant data [STAT, docs/re_notes/command_layer_40444.md §3]: two
// bools. A byte other than 0 or 1 means the layout is not what we think: the flags are unknown.
constexpr std::size_t kGameSaveIsAutosaveOffset = 0x2d0;
constexpr std::size_t kGameSaveIsMapsaveOffset = 0x2d1;
// ScriptingSendEvent: an event for the game scripts' handleEvent. fileName, id and name are
// std::string members of the variant data [STAT, docs/re_notes/command_layer_40444.md §1];
// param (+0x60) has a C++ type that is not established, so the command cannot be encoded from
// memory and needs the Lua capture of mf3_ui_wrap (D-167).
constexpr std::uint8_t kScriptingSendEventType = 27;
constexpr std::size_t kScriptEventFileOffset = 0x00;
constexpr std::size_t kScriptEventIdOffset = 0x20;
constexpr std::size_t kScriptEventNameOffset = 0x40;
constexpr std::size_t kScriptEventMaxText = 64;
constexpr std::uint32_t kOutsideImage = 0xFFFFFFFF;

// Copies `size` bytes at `address`; false when any of them cannot be read.
using ReadFn = bool (*)(std::uint64_t address, void* out, std::size_t size) noexcept;

// Registers and stack arguments at the entry of `CommandList::Add`.
struct AddCall {
  std::uint64_t list = 0;            // rcx: this
  std::uint64_t command = 0;         // r8: Command&
  std::uint64_t callback = 0;        // r9: std::function<void(const Command&)>&
  std::uint64_t progress = 0;        // 5th argument: weak_ptr<CmdProgress>*
  std::uint64_t return_address = 0;  // [rsp]
};

struct Indirect {
  std::uint32_t offset = 0;  // byte offset of the pointer
  bool in_data = false;      // in the variant data, otherwise in the Command
  std::uint64_t vtable = 0;  // first qword of the pointed-to object
};

// Something in the command data that looks like a non-empty std::vector: three
// pointers begin <= end <= capacity outside the game module.
struct VectorCopy {
  std::uint32_t offset = 0;  // of the begin pointer in the variant data
  std::uint64_t size = 0;    // end - begin in bytes
  std::uint32_t at = 0;      // position of the copy in `vector_pool`
  std::uint32_t copied = 0;  // 0 when unreadable or over the budget
};

struct CommandSample {
  AddCall call;
  std::uint64_t sequence = 0;
  std::uint32_t thread = 0;
  std::uint32_t caller_rva = kOutsideImage;
  std::uint32_t sample = 0;
  std::uint8_t type = kUnknownType;

  bool command_read = false;
  std::array<std::byte, kCommandSize> command{};
  std::uint64_t data_address = 0;
  bool data_read = false;
  std::array<std::byte, kCommandDataSize> data{};

  std::uint64_t vector_count = 0;
  std::size_t vector_bytes = 0;
  std::array<std::byte, kVectorElementSize * kMaxVectorElements> vector{};

  std::uint64_t callback_vtable = 0;
  std::array<std::uint64_t, 2> progress{};

  std::size_t indirect_count = 0;
  std::array<Indirect, kMaxIndirect> indirect{};

  std::size_t vectors_count = 0;
  std::array<VectorCopy, kMaxVectors> vectors{};
  std::size_t vector_pool_used = 0;
  std::array<std::byte, kVectorBudget> vector_pool{};
};

// Index of the active variant alternative, kUnknownType if unreadable.
[[nodiscard]] std::uint8_t read_command_type(std::uint64_t command, ReadFn read) noexcept;

struct GameSaveFlags {
  bool autosave = false;
  bool mapsave = false;
};

// Reads isAutosave / isMapsave of a GameSave command (type 13). nullopt when the data is
// unreadable or a flag is not 0 / 1.
[[nodiscard]] std::optional<GameSaveFlags> read_game_save_flags(std::uint64_t command,
                                                                ReadFn read) noexcept;

struct ScriptEventNames {
  std::string file;
  std::string id;
  std::string name;
};

// Reads fileName, id and name of a ScriptingSendEvent command (type 27), each at most
// kScriptEventMaxText bytes. nullopt when the data pointer cannot be read; a member that cannot
// be read stays empty. Diagnostics only: the caller must already know the type is 27.
[[nodiscard]] std::optional<ScriptEventNames> read_script_event_names(std::uint64_t command,
                                                                      ReadFn read);

// True for a ScriptingSendEvent id that each game raises by itself from its own interface and
// that only that game's interface consumes, so it runs locally and is not synchronised. Today:
// "Notifications" (the game's notification popups, `name` "add" and the dismissals). [GRA]
// 2026-12-14: both instances of one session raised it the same number of times; MPFever
// (a9e75db, mpfever_ui.script.lua) passes it locally for the same reason.
[[nodiscard]] bool is_local_script_event(std::string_view id) noexcept;

// Fills the memory snapshot of `sample` from `sample.call`. `image_base` and
// `image_size` delimit the game module.
void capture_command(CommandSample& sample, std::uint64_t image_base, std::uint64_t image_size,
                     ReadFn read) noexcept;

// MSVC RTTI: name of the class whose vtable is at `vtable` (an address inside the
// mapped `image` that starts at `image_base`). Empty when it is not a vtable.
[[nodiscard]] std::string_view rtti_type_name(std::span<const std::byte> image,
                                              std::uint64_t image_base,
                                              std::uint64_t vtable) noexcept;

// The log block of one sample: several lines, each ended by '\n'.
[[nodiscard]] std::string format_sample(const CommandSample& sample,
                                        std::span<const std::byte> image, std::uint64_t image_base,
                                        std::uint32_t samples_per_key);

// The text of an MSVC std::string (16 byte buffer or pointer, size, capacity) at
// `address`; empty when unreadable or longer than `max_size`.
[[nodiscard]] std::string read_msvc_string(std::uint64_t address, ReadFn read,
                                           std::size_t max_size = 256);

// Counts events per pair of values (for instance thread and script) in a fixed
// table: no allocation. Not thread safe.
class PairCounter {
 public:
  static constexpr std::size_t kCapacity = 1024;

  struct Entry {
    std::uint32_t first = 0;
    std::uint32_t second = 0;
    std::uint64_t count = 0;
  };

  // Events so far for this pair including this one; 0 when the table is full and
  // the pair is new.
  std::uint64_t record(std::uint32_t first, std::uint32_t second) noexcept;

  [[nodiscard]] std::span<const Entry> entries() const noexcept {
    return std::span(entries_).first(used_);
  }
  [[nodiscard]] std::uint64_t total() const noexcept { return total_; }

 private:
  std::array<Entry, kCapacity> entries_{};
  std::size_t used_ = 0;
  std::uint64_t total_ = 0;
};

// Counts calls per (caller, command type) in a fixed table: no allocation, so the
// counts can still be read while the process shuts down. Not thread safe.
class CommandSampler {
 public:
  static constexpr std::size_t kCapacity = 1024;
  static constexpr std::uint32_t kSamplesPerKey = 3;

  struct Entry {
    std::uint32_t caller = 0;
    std::uint8_t type = 0;
    std::uint64_t count = 0;
  };

  // Calls recorded so far for this key including this one; 0 when the table is
  // full and the key is new.
  std::uint64_t record(std::uint32_t caller, std::uint8_t type) noexcept;

  [[nodiscard]] std::span<const Entry> entries() const noexcept {
    return std::span(entries_).first(used_);
  }
  [[nodiscard]] std::uint64_t total() const noexcept { return total_; }

 private:
  std::array<Entry, kCapacity> entries_{};
  std::size_t used_ = 0;
  std::uint64_t total_ = 0;
};

}  // namespace mf3::bridge
