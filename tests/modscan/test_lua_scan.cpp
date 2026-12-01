#include <catch2/catch_test_macros.hpp>

#include "mf3/modscan/lua_scan.hpp"

using namespace mf3::modscan;

namespace {

std::vector<std::string> symbols(std::string_view src) {
  std::vector<std::string> out;
  for (const Finding& f : scan_source("t.lua", src)) {
    out.push_back(std::string(rule_id(f.rule)) + " " + f.symbol);
  }
  return out;
}

using V = std::vector<std::string>;

}  // namespace

TEST_CASE("clean mod code gives no findings", "[modscan]") {
  REQUIRE(symbols("local t = {}\nfor k, v in pairs(t) do print(k) end\n"
                  "local x = os.time() + os.clock()\nlocal d = os.date('%Y')\n")
              .empty());
  REQUIRE(symbols("").empty());
}

TEST_CASE("io library", "[modscan]") {
  REQUIRE(symbols("local f = io.open('a.txt')") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("io.write('x')\nio.read()") == V{"MF3-S001 io.write", "MF3-S001 io.read"});
  REQUIRE(symbols("local f = io['open']") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("local lib = io") == V{"MF3-S001 io"});
  REQUIRE(symbols("_G.io.open()") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("_ENV.io.open()") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("_G['io'].open()") == V{"MF3-S001 io.open"});
}

TEST_CASE("os functions", "[modscan]") {
  REQUIRE(symbols("os.getenv('HOME')") == V{"MF3-S002 os.getenv"});
  REQUIRE(symbols("os.difftime(a, b)") == V{"MF3-S002 os.difftime"});
  REQUIRE(symbols("os.exit()") == V{"MF3-S002 os.exit"});
  REQUIRE(symbols("os['getenv']('X')") == V{"MF3-S002 os.getenv"});
  REQUIRE(symbols("os['time']()").empty());
  REQUIRE(symbols("local o = os") == V{"MF3-S002 os"});
  REQUIRE(symbols("x = os.time() - os.clock() + #os.date()").empty());
}

TEST_CASE("loading code and profile files", "[modscan]") {
  REQUIRE(symbols("loadfile('a.lua')") == V{"MF3-S003 loadfile"});
  REQUIRE(symbols("dofile('a.lua')") == V{"MF3-S003 dofile"});
  REQUIRE(symbols("package.loadlib('x', 'y')") == V{"MF3-S003 package.loadlib"});
  REQUIRE(symbols("package.loaded.x = nil").empty());
  REQUIRE(symbols("app.loadUserdata('a')\napp:saveUserdata('b')\nlocal t = app.getAllUserdata()") ==
          V{"MF3-S004 loadUserdata", "MF3-S004 saveUserdata", "MF3-S004 getAllUserdata"});
  REQUIRE(symbols("require('mymod.util')").empty());
}

TEST_CASE("comments and strings are skipped", "[modscan]") {
  REQUIRE(symbols("-- io.open('x')\nlocal a = 1").empty());
  REQUIRE(symbols("--[[ io.open('x')\nos.getenv('y') ]] local a = 1").empty());
  REQUIRE(symbols("--[==[ io.open ]] still comment\n os.getenv ]==] local a = 1").empty());
  REQUIRE(symbols("local s = 'io.open' .. \"os.getenv\"").empty());
  REQUIRE(symbols("local s = [[io.open\nos.getenv]]").empty());
  REQUIRE(symbols("local s = [==[ ]] io.open ]==]").empty());
  REQUIRE(symbols("local s = 'it\\'s io.open'").empty());
  // Code right after a comment or a string is still scanned.
  REQUIRE(symbols("--[[ c ]] io.open()") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("local s = 'a' io.open()") == V{"MF3-S001 io.open"});
  // A line comment ends at the line break.
  REQUIRE(symbols("-- note\nio.open()") == V{"MF3-S001 io.open"});
  // `--[` that is not a long comment is a line comment.
  REQUIRE(symbols("--[ io.open\nio.read()") == V{"MF3-S001 io.read"});
}

TEST_CASE("names that only look like globals", "[modscan]") {
  REQUIRE(symbols("local x = foo.io\nlocal y = foo.os.getenv\nbar:io()").empty());
  REQUIRE(symbols("local radio = 1\nlocal pos = 2\nlocal bios = 3").empty());
  REQUIRE(symbols("local x = a.b._G.io").empty());
  REQUIRE(symbols("x = a .. io").size() == 1);  // concatenation then the global io
  REQUIRE(symbols("local t = 3.5 io.open()") == V{"MF3-S001 io.open"});
}

TEST_CASE("positions and formatting", "[modscan]") {
  const auto f = scan_source("a/b.lua", "local a = 1\n\n  local f = io.open('x')\n");
  REQUIRE(f.size() == 1);
  REQUIRE(f[0].file == "a/b.lua");
  REQUIRE(f[0].line == 3);
  REQUIRE(f[0].column == 13);
  REQUIRE(format_finding(f[0]) ==
          "a/b.lua:3:13: warning MF3-S001: uses the io library (files of the machine can differ "
          "between players) [io.open]");
}

TEST_CASE("line counting across long strings and comments", "[modscan]") {
  const auto f = scan_source("t.lua", "--[[\n\n]]\nlocal s = [[\nx\n]]\nio.open()\n");
  REQUIRE(f.size() == 1);
  REQUIRE(f[0].line == 7);
  REQUIRE(f[0].column == 1);
}

TEST_CASE("BOM, shebang, CRLF and broken input", "[modscan]") {
  REQUIRE(symbols("\xEF\xBB\xBF"
                  "io.open()") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("#!/usr/bin/lua\nio.open()") == V{"MF3-S001 io.open"});
  const auto f = scan_source("t.lua", "local a = 1\r\nio.open()\r\n");
  REQUIRE(f.size() == 1);
  REQUIRE(f[0].line == 2);
  // Unterminated string, comment and bracket do not crash and swallow the rest.
  REQUIRE(symbols("local s = 'abc\nio.open()") == V{"MF3-S001 io.open"});
  REQUIRE(symbols("--[[ never closed\nio.open()").empty());
  REQUIRE(symbols("local s = [[ never closed io.open()").empty());
  REQUIRE(symbols("io").size() == 1);
  REQUIRE(symbols("_G[").empty());
  REQUIRE(symbols("os[ 'ti").empty() == false);  // bare os (unterminated index)
}
