#include "mf3/modscan/lua_scan.hpp"

#include <array>
#include <cstddef>
#include <string_view>

namespace mf3::modscan {

namespace {

enum class Tok : std::uint8_t { Ident, String, Dot, Colon, LBracket, RBracket, Other };

struct Token {
  Tok kind = Tok::Other;
  std::string text;  // identifier name or string contents
  std::uint32_t line = 0;
  std::uint32_t col = 0;
};

bool is_ident_start(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
bool is_ident_char(char c) noexcept { return is_ident_start(c) || is_digit(c); }

class Lexer {
 public:
  explicit Lexer(std::string_view text) : s_(text) {}

  std::vector<Token> run() {
    if (s_.size() >= 3 && s_.substr(0, 3) == "\xEF\xBB\xBF") {
      pos_ = 3;
      line_start_ = 3;
    }
    if (pos_ < s_.size() && s_[pos_] == '#') {
      while (pos_ < s_.size() && s_[pos_] != '\n') {
        ++pos_;
      }
    }
    while (pos_ < s_.size()) {
      step();
    }
    return std::move(out_);
  }

 private:
  [[nodiscard]] char at(std::size_t i) const noexcept { return i < s_.size() ? s_[i] : '\0'; }
  [[nodiscard]] std::uint32_t col() const noexcept {
    return static_cast<std::uint32_t>(pos_ - line_start_ + 1);
  }
  void newline() {
    ++line_;
    line_start_ = pos_ + 1;
  }
  void emit(Tok k, std::string text, std::uint32_t line, std::uint32_t column) {
    out_.push_back(Token{k, std::move(text), line, column});
  }

  // Level of a long bracket opening at i ("[" "="* "["), or -1.
  [[nodiscard]] int long_level(std::size_t i) const noexcept {
    if (at(i) != '[') {
      return -1;
    }
    std::size_t j = i + 1;
    int level = 0;
    while (at(j) == '=') {
      ++level;
      ++j;
    }
    return at(j) == '[' ? level : -1;
  }

  // Consumes a long bracket starting at pos_ (already known to open one); returns its text.
  std::string long_body(int level) {
    pos_ += static_cast<std::size_t>(level) + 2;
    std::string body;
    while (pos_ < s_.size()) {
      if (s_[pos_] == ']') {
        std::size_t j = pos_ + 1;
        int n = 0;
        while (at(j) == '=') {
          ++n;
          ++j;
        }
        if (n == level && at(j) == ']') {
          pos_ = j + 1;
          return body;
        }
      }
      if (s_[pos_] == '\n') {
        newline();
      }
      body.push_back(s_[pos_]);
      ++pos_;
    }
    return body;
  }

  void step() {
    const char c = s_[pos_];
    if (c == '\n') {
      newline();
      ++pos_;
      return;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
      ++pos_;
      return;
    }
    const std::uint32_t l = line_;
    const std::uint32_t cl = col();
    if (c == '-' && at(pos_ + 1) == '-') {
      pos_ += 2;
      const int level = long_level(pos_);
      if (level >= 0) {
        (void)long_body(level);
      } else {
        while (pos_ < s_.size() && s_[pos_] != '\n') {
          ++pos_;
        }
      }
      return;
    }
    if (c == '[') {
      const int level = long_level(pos_);
      if (level >= 0) {
        emit(Tok::String, long_body(level), l, cl);
      } else {
        emit(Tok::LBracket, "[", l, cl);
        ++pos_;
      }
      return;
    }
    if (c == '"' || c == '\'') {
      emit(Tok::String, quoted(c), l, cl);
      return;
    }
    if (is_ident_start(c)) {
      const std::size_t b = pos_;
      while (pos_ < s_.size() && is_ident_char(s_[pos_])) {
        ++pos_;
      }
      emit(Tok::Ident, std::string(s_.substr(b, pos_ - b)), l, cl);
      return;
    }
    if (is_digit(c) || (c == '.' && is_digit(at(pos_ + 1)))) {
      while (pos_ < s_.size() && (is_ident_char(s_[pos_]) || s_[pos_] == '.')) {
        ++pos_;
      }
      emit(Tok::Other, "", l, cl);
      return;
    }
    if (c == '.') {
      if (at(pos_ + 1) == '.') {
        pos_ += (at(pos_ + 2) == '.') ? 3 : 2;
        emit(Tok::Other, "", l, cl);
      } else {
        emit(Tok::Dot, ".", l, cl);
        ++pos_;
      }
      return;
    }
    if (c == ':') {
      if (at(pos_ + 1) == ':') {
        pos_ += 2;
        emit(Tok::Other, "", l, cl);
      } else {
        emit(Tok::Colon, ":", l, cl);
        ++pos_;
      }
      return;
    }
    if (c == ']') {
      emit(Tok::RBracket, "]", l, cl);
      ++pos_;
      return;
    }
    emit(Tok::Other, "", l, cl);
    ++pos_;
  }

  std::string quoted(char q) {
    ++pos_;
    std::string v;
    while (pos_ < s_.size()) {
      const char c = s_[pos_];
      if (c == q) {
        ++pos_;
        break;
      }
      if (c == '\n') {
        break;  // unterminated: the line ends the string
      }
      if (c == '\\' && pos_ + 1 < s_.size()) {
        ++pos_;
        if (s_[pos_] == '\n') {
          newline();
        }
        v.push_back(s_[pos_]);
        ++pos_;
        continue;
      }
      v.push_back(c);
      ++pos_;
    }
    return v;
  }

  std::string_view s_;
  std::size_t pos_ = 0;
  std::size_t line_start_ = 0;
  std::uint32_t line_ = 1;
  std::vector<Token> out_;
};

bool is_kind(const std::vector<Token>& t, std::size_t i, Tok k) {
  return i < t.size() && t[i].kind == k;
}

// `.name` or `["name"]` at index i: the member name, and sets `used` to the tokens consumed.
bool member_at(const std::vector<Token>& t, std::size_t i, std::string& name) {
  if (is_kind(t, i, Tok::Dot) && is_kind(t, i + 1, Tok::Ident)) {
    name = t[i + 1].text;
    return true;
  }
  if (is_kind(t, i, Tok::LBracket) && is_kind(t, i + 1, Tok::String) &&
      is_kind(t, i + 2, Tok::RBracket)) {
    name = t[i + 1].text;
    return true;
  }
  return false;
}

bool is_global_table(std::string_view n) noexcept { return n == "_G" || n == "_ENV"; }

bool is_userdata_name(std::string_view n) noexcept {
  return n == "loadUserdata" || n == "saveUserdata" || n == "getAllUserdata";
}

bool os_allowed(std::string_view n) noexcept { return n == "time" || n == "clock" || n == "date"; }

}  // namespace

const char* rule_id(Rule r) noexcept {
  switch (r) {
    case Rule::IoLibrary:
      return "MF3-S001";
    case Rule::OsFunction:
      return "MF3-S002";
    case Rule::LoadFromFile:
      return "MF3-S003";
    case Rule::UserdataFiles:
      return "MF3-S004";
  }
  return "MF3-S???";
}

const char* rule_message(Rule r) noexcept {
  switch (r) {
    case Rule::IoLibrary:
      return "uses the io library (files of the machine can differ between players)";
    case Rule::OsFunction:
      return "uses an os function other than time/clock/date (the result can differ between "
             "players)";
    case Rule::LoadFromFile:
      return "loads code from a file (the file can differ between players)";
    case Rule::UserdataFiles:
      return "reads or writes files of the user's profile (they can differ between players)";
  }
  return "";
}

std::vector<Finding> scan_source(std::string_view file, std::string_view text) {
  const std::vector<Token> t = Lexer(text).run();
  std::vector<Finding> out;
  const auto add = [&](Rule r, const Token& at, std::string symbol) {
    out.push_back(Finding{r, std::string(file), at.line, at.col, std::move(symbol)});
  };

  // `name` is a global that the token `at` refers to; `next` is the index after it.
  const auto check = [&](std::string_view name, const Token& at, std::size_t next) {
    std::string member;
    const bool has_member = member_at(t, next, member);
    if (name == "io") {
      add(Rule::IoLibrary, at, has_member ? "io." + member : "io");
    } else if (name == "os") {
      if (!has_member) {
        add(Rule::OsFunction, at, "os");
      } else if (!os_allowed(member)) {
        add(Rule::OsFunction, at, "os." + member);
      }
    } else if (name == "loadfile" || name == "dofile") {
      add(Rule::LoadFromFile, at, std::string(name));
    } else if (name == "package" && has_member && member == "loadlib") {
      add(Rule::LoadFromFile, at, "package.loadlib");
    }
  };

  for (std::size_t i = 0; i < t.size(); ++i) {
    const Token& tok = t[i];
    if (tok.kind != Tok::Ident) {
      continue;
    }
    if (is_userdata_name(tok.text)) {
      add(Rule::UserdataFiles, tok, tok.text);  // normally a field: app.loadUserdata
      continue;
    }
    const bool after_dot = i > 0 && t[i - 1].kind == Tok::Dot;
    const bool after_colon = i > 0 && t[i - 1].kind == Tok::Colon;
    if (after_colon) {
      continue;  // a method name
    }
    if (after_dot) {
      // Only `_G.name` / `_ENV.name` is still a global.
      if (i >= 2 && t[i - 2].kind == Tok::Ident && is_global_table(t[i - 2].text) &&
          !(i >= 3 && (t[i - 3].kind == Tok::Dot || t[i - 3].kind == Tok::Colon))) {
        check(tok.text, tok, i + 1);
      }
      continue;
    }
    if (is_global_table(tok.text) && is_kind(t, i + 1, Tok::LBracket) &&
        is_kind(t, i + 2, Tok::String) && is_kind(t, i + 3, Tok::RBracket)) {
      check(t[i + 2].text, tok, i + 4);  // _G["io"]
      continue;
    }
    check(tok.text, tok, i + 1);
  }
  return out;
}

std::string format_finding(const Finding& f) {
  return f.file + ":" + std::to_string(f.line) + ":" + std::to_string(f.column) + ": warning " +
         rule_id(f.rule) + ": " + rule_message(f.rule) + " [" + f.symbol + "]";
}

}  // namespace mf3::modscan
