#include <catch2/catch_test_macros.hpp>

#include "mf3/bridge/mod_json.hpp"

using namespace mf3::bridge;
using mf3::core::Errc;

TEST_CASE("mod.json: the fields the mod set needs", "[modjson]") {
  const auto m = parse_mod_json(R"({
    "modId": "urbangames_tycoon_1",
    "revision": 1,
    "severityAdd": "None",
    "visible": true,
    "cosmetic": false,
    "autoActivate": true,
    "preRunScript": { "fileName": "x::mod.script@preRunFn", "list": [1, 2.5e3, -4, null, [], {}] },
    "params": [ { "key": "a", "values": ["x", "y"], "defaultIndex": 0 } ]
  })");
  REQUIRE(m.has_value());
  REQUIRE(m->mod_id == "urbangames_tycoon_1");
  REQUIRE(m->revision == 1);
  REQUIRE(m->auto_activate);
}

TEST_CASE("mod.json: defaults and tolerance", "[modjson]") {
  const auto m = parse_mod_json("\xEF\xBB\xBF {\"modId\":\"a\"}\n");
  REQUIRE(m.has_value());
  REQUIRE(m->revision == 0);
  REQUIRE_FALSE(m->auto_activate);
  REQUIRE(parse_mod_json(R"({"modId":"a","modId":"b"})")->mod_id == "b");  // last wins
}

TEST_CASE("mod.json: string escapes", "[modjson]") {
  REQUIRE(parse_mod_json(R"({"modId":"a\"b\\c\/d\n"})")->mod_id == "a\"b\\c/d\n");
  REQUIRE(parse_mod_json(R"({"modId":"Aé€😀"})")->mod_id ==
          "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
  REQUIRE(parse_mod_json(R"({"modId":"\ud83d"})").error() == Errc::BadValue);
  REQUIRE(parse_mod_json(R"({"modId":"\ude00"})").error() == Errc::BadValue);
  REQUIRE(parse_mod_json(R"({"modId":"\x"})").error() == Errc::BadValue);
  REQUIRE(parse_mod_json("{\"modId\":\"a\nb\"}").error() == Errc::BadValue);  // raw control char
}

TEST_CASE("mod.json: invalid input is rejected", "[modjson]") {
  for (const char* bad : {"",
                          "[]",
                          "null",
                          "{",
                          "{}",
                          R"({"modId":""})",
                          R"({"modId":1})",
                          R"({"revision":1})",
                          R"({"modId":"a","revision":-1})",
                          R"({"modId":"a","revision":1.5})",
                          R"({"modId":"a","revision":01})",
                          R"({"modId":"a","revision":4294967296})",
                          R"({"modId":"a","revision":1e2})",
                          R"({"modId":"a","autoActivate":"yes"})",
                          R"({"modId":"a","autoActivate":1})",
                          R"({"modId":"a",})",
                          R"({"modId":"a" "x":1})",
                          R"({"modId":"a","x":[1,})",
                          R"({"modId":"a","x":tru})",
                          R"({"modId":"a","x":.5})",
                          R"({"modId":"a","x":1.})",
                          R"({"modId":"a","x":"unterminated})",
                          R"({modId:"a"})"}) {
    INFO(bad);
    const auto r = parse_mod_json(bad);
    REQUIRE_FALSE(r.has_value());
  }
  REQUIRE(parse_mod_json(R"({"modId":"a"} x)").error() == Errc::TrailingBytes);
}

TEST_CASE("mod.json: limits", "[modjson]") {
  REQUIRE(parse_mod_json(std::string(kMaxModJsonBytes + 1, ' ')).error() == Errc::TooLarge);
  std::string deep = R"({"modId":"a","x":)";
  deep.append(kMaxModJsonDepth + 5, '[');
  deep.append(kMaxModJsonDepth + 5, ']');
  deep += "}";
  REQUIRE(parse_mod_json(deep).error() == Errc::TooLarge);
  std::string ok = R"({"modId":"a","x":)";
  ok.append(10, '[');
  ok.append(10, ']');
  ok += "}";
  REQUIRE(parse_mod_json(ok).has_value());
}
