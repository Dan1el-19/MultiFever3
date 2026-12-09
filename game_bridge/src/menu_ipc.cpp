#include "mf3/bridge/menu_ipc.hpp"

#include <algorithm>
#include <array>

namespace mf3::bridge::ipc {

namespace {

constexpr std::string_view kHex = "0123456789ABCDEF";

bool is_alnum(char c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
bool is_alpha(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// [%w_%.] : the alphabet of route names and error codes
bool is_name(std::string_view s) noexcept {
  return !s.empty() &&
         std::ranges::all_of(s, [](char c) { return is_alnum(c) || c == '_' || c == '.'; });
}

void append_escaped(std::string& out, char c) {
  const auto u = static_cast<unsigned char>(c);
  out.push_back('%');
  out.push_back(kHex[u >> 4U]);
  out.push_back(kHex[u & 0x0FU]);
}

std::string escape_value(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char c : s) {
    if (is_alnum(c) || c == '_' || c == '.' || c == '~' || c == '/' || c == ' ' || c == '-') {
      out.push_back(c);
    } else {
      append_escaped(out, c);
    }
  }
  return out;
}

int hex_digit(char c) noexcept {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// nullopt for a '%' that is not followed by two hex digits
std::optional<std::string> unescape(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '%') {
      out.push_back(s[i]);
      continue;
    }
    if (i + 2 >= s.size()) {
      return std::nullopt;
    }
    const int hi = hex_digit(s[i + 1]);
    const int lo = hex_digit(s[i + 2]);
    if (hi < 0 || lo < 0) {
      return std::nullopt;
    }
    out.push_back(static_cast<char>((hi << 4) | lo));
    i += 2;
  }
  return out;
}

// ---- encoding -----------------------------------------------------------------------------

Result<std::string> key_part(const Key& key) {
  if (const auto* n = std::get_if<std::int64_t>(&key)) {
    if (*n < 0 || *n > kMaxInteger) {
      return Result<std::string>::failure("bad_key");
    }
    return std::to_string(*n);
  }
  const auto& s = std::get<std::string>(key);
  if (s.empty()) {
    return std::string("~");
  }
  std::string out;
  for (const char c : s) {
    if (is_alnum(c) || c == '_' || c == '-') {
      out.push_back(c);
    } else {
      append_escaped(out, c);
    }
  }
  if (std::ranges::all_of(s, is_digit)) {
    // a digit-only string key must not read back as an integer key
    std::string first;
    append_escaped(first, s[0]);
    out.replace(0, 1, first);
  }
  return out;
}

// returns an error code, or empty on success; recursion is bounded by kMaxDepth
std::string_view flatten(  // NOLINT(misc-no-recursion)
    const Value& value, const std::string& path, std::size_t depth,
    std::vector<std::string>& lines) {
  switch (value.kind()) {
    case Value::Kind::String:
      lines.push_back(path + "=s:" + escape_value(value.text()));
      return {};
    case Value::Kind::Integer: {
      const std::int64_t n = value.number();
      if (n > kMaxInteger || n < -kMaxInteger) {
        return "float_not_allowed";
      }
      lines.push_back(path + "=i:" + std::to_string(n));
      return {};
    }
    case Value::Kind::Boolean:
      lines.push_back(path + (value.flag() ? "=b:true" : "=b:false"));
      return {};
    case Value::Kind::Table:
      break;
  }
  if (depth >= kMaxDepth) {
    return "too_deep";
  }
  if (value.entries().empty()) {
    lines.push_back(path + "=l:");
    return {};
  }
  for (const Entry& e : value.entries()) {
    const auto part = key_part(e.key);
    if (!part.ok()) {
      return part.error();
    }
    const std::string_view err = flatten(e.value, path + "." + part.value(), depth + 1, lines);
    if (!err.empty()) {
      return err;
    }
  }
  return {};
}

Result<std::vector<std::string>> encode_fields(const Value& fields) {
  std::vector<std::string> lines;
  if (!fields.is_table()) {
    return Result<std::vector<std::string>>::failure("not_a_table");
  }
  for (const Entry& e : fields.entries()) {
    const auto part = key_part(e.key);
    if (!part.ok()) {
      return Result<std::vector<std::string>>::failure(part.error());
    }
    const std::string_view err = flatten(e.value, part.value(), 1, lines);
    if (!err.empty()) {
      return Result<std::vector<std::string>>::failure(err);
    }
  }
  return lines;
}

Result<std::string> join(std::string head, const std::vector<std::string>& lines) {
  if (lines.size() > kMaxLines) {
    return Result<std::string>::failure("too_many_lines");
  }
  for (const std::string& l : lines) {
    head += '\n';
    head += l;
  }
  if (head.size() > kMaxBody) {
    return Result<std::string>::failure("too_large");
  }
  return head;
}

// ---- decoding -----------------------------------------------------------------------------

std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> out;
  std::size_t start = 0;
  for (;;) {
    const std::size_t nl = text.find('\n', start);
    if (nl == std::string_view::npos) {
      out.push_back(text.substr(start));
      return out;
    }
    out.push_back(text.substr(start, nl - start));
    start = nl + 1;
  }
}

bool is_path_char(char c) noexcept {
  return is_alnum(c) || c == '_' || c == '.' || c == '%' || c == '~' || c == '-';
}

std::optional<std::int64_t> parse_integer(std::string_view raw) {
  bool negative = false;
  if (!raw.empty() && raw.front() == '-') {
    negative = true;
    raw.remove_prefix(1);
  }
  if (raw.empty() || !std::ranges::all_of(raw, is_digit)) {
    return std::nullopt;
  }
  std::int64_t n = 0;
  for (const char c : raw) {
    n = n * 10 + (c - '0');
    if (n > kMaxInteger) {
      return std::nullopt;  // stops before int64 can overflow
    }
  }
  return negative ? -n : n;
}

// one path component to a key; the error is "bad_path" or "bad_escape"
Result<Key> parse_key(std::string_view part) {
  if (std::ranges::all_of(part, is_digit)) {
    const auto n = parse_integer(part);
    if (!n) {
      return Result<Key>::failure("bad_path");
    }
    return Key{*n};
  }
  if (part == "~") {
    return Key{std::string()};
  }
  auto text = unescape(part);
  if (!text) {
    return Result<Key>::failure("bad_escape");
  }
  return Key{std::move(*text)};
}

Result<Value> parse_value(char tag, std::string_view raw) {
  switch (tag) {
    case 's': {
      auto text = unescape(raw);
      if (!text) {
        return Result<Value>::failure("bad_escape");
      }
      return Value::string(std::move(*text));
    }
    case 'i': {
      const auto n = parse_integer(raw);
      if (!n) {
        return Result<Value>::failure("bad_integer");
      }
      return Value::integer(*n);
    }
    case 'b':
      if (raw == "true") {
        return Value::boolean(true);
      }
      if (raw == "false") {
        return Value::boolean(false);
      }
      return Result<Value>::failure("bad_bool");
    case 'l':
      return Value::table();
    default:
      return Result<Value>::failure("bad_tag");
  }
}

// returns an error code, or empty on success
std::string_view decode_line(std::string_view line, Value& root) {
  const std::size_t eq = line.find('=');
  if (eq == std::string_view::npos || eq == 0 || line.size() < eq + 3) {
    return "bad_line";
  }
  const std::string_view path = line.substr(0, eq);
  if (!std::ranges::all_of(path, is_path_char) || !is_alpha(line[eq + 1]) || line[eq + 2] != ':') {
    return "bad_line";
  }
  const auto value = parse_value(line[eq + 1], line.substr(eq + 3));
  if (!value.ok()) {
    return value.error();
  }

  std::vector<std::string_view> parts;
  for (std::size_t start = 0;;) {
    const std::size_t dot = path.find('.', start);
    parts.push_back(path.substr(start, dot == std::string_view::npos ? dot : dot - start));
    if (dot == std::string_view::npos) {
      break;
    }
    start = dot + 1;
  }
  if (parts.size() > kMaxDepth ||
      std::ranges::any_of(parts, [](std::string_view p) { return p.empty(); })) {
    return "bad_path";
  }

  Value* node = &root;
  for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
    const auto key = parse_key(parts[i]);
    if (!key.ok()) {
      return key.error();
    }
    Value* next = node->find_key(key.value());
    if (next == nullptr) {
      node->set(key.value(), Value::table());
      next = node->find_key(key.value());
    } else if (!next->is_table()) {
      return "path_conflict";
    }
    node = next;
  }
  const auto last = parse_key(parts.back());
  if (!last.ok()) {
    return last.error();
  }
  if (node->find_key(last.value()) != nullptr) {
    return "duplicate_path";
  }
  node->set(last.value(), value.value());
  return {};
}

Result<Value> decode_fields(const std::vector<std::string_view>& lines, std::size_t first) {
  Value root;
  if (lines.size() - first > kMaxLines) {
    return Result<Value>::failure("too_many_lines");
  }
  for (std::size_t i = first; i < lines.size(); ++i) {
    if (lines[i].empty()) {
      continue;
    }
    const std::string_view err = decode_line(lines[i], root);
    if (!err.empty()) {
      return Result<Value>::failure(err);
    }
  }
  return root;
}

}  // namespace

// ---- Value --------------------------------------------------------------------------------

Value Value::string(std::string text) {
  Value v;
  v.kind_ = Kind::String;
  v.text_ = std::move(text);
  return v;
}

Value Value::integer(std::int64_t number) {
  Value v;
  v.kind_ = Kind::Integer;
  v.number_ = number;
  return v;
}

Value Value::boolean(bool flag) {
  Value v;
  v.kind_ = Kind::Boolean;
  v.flag_ = flag;
  return v;
}

Value Value::table() { return Value{}; }

std::optional<std::string_view> Value::as_string() const noexcept {
  if (kind_ != Kind::String) {
    return std::nullopt;
  }
  return std::string_view(text_);
}

std::optional<std::int64_t> Value::as_integer() const noexcept {
  if (kind_ != Kind::Integer) {
    return std::nullopt;
  }
  return number_;
}

std::optional<bool> Value::as_boolean() const noexcept {
  if (kind_ != Kind::Boolean) {
    return std::nullopt;
  }
  return flag_;
}

const std::vector<Entry>& Value::entries() const noexcept {
  static const std::vector<Entry> kEmpty;
  return entries_ ? *entries_ : kEmpty;
}

void Value::detach() {
  if (!entries_) {
    entries_ = std::make_shared<std::vector<Entry>>();
  } else if (entries_.use_count() > 1) {
    entries_ = std::make_shared<std::vector<Entry>>(*entries_);
  }
}

Value& Value::set(Key key, Value value) {
  if (kind_ != Kind::Table) {
    return *this;
  }
  detach();
  auto& entries = *entries_;
  const auto it = std::ranges::lower_bound(entries, key, std::less<>{}, &Entry::key);
  if (it != entries.end() && it->key == key) {
    it->value = std::move(value);
  } else {
    entries.insert(it, Entry{std::move(key), std::move(value)});
  }
  return *this;
}

const Value* Value::find_key(const Key& key) const {
  const auto& entries = this->entries();
  const auto it = std::ranges::lower_bound(entries, key, std::less<>{}, &Entry::key);
  return it != entries.end() && it->key == key ? &it->value : nullptr;
}

Value* Value::find_key(const Key& key) {
  if (kind_ != Kind::Table || !entries_) {
    return nullptr;
  }
  detach();
  const auto it = std::ranges::lower_bound(*entries_, key, std::less<>{}, &Entry::key);
  return it != entries_->end() && it->key == key ? &it->value : nullptr;
}

const Value* Value::find(std::string_view key) const { return find_key(Key{std::string(key)}); }

const Value* Value::find(std::int64_t key) const { return find_key(Key{key}); }

// ---- codec --------------------------------------------------------------------------------

Result<Request> decode_request(std::string_view body) {
  if (body.size() > kMaxBody) {
    return Result<Request>::failure("too_large");
  }
  const auto lines = split_lines(body);
  if (!is_name(lines.front())) {
    return Result<Request>::failure("bad_route");
  }
  auto fields = decode_fields(lines, 1);
  if (!fields.ok()) {
    return Result<Request>::failure(fields.error());
  }
  return Request{std::string(lines.front()), std::move(fields.value())};
}

Result<std::string> encode_request(std::string_view route, const Value& fields) {
  if (!is_name(route)) {
    return Result<std::string>::failure("bad_route");
  }
  const auto lines = encode_fields(fields);
  if (!lines.ok()) {
    return Result<std::string>::failure(lines.error());
  }
  return join(std::string(route), lines.value());
}

Result<std::string> encode_reply(const Value& fields) {
  const auto lines = encode_fields(fields);
  if (!lines.ok()) {
    return Result<std::string>::failure(lines.error());
  }
  return join("ok", lines.value());
}

Result<std::string> encode_error(std::string_view code, const Value& fields) {
  if (!is_name(code)) {
    return Result<std::string>::failure("bad_code");
  }
  const auto lines = encode_fields(fields);
  if (!lines.ok()) {
    return Result<std::string>::failure(lines.error());
  }
  return join("err:" + std::string(code), lines.value());
}

Result<Reply> decode_reply(std::string_view body) {
  if (body.size() > kMaxBody) {
    return Result<Reply>::failure("too_large");
  }
  const auto lines = split_lines(body);
  const std::string_view head = lines.front();
  if (head == "ok") {
    auto fields = decode_fields(lines, 1);
    if (!fields.ok()) {
      return Result<Reply>::failure(fields.error());
    }
    return Reply{true, {}, std::move(fields.value())};
  }
  constexpr std::string_view kErr = "err:";
  if (head.starts_with(kErr) && is_name(head.substr(kErr.size()))) {
    auto detail = decode_fields(lines, 1);
    return Reply{false, std::string(head.substr(kErr.size())),
                 detail.ok() ? std::move(detail.value()) : Value::table()};
  }
  return Result<Reply>::failure("bad_reply");
}

}  // namespace mf3::bridge::ipc
