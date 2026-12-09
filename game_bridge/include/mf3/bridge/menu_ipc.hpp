#pragma once

// Text codec of the channel between the main-menu tile (mod/mf3_menu) and the bridge: the C++
// mirror of mod/mf3_menu/content/mf3_menu_ipc.lua. The grammar is in
// docs/research/menu_lobby_lua.md §4:
//
//   request: <route>\n<path>=<t>:<value>\n...        reply: ok\n<path>=...   |
//   err:<code>\n<path>=... t = s (string, percent-escaped) | i (integer) | b (true/false) | l
//   (empty table)
//
// A body decodes into a tree of `Value`s. Output is deterministic and byte-identical to the Lua
// encoder (integer keys before string keys, each ascending), so the two sides can be compared
// against shared vectors. Error codes are the Lua ones.
//
// Differences from the Lua decoder, all on input that the Lua encoder never produces: an empty path
// component ("a..b"), an integer outside +-2^53 and a path longer than MAX_DEPTH are rejected here
// instead of being skipped or becoming a float.
//
// Portable, no game headers, no exceptions across the interface. Nothing here has run in the game.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace mf3::bridge::ipc {

inline constexpr std::size_t kMaxBody = 65536;
inline constexpr std::size_t kMaxLines = 4096;
inline constexpr std::size_t kMaxDepth = 8;
inline constexpr std::int64_t kMaxInteger = 9007199254740992;  // 2^53

// A table key: an integer (arrays are 1-based) or a string (the empty string is allowed).
using Key = std::variant<std::int64_t, std::string>;

struct Entry;

// A value of the channel: a string, an integer, a boolean or a table. Values are cheap to copy: the
// entries of a table are shared until one of the copies changes (copy on write), which also keeps
// the type free of call cycles for the static analysis.
class Value {
 public:
  enum class Kind : std::uint8_t { String, Integer, Boolean, Table };

  Value() = default;  // an empty table
  [[nodiscard]] static Value string(std::string text);
  [[nodiscard]] static Value integer(std::int64_t number);
  [[nodiscard]] static Value boolean(bool flag);
  [[nodiscard]] static Value table();

  [[nodiscard]] Kind kind() const noexcept { return kind_; }
  [[nodiscard]] bool is_table() const noexcept { return kind_ == Kind::Table; }

  // Scalars: nullopt when the value has another kind.
  [[nodiscard]] std::optional<std::string_view> as_string() const noexcept;
  [[nodiscard]] std::optional<std::int64_t> as_integer() const noexcept;
  [[nodiscard]] std::optional<bool> as_boolean() const noexcept;
  // The payload without a kind check (empty / 0 / false for another kind).
  [[nodiscard]] const std::string& text() const noexcept { return text_; }
  [[nodiscard]] std::int64_t number() const noexcept { return number_; }
  [[nodiscard]] bool flag() const noexcept { return flag_; }

  // Table access. The entries are ordered like the wire form: integer keys first, then string keys,
  // each ascending. set() replaces an existing key and is ignored on a non-table.
  Value& set(Key key, Value value);
  [[nodiscard]] const Value* find_key(const Key& key) const;
  [[nodiscard]] Value* find_key(const Key& key);
  [[nodiscard]] const Value* find(std::string_view key) const;
  [[nodiscard]] const Value* find(std::int64_t key) const;
  [[nodiscard]] const std::vector<Entry>& entries() const noexcept;

 private:
  void detach();  // make the entries unshared before a change

  Kind kind_ = Kind::Table;
  std::string text_;
  std::int64_t number_ = 0;
  bool flag_ = false;
  std::shared_ptr<std::vector<Entry>> entries_;
};

struct Entry {
  Key key;
  Value value;
};

// Result with the Lua error code as its error: "bad_route", "bad_line", "bad_integer", "bad_bool",
// "bad_tag", "bad_escape", "bad_path", "path_conflict", "duplicate_path", "too_large",
// "too_many_lines", "too_deep", "float_not_allowed", "bad_key", "bad_code", "bad_reply".
template <class T>
class Result {
 public:
  Result(T value) : value_(std::move(value)) {}  // NOLINT(google-explicit-constructor)
  [[nodiscard]] static Result failure(std::string_view code) {
    Result r{T{}};
    r.ok_ = false;
    r.error_ = code;
    return r;
  }
  [[nodiscard]] bool ok() const noexcept { return ok_; }
  [[nodiscard]] const T& value() const noexcept { return value_; }
  [[nodiscard]] T& value() noexcept { return value_; }
  [[nodiscard]] std::string_view error() const noexcept { return error_; }

 private:
  T value_;
  bool ok_ = true;
  std::string_view error_;
};

struct Request {
  std::string route;
  Value fields;  // a table
};

// A reply is either "ok" with fields or "err:<code>" with details.
struct Reply {
  bool ok = true;
  std::string code;  // empty when ok
  Value fields;      // the details of an error, or the payload of an ok
};

[[nodiscard]] Result<Request> decode_request(std::string_view body);
[[nodiscard]] Result<std::string> encode_request(std::string_view route, const Value& fields);

[[nodiscard]] Result<std::string> encode_reply(const Value& fields);
[[nodiscard]] Result<std::string> encode_error(std::string_view code, const Value& fields);
[[nodiscard]] Result<Reply> decode_reply(std::string_view body);

}  // namespace mf3::bridge::ipc
