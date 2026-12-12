#include "mf3/core/cmd/save_now.hpp"

#include "mf3/core/net/byte_io.hpp"

namespace mf3::core {

Bytes encode_save_now(const SaveNowPayload& payload) {
  Bytes out;
  out.reserve(kSaveNowPayloadBytes);
  ByteWriter w(out);
  w.u8(payload.slot);
  w.u8(payload.is_auto ? kSaveNowFlagAuto : std::uint8_t{0});
  w.u32(payload.save_seq);
  return out;
}

Result<SaveNowPayload> parse_save_now(std::span<const std::uint8_t> data) noexcept {
  if (data.size() < kSaveNowPayloadBytes) {
    return fail(Errc::Truncated);
  }
  if (data.size() > kSaveNowPayloadBytes) {
    return fail(Errc::TrailingBytes);
  }
  ByteReader r(data);
  const std::uint8_t slot = r.u8();
  const std::uint8_t flags = r.u8();
  const std::uint32_t seq = r.u32();
  if (!r.ok()) {
    return fail(Errc::Truncated);
  }
  if (slot < 1 || slot > kSaveNowSlots || (flags & ~kSaveNowFlagAuto) != 0) {
    return fail(Errc::BadValue);
  }
  return SaveNowPayload{.slot = slot, .is_auto = (flags & kSaveNowFlagAuto) != 0, .save_seq = seq};
}

}  // namespace mf3::core
