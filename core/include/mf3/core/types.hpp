#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace mf3::core {

using ClientId = std::uint32_t;
// The host's own id in TICK_BUNDLE (the same as net's LockstepHost::kHostClientId).
inline constexpr ClientId kHostClientId = 0;
using CompanyId = std::uint32_t;
using Tick = std::uint64_t;
using WorldNonce = std::uint64_t;
using Hash256 = std::array<std::uint8_t, 32>;
using Bytes = std::vector<std::uint8_t>;

// Error codes shared by all of mf3_core. Errors are values, not exceptions.
enum class Errc : std::uint8_t {
  Truncated,       // input ended before the field did
  TooLarge,        // a length, count or payload exceeds its limit
  BadMagic,        // frame magic mismatch
  BadVersion,      // proto_ver mismatch after the handshake
  BadFlags,        // reserved flag bits set
  UnknownMsgType,  // msg_type not defined by the protocol
  BadValue,        // field value outside its domain
  TrailingBytes,   // payload longer than its message
  WrongNonce,      // world_session_nonce does not match the current session
  OutOfOrder,      // tick or sequence violates the lockstep contract
  DuplicateSum,    // the same sum_id appears twice in one StateSum
  UnknownClient,   // client id not registered
  Closed,          // transport closed by the peer
  NotFound,        // a runtime target has no candidate
  Ambiguous,       // a runtime target has more than one candidate
};

// An error value convertible to any Result<T>: `return fail(Errc::Truncated);`.
struct Failure {
  Errc code;
};

[[nodiscard]] constexpr Failure fail(Errc e) noexcept { return Failure{e}; }

// Minimal value-or-error type (the subset of std::expected<T, Errc> that core/
// uses). std::expected is not used because the newest Clang on the CI runners
// (18) reports __cpp_concepts 201907 and libstdc++ 13 then hides std::expected.
template <class T>
class [[nodiscard]] Result {
 public:
  Result(T value) : v_(std::in_place_index<0>, std::move(value)) {}   // NOLINT: implicit by design
  Result(Failure f) noexcept : v_(std::in_place_index<1>, f.code) {}  // NOLINT: implicit by design

  [[nodiscard]] bool has_value() const noexcept { return v_.index() == 0; }
  explicit operator bool() const noexcept { return has_value(); }

  // Precondition for the accessors below: has_value() / !has_value().
  [[nodiscard]] T& operator*() & noexcept { return *std::get_if<0>(&v_); }
  [[nodiscard]] const T& operator*() const& noexcept { return *std::get_if<0>(&v_); }
  [[nodiscard]] T&& operator*() && noexcept { return std::move(*std::get_if<0>(&v_)); }
  [[nodiscard]] T* operator->() noexcept { return std::get_if<0>(&v_); }
  [[nodiscard]] const T* operator->() const noexcept { return std::get_if<0>(&v_); }
  [[nodiscard]] Errc error() const noexcept { return *std::get_if<1>(&v_); }

 private:
  std::variant<T, Errc> v_;
};

template <>
class [[nodiscard]] Result<void> {
 public:
  Result() noexcept = default;
  Result(Failure f) noexcept : ok_(false), err_(f.code) {}  // NOLINT: implicit by design

  [[nodiscard]] bool has_value() const noexcept { return ok_; }
  explicit operator bool() const noexcept { return ok_; }
  [[nodiscard]] Errc error() const noexcept { return err_; }

 private:
  bool ok_ = true;
  Errc err_ = Errc::Truncated;  // meaningful only when !ok_
};

[[nodiscard]] constexpr std::string_view to_string(Errc e) noexcept {
  switch (e) {
    case Errc::Truncated:
      return "truncated";
    case Errc::TooLarge:
      return "too large";
    case Errc::BadMagic:
      return "bad magic";
    case Errc::BadVersion:
      return "bad protocol version";
    case Errc::BadFlags:
      return "bad flags";
    case Errc::UnknownMsgType:
      return "unknown message type";
    case Errc::BadValue:
      return "bad value";
    case Errc::TrailingBytes:
      return "trailing bytes";
    case Errc::WrongNonce:
      return "wrong world session nonce";
    case Errc::OutOfOrder:
      return "out of order";
    case Errc::DuplicateSum:
      return "duplicate sum id";
    case Errc::UnknownClient:
      return "unknown client";
    case Errc::Closed:
      return "closed";
    case Errc::NotFound:
      return "not found";
    case Errc::Ambiguous:
      return "ambiguous";
  }
  return "unknown";
}

}  // namespace mf3::core
