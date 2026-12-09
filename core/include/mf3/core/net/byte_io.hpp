#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "mf3/core/types.hpp"

namespace mf3::core {

// Little-endian, fixed-width writer. Appends to a caller-owned buffer.
class ByteWriter {
 public:
  explicit ByteWriter(Bytes& out) noexcept : out_(out) {}

  void u8(std::uint8_t v) { out_.push_back(v); }
  void u16(std::uint16_t v) {
    u8(static_cast<std::uint8_t>(v));
    u8(static_cast<std::uint8_t>(v >> 8));
  }
  void u32(std::uint32_t v) {
    u16(static_cast<std::uint16_t>(v));
    u16(static_cast<std::uint16_t>(v >> 16));
  }
  void u64(std::uint64_t v) {
    u32(static_cast<std::uint32_t>(v));
    u32(static_cast<std::uint32_t>(v >> 32));
  }
  void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
  void raw(std::span<const std::uint8_t> b) { out_.insert(out_.end(), b.begin(), b.end()); }
  void hash(const Hash256& h) { raw(h); }

  // u16 length + UTF-8 bytes. Longer than 65535 bytes marks the writer failed.
  void string(std::string_view s) {
    if (s.size() > 0xFFFFU) {
      ok_ = false;
      return;
    }
    u16(static_cast<std::uint16_t>(s.size()));
    for (const char c : s) {
      u8(static_cast<std::uint8_t>(c));
    }
  }
  // u32 length + bytes. Longer than 2^32-1 bytes marks the writer failed.
  void blob(std::span<const std::uint8_t> b) {
    if (b.size() > 0xFFFFFFFFU) {
      ok_ = false;
      return;
    }
    u32(static_cast<std::uint32_t>(b.size()));
    raw(b);
  }

  // Marks the writer failed (a nested encoder rejected its input); encode_payload then reports
  // TooLarge.
  void mark_failed() noexcept { ok_ = false; }
  [[nodiscard]] bool ok() const noexcept { return ok_; }

 private:
  Bytes& out_;
  bool ok_ = true;
};

// Bounds-checked little-endian reader with a sticky error: after the first
// failure every read returns zero/empty and the error is kept. Callers read all
// fields and then check finish(), so decoders stay short and never read past
// the buffer. Counts and lengths are validated against the remaining bytes
// before any allocation.
class ByteReader {
 public:
  explicit ByteReader(std::span<const std::uint8_t> in) noexcept : in_(in) {}

  std::uint8_t u8() {
    const auto b = take(1);
    return b.empty() ? std::uint8_t{0} : b[0];
  }
  std::uint16_t u16() {
    const auto b = take(2);
    return b.empty() ? std::uint16_t{0}
                     : static_cast<std::uint16_t>(b[0] | (static_cast<std::uint16_t>(b[1]) << 8));
  }
  std::uint32_t u32() {
    const std::uint32_t lo = u16();
    const std::uint32_t hi = u16();
    return lo | (hi << 16);
  }
  std::uint64_t u64() {
    const std::uint64_t lo = u32();
    const std::uint64_t hi = u32();
    return lo | (hi << 32);
  }
  std::int32_t i32() { return static_cast<std::int32_t>(u32()); }

  Hash256 hash() {
    Hash256 h{};
    const auto b = take(h.size());
    if (!b.empty()) {
      std::copy(b.begin(), b.end(), h.begin());
    }
    return h;
  }

  // u16 length + bytes; fails with TooLarge when longer than max_len.
  std::string string(std::size_t max_len) {
    const std::size_t len = u16();
    if (len > max_len) {
      set_error(Errc::TooLarge);
      return {};
    }
    const auto b = take(len);
    return {b.begin(), b.end()};
  }

  // u32 length + bytes (a view into the input); fails with TooLarge when longer
  // than max_len.
  std::span<const std::uint8_t> blob(std::size_t max_len) {
    const std::size_t len = u32();
    if (len > max_len) {
      set_error(Errc::TooLarge);
      return {};
    }
    return take(len);
  }

  // u32 element count. Fails with TooLarge when count > max_count, and with
  // Truncated when count * min_elem_size cannot fit in the remaining bytes.
  std::uint32_t count(std::size_t min_elem_size, std::size_t max_count) {
    const std::size_t n = u32();
    if (!ok()) {
      return 0;
    }
    if (n > max_count) {
      set_error(Errc::TooLarge);
      return 0;
    }
    if (min_elem_size != 0 && n > remaining() / min_elem_size) {
      set_error(Errc::Truncated);
      return 0;
    }
    return static_cast<std::uint32_t>(n);
  }

  void set_error(Errc e) noexcept {
    if (ok_) {
      ok_ = false;
      err_ = e;
    }
  }

  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] std::size_t remaining() const noexcept { return in_.size() - pos_; }

  // Success only if no read failed and the whole input was consumed.
  [[nodiscard]] Result<void> finish() const {
    if (!ok_) {
      return fail(err_);
    }
    if (remaining() != 0) {
      return fail(Errc::TrailingBytes);
    }
    return {};
  }

 private:
  std::span<const std::uint8_t> take(std::size_t n) {
    if (!ok_) {
      return {};
    }
    if (n > remaining()) {
      set_error(Errc::Truncated);
      return {};
    }
    const auto out = in_.subspan(pos_, n);
    pos_ += n;
    return out;
  }

  std::span<const std::uint8_t> in_;
  std::size_t pos_ = 0;
  bool ok_ = true;
  Errc err_ = Errc::Truncated;
};

}  // namespace mf3::core
