#pragma once

// A stand-in for the arguments of CommandList::Add in this process's own memory: a
// Command (0x38 bytes), an MSVC style std::function (0x40 bytes) and a weak_ptr, plus an
// "original Add" that records what it got and, like the real one is believed to, takes
// ownership (empties) the arguments.

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

#include "mf3/bridge/deferred_add.hpp"

namespace mf3::bridge::test {

inline bool real_read(std::uint64_t address, void* out, std::size_t size) noexcept {
  if (address < 0x10000) return false;
  std::memcpy(out, reinterpret_cast<const void*>(address), size);
  return true;
}
inline bool real_write(std::uint64_t address, const void* data, std::size_t size) noexcept {
  if (address < 0x10000) return false;
  std::memcpy(reinterpret_cast<void*>(address), data, size);
  return true;
}

inline std::uint64_t addr(const void* p) { return reinterpret_cast<std::uint64_t>(p); }

struct ControlBlock {
  std::uint64_t vtable = 0;
  std::int32_t uses = 1;
  std::int32_t weaks = 1;
};

// One call of Add as the game would make it.
struct FakeCall {
  std::vector<std::byte> data = std::vector<std::byte>(kCommandDataSize);
  std::vector<std::array<std::byte, 16>> revisions;
  alignas(8) std::array<std::byte, kCommandSize> command{};
  alignas(8) std::array<std::byte, kFunctionSize> function{};
  alignas(8) std::array<std::byte, kWeakPtrSize> progress{};
  ControlBlock control;
  std::uint64_t list = 0xABCD0000;

  static void put(std::byte* at, std::uint64_t v) { std::memcpy(at, &v, 8); }
  static std::uint64_t get(const std::byte* at) {
    std::uint64_t v = 0;
    std::memcpy(&v, at, 8);
    return v;
  }

  explicit FakeCall(std::uint8_t type, std::size_t revision_count = 1, bool small_functor = true,
                    std::uint64_t functor_id = 0x1234) {
    data[kCommandTypeOffset] = static_cast<std::byte>(type);
    put(command.data(), addr(data.data()));
    revisions.resize(revision_count);
    for (std::size_t i = 0; i < revision_count; ++i) {
      for (std::size_t b = 0; b < 16; ++b) {
        revisions[i][b] = static_cast<std::byte>(i * 16 + b + 1);
      }
    }
    if (revision_count != 0) {
      put(command.data() + 8, addr(revisions.data()));
      put(command.data() + 16, addr(revisions.data() + revision_count));
      put(command.data() + 24, addr(revisions.data() + revision_count));
    }
    // weak_ptr<CmdProgress>: {object, control block}
    put(progress.data(), 0x5000);
    put(progress.data() + 8, addr(&control));
    // std::function: a small functor in the buffer, implementation pointer into itself;
    // a large one has the pointer outside.
    put(function.data(), functor_id);
    put(function.data() + kFunctionBufferSize,
        small_functor ? addr(function.data()) : 0xDEAD0000 + functor_id);
  }

  [[nodiscard]] AddCall call() {
    return AddCall{.list = list,
                   .command = addr(command.data()),
                   .callback = addr(function.data()),
                   .progress = addr(progress.data()),
                   .return_address = 0x1000};
  }
};

// What the original saw. Copies are taken during the call, then the arguments are emptied.
struct Seen {
  std::uint64_t list = 0;
  std::array<std::byte, kCommandSize> command{};
  std::array<std::byte, kFunctionSize> function{};
  std::array<std::byte, kWeakPtrSize> progress{};
  std::uint64_t function_address = 0;
  std::uint64_t command_address = 0;
  std::vector<std::array<std::byte, 16>> revisions;
};

class FakeOriginal final : public IAddOriginal {
 public:
  std::vector<Seen> calls;
  bool take_ownership = true;

  void* call(void* list, void* result, void* command, void* callback,
             void* progress) noexcept override {
    Seen seen;
    seen.list = addr(list);
    seen.function_address = addr(callback);
    seen.command_address = addr(command);
    std::memcpy(seen.command.data(), command, seen.command.size());
    std::memcpy(seen.function.data(), callback, seen.function.size());
    std::memcpy(seen.progress.data(), progress, seen.progress.size());
    const std::uint64_t begin = FakeCall::get(seen.command.data() + 8);
    const std::uint64_t end = FakeCall::get(seen.command.data() + 16);
    for (std::uint64_t p = begin; begin != 0 && p + 16 <= end; p += 16) {
      std::array<std::byte, 16> element{};
      std::memcpy(element.data(), reinterpret_cast<const void*>(p), 16);
      seen.revisions.push_back(element);
    }
    calls.push_back(seen);
    // Add moves the arguments into the command list: the originals are empty afterwards.
    if (take_ownership) {
      std::memset(command, 0, kCommandSize);
      std::memset(callback, 0, kFunctionSize);
      std::memset(progress, 0, kWeakPtrSize);
    }
    *static_cast<std::uint64_t*>(result) = 0;
    return result;
  }
};

}  // namespace mf3::bridge::test
