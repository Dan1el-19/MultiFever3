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

}  // namespace mf3::bridge
