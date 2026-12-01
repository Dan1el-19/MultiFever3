#pragma once

// Portable pieces of the experimental reseeding of the Lua random generators:
// the seed of a script call and the state of a freshly seeded std::mt19937.
//
// The layout (624 words followed by the position as a 64 bit value) and the
// way a seed becomes words are those of the MSVC std::mt19937 in build 40444 of
// the game (the game's randomseed, docs/spike_40444.md). Used only after the
// checks in the Windows part, never to find a hook target.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "mf3/bridge/command_capture.hpp"

namespace mf3::bridge {

constexpr std::size_t kMtWords = 624;
// Offset of the position (a 64 bit value) behind the words in the generator.
constexpr std::size_t kMtIndexOffset = kMtWords * 4;
// Size of the object: the words and the position.
constexpr std::size_t kMtObjectSize = kMtIndexOffset + 8;

// What the next draw of a script depends on: the world, the script (the strings
// of its script reference) and the simulation counter. Nothing about threads.
[[nodiscard]] std::uint32_t reseed_value(std::uint64_t world_nonce, std::string_view first,
                                         std::string_view second, std::uint64_t counter) noexcept;

// The words a std::mt19937 has right after seed(`seed`). The position is then
// kMtWords, which makes the next draw regenerate the words.
void mt19937_state(std::uint32_t seed, std::span<std::uint32_t, kMtWords> words) noexcept;

// Does the generator object look like a std::mt19937 that was used in the game:
// the position is 1..kMtWords (it is never 0 after a draw, and kMtWords right
// after seeding) and the first word is not 0 (seeding never yields 0 there).
[[nodiscard]] bool generator_looks_valid(std::uint64_t position, std::uint32_t first_word) noexcept;

// The seed a script callback has announced, valid only while that callback is on
// the stack of its thread. The hook is at the entry of the callback and there is
// none at its exit, so the entry is remembered by where it is: the address of its
// return address on the stack (`frame`) and the value stored there.
struct PendingSeed {
  bool pending = false;
  std::uint32_t seed = 0;
  std::uint64_t frame = 0;           // rsp at the entry of the callback
  std::uint64_t return_address = 0;  // what was at `frame`
};

// Farthest a draw may be below the callback's frame; deeper is not a call from it.
constexpr std::uint64_t kMaxCallbackStack = std::uint64_t{4} << 20U;

// True while the callback is still running: the draw (whose own entry is at
// `rsp_now`) is below the callback's frame, and the return address of the callback
// is still where it was. Once the callback has returned the slot is overwritten by
// the next call from the same frame, or the stack is shallower than the frame.
[[nodiscard]] bool pending_is_live(const PendingSeed& pending, std::uint64_t rsp_now,
                                   ReadFn read) noexcept;

}  // namespace mf3::bridge
