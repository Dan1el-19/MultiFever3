#pragma once

// Portable framed ASCII IPC protocol for C++ <-> Lua communication over the hooked
// `os.getenv` call site.
//
// Wire framing of the argument string passed to `os.getenv(arg)`:
//   "__MF3_IPC_v1__:<decimal_body_len>:<body>"
//
// Any `os.getenv` argument that does NOT begin with `kLuaIpcPrefix` is ignored by
// the dispatcher (returns std::nullopt) so normal environment lookups pass straight
// through to the game / CRT. Body length is bounded by `kMaxLuaIpcBodyBytes` BEFORE
// any allocation occurs.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "mf3/core/types.hpp"

namespace mf3::bridge {

inline constexpr std::string_view kLuaIpcPrefix = "__MF3_IPC_v1__:";
// 1.5 MiB accommodates a 512 KiB hex-encoded ApiCmd payload plus IPC headers.
inline constexpr std::size_t kMaxLuaIpcBodyBytes = std::size_t{1536} * std::size_t{1024};
// Prefix (15) + up to 7 digits + ':' (1) = 23 bytes max header.
inline constexpr std::size_t kMaxLuaIpcHeaderBytes = 32U;

struct LuaIpcHeader {
  std::size_t body_offset = 0;
  std::size_t body_len = 0;
};

// Parses the header prefix "__MF3_IPC_v1__:<decimal_len>:" from `text` and checks
// `body_len <= kMaxLuaIpcBodyBytes`. Returns NotFound if `text` does not start with
// kLuaIpcPrefix, Truncated if the second ':' is missing, TooLarge if body_len exceeds
// the limit, or BadValue on non-digit length.
[[nodiscard]] core::Result<LuaIpcHeader> parse_lua_ipc_header(std::string_view text) noexcept;

// Validates the full framed request and returns a view of its body.
[[nodiscard]] core::Result<std::string_view> unwrap_lua_ipc_request(std::string_view raw) noexcept;

// Wraps `body` in the canonical "__MF3_IPC_v1__:<len>:<body>" frame.
[[nodiscard]] std::string wrap_lua_ipc_request(std::string_view body);

// The route "auto.log:<text>" (test driver tools/mf3_auto.ps1): the text goes to the bridge log
// with the thread id, so that each instance reports into its own log (bridge.log lines carry the
// pid) instead of the shared stdout.txt. Not a registered route: it does not count in
// route_count() and needs no registration. Text is cut at kMaxAutoLogBytes and non-printable
// bytes become '?'.
inline constexpr std::string_view kAutoLogPrefix = "auto.log:";
inline constexpr std::size_t kMaxAutoLogBytes = 400;
using LineSink = void (*)(const char* line) noexcept;

[[nodiscard]] std::string sanitize_auto_log_text(std::string_view text);

// Thread-safe prefix router for framed Lua IPC messages.
// Uses std::map (ordered by prefix, deterministic).
class LuaIpcDispatcher {
 public:
  using Handler = std::function<std::string(std::string_view body, std::uint32_t thread_id)>;

  void register_handler(std::string prefix, Handler handler);
  void unregister_handler(std::string_view prefix);
  [[nodiscard]] std::size_t route_count() const noexcept;
  // Where "auto.log:" lines go (nullptr = "ERR:no_sink"). Set by the activation code with its log.
  void set_auto_log_sink(LineSink sink) noexcept;

  // Returns std::nullopt when `raw` does not start with kLuaIpcPrefix (pass through to CRT).
  // Otherwise returns the reply string (or "ERR:..." on malformed frame / unknown route).
  [[nodiscard]] std::optional<std::string> dispatch(std::string_view raw,
                                                    std::uint32_t thread_id = 0) const;

 private:
  mutable std::mutex mutex_;
  std::map<std::string, Handler, std::less<>> handlers_;
  std::atomic<std::size_t> count_{0};
  std::atomic<LineSink> auto_log_sink_{nullptr};
};

}  // namespace mf3::bridge
