#pragma once

// Payload of CmdKind::SaveNow (docs/AUTOSAVE_DESIGN.md P1, D-84): the host orders every peer to
// save the world at the tick that carries the command. The file name is built by each peer from
// its own world name and `slot`; it never travels.
//
// Format of cmd_data (6 bytes, little-endian):
//   u8  slot       (1 or 2: autosave slots used in turn, never the save being played)
//   u8  flags      (bit 0: started by the game's own autosave timer; other bits must be 0)
//   u32 save_seq   (host's counter of ordered saves, for logs and duplicate detection)

#include <cstddef>
#include <cstdint>
#include <span>

#include "mf3/core/types.hpp"

namespace mf3::core {

inline constexpr std::size_t kSaveNowPayloadBytes = 6;
inline constexpr std::uint8_t kSaveNowSlots = 2;
inline constexpr std::uint8_t kSaveNowFlagAuto = 0x01;

struct SaveNowPayload {
  std::uint8_t slot = 1;
  bool is_auto = true;
  std::uint32_t save_seq = 0;

  friend bool operator==(const SaveNowPayload&, const SaveNowPayload&) = default;
};

[[nodiscard]] Bytes encode_save_now(const SaveNowPayload& payload);

// Strict: exact size, slot in 1..kSaveNowSlots, no unknown flag bits. The result of this
// function decides the exec digest on every peer, so it must not depend on local state.
[[nodiscard]] Result<SaveNowPayload> parse_save_now(std::span<const std::uint8_t> data) noexcept;

}  // namespace mf3::core
