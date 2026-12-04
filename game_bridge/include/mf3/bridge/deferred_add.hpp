#pragma once

// Deferred execution of CommandList::Add (docs/SYNC_DESIGN.md §3, decision of the
// coordinator after docs/re_notes/sync_spike_40444.md §3.4).
//
// When the sync detour suppresses an Add call, the arguments of the call must not be
// lost: the command (Command, 0x38 bytes: unique_ptr to the data, vector of revisions,
// weak_ptr<CmdProgress>, success byte), the callback (std::function, 0x40 bytes) and the
// weak_ptr<CmdProgress> (5th argument). `DeferredStore::take` MOVES them out of the
// caller's objects into storage of its own (a bitwise relocation, the sources are left
// empty) and `release` calls the original Add with them later, at the tick the
// lockstep session chose, so the callback and the progress weak_ptr stay intact and a
// build tool does not wait forever.
//
// Layout and ownership assumptions (build 40444, all [UNVERIFIED IN GAME]):
//  * std::function is the MSVC one: 7 words of buffer and, in the last word (+0x38), the
//    pointer to the implementation. A small functor lives in the buffer and the pointer
//    points INTO the function object; relocation fixes that pointer.
//  * Add takes its arguments by value in the MSVC sense: it owns and destroys them
//    (the spike saw Add destroy the Command copy itself and move the weak_ptr). If it does
//    not, a released command leaks its data; nothing is destroyed twice, because the
//    stolen sources are emptied.
//  * The result of Add (a pointer to a counted block) is dropped without destroying it: a
//    small leak per command that had a callback.
//
// Portable on purpose (reads and writes game memory through functions), so it is tested
// on every CI platform.

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

#include "mf3/bridge/command_capture.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

constexpr std::size_t kFunctionSize = 0x40;
constexpr std::size_t kFunctionBufferSize = 0x38;   // the implementation pointer is behind it
constexpr std::size_t kWeakPtrSize = 16;            // {pointer, control block}
constexpr std::size_t kCommandRevisionsOffset = 8;  // std::vector of 16 byte {entity, revision}
constexpr std::size_t kRevisionBytes = kVectorElementSize;

// Writes `size` bytes at `address`; false when it cannot (never faults).
using WriteFn = bool (*)(std::uint64_t address, const void* data, std::size_t size) noexcept;

// The real CommandList::Add (the trampoline of the detour). MSVC x64: this, hidden result,
// Command, std::function, weak_ptr<CmdProgress>; returns the result pointer.
class IAddOriginal {
 public:
  virtual ~IAddOriginal() = default;
  virtual void* call(void* list, void* result, void* command, void* callback,
                     void* progress) noexcept = 0;
};

struct DeferredStats {
  std::uint64_t taken = 0;
  std::uint64_t released = 0;
  std::uint64_t released_failed = 0;       // released with a spoiled revision (see below)
  std::uint64_t released_no_callback = 0;  // the progress weak_ptr had expired
  std::uint64_t discarded = 0;
  std::uint64_t take_failed = 0;
  std::uint64_t leaked = 0;  // storage given up on purpose
};

class DeferredStore {
 public:
  static constexpr std::size_t kMaxPending = 256;

  DeferredStore(IAddOriginal& original, ReadFn read, WriteFn write) noexcept
      : original_(original), read_(read), write_(write) {}

  // Moves the arguments of `call` into the store and empties the originals. Returns the
  // token (never 0). On an error nothing was changed (TooLarge: too many pending,
  // BadValue: unreadable or unwritable arguments), except when emptying the sources fails
  // half way: then the storage is leaked on purpose and BadValue is returned.
  [[nodiscard]] mf3::core::Result<std::uint64_t> take(const AddCall& call) noexcept;

  // Calls the original Add with the stored arguments, on the calling thread (the UI
  // thread: Add is not thread safe). The callback is dropped, not called, when the
  // progress weak_ptr of the command has expired (the tool that was waiting for the
  // result is gone: calling its callback could touch freed memory); the command still
  // runs, because the other peers run it. False: no such token.
  bool release(std::uint64_t token) noexcept;

  // Like release, for a command that will NOT run on the other peers (the host refused
  // it, the session ended): the revision of its first entity is spoiled first, so the
  // game's dispatcher sees a revision mismatch, does not execute it, and reports failure
  // (success = 0) to the callback. [STAT, command_layer_40444.md §2; UNVERIFIED IN GAME]
  // A command without any entity has no revision to spoil: it is discarded instead and the
  // function returns false (the callback is not called).
  bool release_failed(std::uint64_t token) noexcept;

  // Forgets the command: its resources are leaked on purpose (never destroyed here).
  bool discard(std::uint64_t token) noexcept;

  // Releases everything pending, oldest first; the count.
  std::size_t release_all() noexcept;

  // Forgets everything pending without calling the original (when the world is gone); the count.
  std::size_t discard_all() noexcept;

  [[nodiscard]] std::size_t pending() const noexcept;
  [[nodiscard]] DeferredStats stats() const noexcept;

 private:
  struct Entry {
    alignas(8) std::array<std::byte, kCommandSize> command{};
    alignas(8) std::array<std::byte, kFunctionSize> function{};
    alignas(8) std::array<std::byte, kWeakPtrSize> progress{};
    std::uint64_t list = 0;
  };

  std::unique_ptr<Entry> extract(std::uint64_t token) noexcept;
  void run(Entry& entry, bool failed) noexcept;

  IAddOriginal& original_;
  ReadFn read_;
  WriteFn write_;
  mutable std::mutex mutex_;
  std::map<std::uint64_t, std::unique_ptr<Entry>> entries_;
  std::uint64_t next_token_ = 1;
  DeferredStats stats_;
};

}  // namespace mf3::bridge
