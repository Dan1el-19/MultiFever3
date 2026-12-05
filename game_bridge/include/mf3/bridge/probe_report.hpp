#pragma once

// The portable part of the two in-game probes (docs/testing/probes_alloc_gametime.md):
// what they conclude from the numbers they collect, and how the lines in the log look. Both
// probes only observe and write log lines; they change nothing in the game. They are off
// unless mf3\config.txt has `probe_alloc=1` or `probe_gametime=1`.
//
//  1. The allocator probe answers: does the `std::string` that the game's `getenv` wrapper
//     returns live on the process heap, so that a block we allocate with `HeapAlloc` (as
//     os_hooks.cpp does for replies longer than 15 characters) can be released by the game's
//     own destructor? [GRA] Yes: process_heap, bad=0 (docs/re_notes/session_lifecycle_40444.md
//     section 7).
//  2. The GameTime probe answers: how often is CGameTime::GameTimeChanged called, on which
//     threads, and is the counter read inside it already increased? It compares the values
//     read in that hook with the values read in GameScriptSystem::Update.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace mf3::bridge {

// ---------------------------------------------------------------- allocator probe

// MSVC STL: up to this many characters sit inside the std::string, no allocation.
inline constexpr std::uint64_t kProbeSsoCapacity = 15;
// MSVC STL: allocations of this many bytes or more are over-aligned by hand: the pointer
// of the block is stored right before the aligned data.
inline constexpr std::uint64_t kProbeBigAllocation = 4096;
inline constexpr std::uint64_t kProbeBigAlignment = 32;
inline constexpr std::uint64_t kProbeBigPadding = kProbeBigAlignment + sizeof(void*) - 1;

// What was read from one `std::string` that the game's own wrapper returned for an
// environment variable of `expected_size` characters.
struct AllocProbeCase {
  std::string_view name;
  std::uint64_t expected_size = 0;
  std::uint64_t size = 0;
  std::uint64_t capacity = 0;
  bool content_ok = false;            // the characters are the ones that were set
  std::uint64_t data = 0;             // 0 when the characters are inside the string
  std::uint64_t stored_block = 0;     // big only: the pointer stored before `data` (0: unreadable)
  std::int64_t heap_size_data = -1;   // HeapSize(process heap, data); -1: not a block of it
  std::int64_t heap_size_block = -1;  // HeapSize(process heap, stored_block); -1: same
};

enum class AllocVerdict : std::uint8_t {
  Inconclusive,    // the probe could not see what it needed (variable missing, string inline)
  ProcessHeap,     // the game's block is on the process heap: our HeapAlloc blocks fit
  NotProcessHeap,  // the game's block is not a block of the process heap: do not use HeapAlloc
  LayoutDiffers,   // a big block is not laid out like the STL's over-aligned block we copy
};

[[nodiscard]] AllocVerdict classify_alloc_case(const AllocProbeCase& value) noexcept;

// One verdict for a whole run: any NotProcessHeap or LayoutDiffers wins, then Inconclusive,
// and ProcessHeap only when every case is one (an empty list is Inconclusive).
[[nodiscard]] AllocVerdict combine_alloc_verdicts(std::span<const AllocVerdict> verdicts) noexcept;

[[nodiscard]] std::string_view alloc_verdict_text(AllocVerdict verdict) noexcept;

// What to do about it; one line of text for the log.
[[nodiscard]] std::string_view alloc_verdict_advice(AllocVerdict verdict) noexcept;

// "alloc probe case=long len=40 size=40 cap=47 ... verdict=process_heap" (no line end).
[[nodiscard]] std::string format_alloc_case(const AllocProbeCase& value, AllocVerdict verdict);

// ---------------------------------------------------------------- GameTime probe

// One reading of GameTime.tickCount / updateCount, from the hook on
// CGameTime::GameTimeChanged or from the hook on GameScriptSystem::Update.
struct GameTimeProbeSample {
  std::uint32_t thread = 0;
  std::uint32_t time_us = 0;  // low 32 bits of the performance counter in microseconds
  bool readable = false;
  std::int32_t ticks = 0;
  std::int32_t updates = 0;
  std::uint64_t object = 0;              // hook only: the CGameTime itself (rcx); the game keeps
                                         // more than one, each is counted on its own
  std::uint64_t engine = 0;              // hook only: the engine pointer read from the CGameTime
  bool engine_is_update_engine = false;  // hook only: equals the one from the Update hook
  std::uint64_t update_calls = 0;        // Update only: the number of the call
};

// Statistics over a stream of samples, in the order they were queued. Single threaded (the
// writer thread of command_log.cpp). Each on_* returns the text to log now, possibly empty.
class GameTimeProbe {
 public:
  static constexpr std::size_t kMaxThreads = 8;
  static constexpr std::size_t kMaxObjects = 6;        // distinct CGameTime objects told apart
  static constexpr std::uint64_t kDetailHooks = 60;    // hook calls logged one by one
  static constexpr std::uint64_t kDetailUpdates = 40;  // Update calls logged one by one

  [[nodiscard]] std::string on_hook(const GameTimeProbeSample& sample);
  [[nodiscard]] std::string on_update(const GameTimeProbeSample& sample);

  // The totals so far, several lines each ending in '\n'.
  [[nodiscard]] std::string summary() const;
  // The same, but empty when nothing arrived since the last call.
  [[nodiscard]] std::string take_summary();

  [[nodiscard]] std::uint64_t hook_calls() const noexcept { return hook_calls_; }
  [[nodiscard]] std::uint64_t update_calls() const noexcept { return update_calls_; }

 private:
  // Difference between two counters, in the bins -2 or less, -1, 0, +1, +2 or more.
  using Bins = std::array<std::uint64_t, 5>;
  static void bin(Bins& bins, std::int64_t difference) noexcept;

  struct Thread {
    std::uint32_t id = 0;
    std::uint64_t count = 0;
  };
  struct Stream {
    std::uint64_t calls = 0;
    std::uint64_t unreadable = 0;
    std::array<Thread, kMaxThreads> threads{};
    std::size_t thread_count = 0;
    std::uint64_t other_threads = 0;  // calls of threads past kMaxThreads
    bool has_time = false;
    std::uint32_t last_time_us = 0;
    std::uint64_t span_us = 0;  // time from the first to the last call
    std::uint64_t last_gap_us = 0;
    std::uint64_t gap_min_us = 0;
    std::uint64_t gap_max_us = 0;
    std::uint64_t gap_sum_us = 0;
    std::uint64_t gaps = 0;
    // How the counters move from one call to the next.
    bool has_counter = false;
    std::int32_t last_ticks = 0;
    std::int32_t last_updates = 0;
    std::uint64_t updates_back = 0;  // updateCount went down
    std::uint64_t updates_same = 0;
    std::uint64_t updates_step1 = 0;
    std::uint64_t updates_more = 0;  // grew by 2 or more
    std::uint64_t ticks_back = 0;
    std::uint64_t ticks_same = 0;
    std::uint64_t ticks_step1 = 0;
    std::uint64_t ticks_more = 0;
    std::uint64_t paused_ticks = 0;  // tickCount grew while updateCount stood
  };

  // What one CGameTime object (the hook is called for more than one) shows on its own.
  struct Object {
    std::uint64_t id = 0;
    Stream stream;
    Bins minus_prev_update{};  // its updateCount - the last Update's, per call
    Bins minus_next_update{};  // its last call before an Update vs that Update's value
    bool has_pending = false;
    std::int32_t pending_updates = 0;
    std::uint64_t engine_equal = 0;
    std::uint64_t engine_differs = 0;
    std::uint64_t engine_changes = 0;
    bool has_engine = false;
    std::uint64_t last_engine = 0;
  };

  void note(Stream& stream, const GameTimeProbeSample& sample);
  Object* object_for(std::uint64_t id);

  Stream hook_;
  Stream update_;
  std::uint64_t hook_calls_ = 0;
  std::uint64_t update_calls_ = 0;
  std::uint64_t summarized_hook_calls_ = 0;
  std::uint64_t summarized_update_calls_ = 0;

  // The hook against the Update calls around it, all objects together and each on its own.
  bool has_update_ = false;
  std::int32_t last_update_updates_ = 0;
  Bins hook_minus_prev_update_{};  // hook updateCount - the last Update's, per hook call
  Bins hook_minus_next_update_{};  // the last hook before an Update vs that Update's value
  bool has_pending_hook_ = false;
  std::int32_t pending_hook_updates_ = 0;
  std::array<Object, kMaxObjects> objects_{};
  std::size_t object_count_ = 0;
  std::uint64_t other_object_calls_ = 0;  // calls of objects past kMaxObjects
};

}  // namespace mf3::bridge
