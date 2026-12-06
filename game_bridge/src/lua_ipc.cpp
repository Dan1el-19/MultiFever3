#include "mf3/bridge/lua_ipc.hpp"

#include <charconv>
#include <utility>

namespace mf3::bridge {

core::Result<LuaIpcHeader> parse_lua_ipc_header(std::string_view text) noexcept {
  if (!text.starts_with(kLuaIpcPrefix)) {
    return core::fail(core::Errc::NotFound);
  }
  const std::string_view rest = text.substr(kLuaIpcPrefix.size());
  const std::size_t colon = rest.find(':');
  if (colon == std::string_view::npos) {
    return core::fail(core::Errc::Truncated);
  }
  if (colon == 0 || colon > 10) {
    return core::fail(core::Errc::BadValue);
  }
  const std::string_view len_str = rest.substr(0, colon);
  for (const char ch : len_str) {
    if (ch < '0' || ch > '9') {
      return core::fail(core::Errc::BadValue);
    }
  }
  std::size_t body_len = 0;
  const char* begin = len_str.data();
  const char* end = begin + len_str.size();
  const auto parsed = std::from_chars(begin, end, body_len, 10);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return core::fail(core::Errc::BadValue);
  }
  if (body_len > kMaxLuaIpcBodyBytes) {
    return core::fail(core::Errc::TooLarge);
  }
  return LuaIpcHeader{
      .body_offset = kLuaIpcPrefix.size() + colon + 1U,
      .body_len = body_len,
  };
}

core::Result<std::string_view> unwrap_lua_ipc_request(std::string_view raw) noexcept {
  const auto header = parse_lua_ipc_header(raw);
  if (!header) {
    return core::fail(header.error());
  }
  if (raw.size() < header->body_offset + header->body_len) {
    return core::fail(core::Errc::Truncated);
  }
  if (raw.size() > header->body_offset + header->body_len) {
    return core::fail(core::Errc::TrailingBytes);
  }
  return raw.substr(header->body_offset, header->body_len);
}

std::string wrap_lua_ipc_request(std::string_view body) {
  std::string out;
  out.reserve(kLuaIpcPrefix.size() + 12U + body.size());
  out.append(kLuaIpcPrefix);
  out.append(std::to_string(body.size()));
  out.push_back(':');
  out.append(body);
  return out;
}

std::string sanitize_auto_log_text(std::string_view text) {
  if (text.size() > kMaxAutoLogBytes) text = text.substr(0, kMaxAutoLogBytes);
  std::string out(text);
  for (char& c : out) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20 || u > 0x7E) c = '?';
  }
  return out;
}

void LuaIpcDispatcher::set_auto_log_sink(LineSink sink) noexcept {
  auto_log_sink_.store(sink, std::memory_order_release);
}

void LuaIpcDispatcher::register_handler(std::string prefix, Handler handler) {
  const std::lock_guard lock(mutex_);
  handlers_[std::move(prefix)] = std::move(handler);
  count_.store(handlers_.size(), std::memory_order_release);
}

void LuaIpcDispatcher::unregister_handler(std::string_view prefix) {
  const std::lock_guard lock(mutex_);
  const auto it = handlers_.find(prefix);
  if (it != handlers_.end()) {
    handlers_.erase(it);
    count_.store(handlers_.size(), std::memory_order_release);
  }
}

std::size_t LuaIpcDispatcher::route_count() const noexcept {
  return count_.load(std::memory_order_acquire);
}

std::optional<std::string> LuaIpcDispatcher::dispatch(std::string_view raw,
                                                      std::uint32_t thread_id) const {
  if (!raw.starts_with(kLuaIpcPrefix)) {
    return std::nullopt;
  }
  const auto body = unwrap_lua_ipc_request(raw);
  if (!body) {
    return "ERR:frame:" + std::string(core::to_string(body.error()));
  }
  if (*body == "ping") {
    return "OK:ipc_v1";
  }
  if (body->starts_with(kAutoLogPrefix)) {
    const LineSink sink = auto_log_sink_.load(std::memory_order_acquire);
    if (sink == nullptr) return "ERR:no_sink";
    const std::string line = "auto tid=" + std::to_string(thread_id) + ": " +
                             sanitize_auto_log_text(body->substr(kAutoLogPrefix.size()));
    sink(line.c_str());
    return "OK";
  }
  Handler handler;
  {
    const std::lock_guard lock(mutex_);
    for (const auto& [prefix, fn] : handlers_) {
      if (body->starts_with(prefix)) {
        handler = fn;
        break;
      }
    }
  }
  if (!handler) {
    return "ERR:unknown_route";
  }
  return handler(*body, thread_id);
}

}  // namespace mf3::bridge
