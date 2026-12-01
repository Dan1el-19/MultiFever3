#include "mf3/bridge/mod_json.hpp"

#include <cstddef>
#include <vector>

namespace mf3::bridge {

namespace {

using mf3::core::Errc;
using mf3::core::fail;

class Cursor {
 public:
  explicit Cursor(std::string_view s) : s_(s) {}

  void skip_ws() {
    while (i_ < s_.size() &&
           (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) {
      ++i_;
    }
  }
  [[nodiscard]] bool at_end() const { return i_ >= s_.size(); }
  [[nodiscard]] char peek() const { return i_ < s_.size() ? s_[i_] : '\0'; }
  bool eat(char c) {
    if (peek() == c && !at_end()) {
      ++i_;
      return true;
    }
    return false;
  }

  // Parses a string literal at the cursor into `out`.
  bool string(std::string& out) {
    if (!eat('"')) {
      return false;
    }
    out.clear();
    while (!at_end()) {
      const char c = s_[i_++];
      if (c == '"') {
        return true;
      }
      if (static_cast<unsigned char>(c) < 0x20) {
        return false;
      }
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (at_end()) {
        return false;
      }
      const char e = s_[i_++];
      switch (e) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u':
          if (!unicode(out)) {
            return false;
          }
          break;
        default:
          return false;
      }
    }
    return false;  // unterminated
  }

  // Skips any value (iteratively: nesting is bounded by kMaxModJsonDepth, not by the stack).
  // `depth` counts the enclosing arrays/objects of the value. On failure sets `ok` to false
  // and returns the error.
  Errc skip_value(int depth, bool& ok) {
    ok = true;
    std::vector<char> open;  // closers still expected: '}' or ']'
    for (;;) {
      // One value starts here.
      skip_ws();
      const char c = peek();
      bool complete = true;
      if (at_end()) {
        ok = false;
        return Errc::BadValue;
      }
      if (c == '{' || c == '[') {
        if (depth + static_cast<int>(open.size()) >= kMaxModJsonDepth) {
          ok = false;
          return Errc::TooLarge;
        }
        const char close = c == '{' ? '}' : ']';
        ++i_;
        skip_ws();
        if (!eat(close)) {
          open.push_back(close);
          complete = false;
          if (close == '}' && !key_and_colon()) {
            ok = false;
            return Errc::BadValue;
          }
        }
      } else if (c == '"') {
        std::string tmp;
        if (!string(tmp)) {
          ok = false;
          return Errc::BadValue;
        }
      } else if (!(literal("true") || literal("false") || literal("null") || number(nullptr))) {
        ok = false;
        return Errc::BadValue;
      }
      if (!complete) {
        continue;  // the first member of the new container
      }
      // A value is complete: close containers or move to the next member.
      for (;;) {
        if (open.empty()) {
          return Errc::BadValue;
        }
        skip_ws();
        if (eat(',')) {
          if (open.back() == '}' && !key_and_colon()) {
            ok = false;
            return Errc::BadValue;
          }
          break;
        }
        if (eat(open.back())) {
          open.pop_back();
          continue;
        }
        ok = false;
        return Errc::BadValue;
      }
    }
  }

  // Parses a JSON number. With `as_u32` set, only a plain non-negative integer that fits.
  bool number(std::uint32_t* as_u32) {
    const std::size_t start = i_;
    if (peek() == '-') {
      ++i_;
    }
    const std::size_t digits = i_;
    while (peek() >= '0' && peek() <= '9' && !at_end()) {
      ++i_;
    }
    if (i_ == digits) {
      return false;
    }
    const bool plain = s_[start] != '-' && (i_ - digits == 1 || s_[digits] != '0');
    bool integral = true;
    if (peek() == '.' && !at_end()) {
      integral = false;
      ++i_;
      const std::size_t f = i_;
      while (peek() >= '0' && peek() <= '9' && !at_end()) {
        ++i_;
      }
      if (i_ == f) {
        return false;
      }
    }
    if ((peek() == 'e' || peek() == 'E') && !at_end()) {
      integral = false;
      ++i_;
      if (peek() == '+' || peek() == '-') {
        ++i_;
      }
      const std::size_t x = i_;
      while (peek() >= '0' && peek() <= '9' && !at_end()) {
        ++i_;
      }
      if (i_ == x) {
        return false;
      }
    }
    if (as_u32 != nullptr) {
      if (!integral || !plain || i_ - digits > 10) {
        return false;
      }
      std::uint64_t v = 0;
      for (std::size_t k = digits; k < i_; ++k) {
        v = v * 10 + static_cast<std::uint64_t>(s_[k] - '0');
      }
      if (v > 0xFFFFFFFFULL) {
        return false;
      }
      *as_u32 = static_cast<std::uint32_t>(v);
    }
    return true;
  }

  bool literal(std::string_view word) {
    if (s_.substr(i_, word.size()) == word) {
      i_ += word.size();
      return true;
    }
    return false;
  }

 private:
  // `"key" :` of an object member.
  bool key_and_colon() {
    skip_ws();
    std::string key;
    if (!string(key)) {
      return false;
    }
    skip_ws();
    return eat(':');
  }

  bool hex4(std::uint32_t& out) {
    if (i_ + 4 > s_.size()) {
      return false;
    }
    out = 0;
    for (int k = 0; k < 4; ++k) {
      const char h = s_[i_++];
      std::uint32_t d = 0;
      if (h >= '0' && h <= '9') {
        d = static_cast<std::uint32_t>(h - '0');
      } else if (h >= 'a' && h <= 'f') {
        d = static_cast<std::uint32_t>(h - 'a' + 10);
      } else if (h >= 'A' && h <= 'F') {
        d = static_cast<std::uint32_t>(h - 'A' + 10);
      } else {
        return false;
      }
      out = (out << 4) | d;
    }
    return true;
  }

  bool unicode(std::string& out) {
    std::uint32_t cp = 0;
    if (!hex4(cp)) {
      return false;
    }
    if (cp >= 0xD800 && cp <= 0xDBFF) {  // high surrogate: a low one must follow
      std::uint32_t lo = 0;
      if (!literal("\\u") || !hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) {
        return false;
      }
      cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
      return false;
    }
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return true;
  }

  std::string_view s_;
  std::size_t i_ = 0;
};

}  // namespace

mf3::core::Result<ModJson> parse_mod_json(std::string_view text) {
  if (text.size() > kMaxModJsonBytes) {
    return fail(Errc::TooLarge);
  }
  if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") {
    text.remove_prefix(3);
  }
  Cursor c(text);
  c.skip_ws();
  if (!c.eat('{')) {
    return fail(Errc::BadValue);
  }
  ModJson out;
  bool have_id = false;
  c.skip_ws();
  if (!c.eat('}')) {
    for (;;) {
      c.skip_ws();
      std::string key;
      if (!c.string(key)) {
        return fail(Errc::BadValue);
      }
      c.skip_ws();
      if (!c.eat(':')) {
        return fail(Errc::BadValue);
      }
      c.skip_ws();
      if (key == "modId") {
        if (!c.string(out.mod_id)) {
          return fail(Errc::BadValue);
        }
        have_id = true;
      } else if (key == "revision") {
        if (!c.number(&out.revision)) {
          return fail(Errc::BadValue);
        }
      } else if (key == "autoActivate") {
        if (c.literal("true")) {
          out.auto_activate = true;
        } else if (c.literal("false")) {
          out.auto_activate = false;
        } else {
          return fail(Errc::BadValue);
        }
      } else {
        bool ok = true;
        const Errc e = c.skip_value(1, ok);
        if (!ok) {
          return fail(e);
        }
      }
      c.skip_ws();
      if (c.eat(',')) {
        continue;
      }
      if (c.eat('}')) {
        break;
      }
      return fail(Errc::BadValue);
    }
  }
  c.skip_ws();
  if (!c.at_end()) {
    return fail(Errc::TrailingBytes);
  }
  if (!have_id || out.mod_id.empty()) {
    return fail(Errc::BadValue);
  }
  return out;
}

}  // namespace mf3::bridge
