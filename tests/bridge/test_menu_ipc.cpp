#include <catch2/catch_test_macros.hpp>
#include <string>

#include "../support/ipc_equal.hpp"
#include "mf3/bridge/menu_ipc.hpp"

using namespace mf3::bridge::ipc;

namespace {

// Produced by mod/mf3_menu/content/mf3_menu_ipc.lua (lua5.2) for the table built by `awkward()`;
// the same table is round-tripped in tests/lua/test_menu.lua.
const char* const kLuaHost =
    "lobby.host\n"
    "empty=l:\n"
    "flag=b:true\n"
    "list.1.id=s:a\n"
    "list.1.n=i:1\n"
    "list.2.id=s:b\n"
    "list.2.n=i:2\n"
    "mod_params.~.%3123=i:7\n"
    "mod_params.~.advancedOptions%2EcargoIncome=i:3\n"
    "mod_params.budok_1.monorail=i:16\n"
    "name=s:Dan 100%25%0Aline2%3A%3Dx\n"
    "port=i:27150";

Value awkward() {
  Value root;
  root.set("name", Value::string("Dan 100%\nline2:=x"));
  root.set("port", Value::integer(27150));
  root.set("flag", Value::boolean(true));
  root.set("empty", Value::table());
  Value params;
  Value base;
  base.set("advancedOptions.cargoIncome", Value::integer(3));
  base.set("123", Value::integer(7));  // a digit-only *string* key
  Value budok;
  budok.set("monorail", Value::integer(16));
  params.set("", std::move(base));
  params.set("budok_1", std::move(budok));
  root.set("mod_params", std::move(params));
  Value list;
  Value a;
  a.set("id", Value::string("a"));
  a.set("n", Value::integer(1));
  Value b;
  b.set("id", Value::string("b"));
  b.set("n", Value::integer(2));
  list.set(std::int64_t{1}, std::move(a));
  list.set(std::int64_t{2}, std::move(b));
  root.set("list", std::move(list));
  return root;
}

}  // namespace

TEST_CASE("ipc: encoder output equals the Lua encoder byte for byte", "[menuipc]") {
  const auto body = encode_request("lobby.host", awkward());
  REQUIRE(body.ok());
  REQUIRE(body.value() == kLuaHost);
}

TEST_CASE("ipc: decoder reads what the Lua encoder wrote", "[menuipc]") {
  const auto request = decode_request(kLuaHost);
  REQUIRE(request.ok());
  REQUIRE(request.value().route == "lobby.host");
  REQUIRE(request.value().fields == awkward());
  const Value* digits = request.value().fields.find("mod_params")->find("")->find("123");
  REQUIRE(digits != nullptr);
  REQUIRE(digits->as_integer() == 7);
}

TEST_CASE("ipc: encoding does not depend on insertion order", "[menuipc]") {
  Value a;
  a.set("z", Value::integer(1));
  a.set("a", Value::integer(2));
  Value m;
  m.set(std::int64_t{2}, Value::integer(4));
  m.set(std::int64_t{1}, Value::integer(3));
  a.set("m", std::move(m));
  Value b;
  Value m2;
  m2.set(std::int64_t{1}, Value::integer(3));
  m2.set(std::int64_t{2}, Value::integer(4));
  b.set("m", std::move(m2));
  b.set("a", Value::integer(2));
  b.set("z", Value::integer(1));
  REQUIRE(encode_request("r", a).value() == encode_request("r", b).value());
}

TEST_CASE("ipc: integer keys sort before string keys, numerically", "[menuipc]") {
  Value v;
  v.set("a", Value::integer(0));
  v.set(std::int64_t{10}, Value::integer(0));
  v.set(std::int64_t{2}, Value::integer(0));
  REQUIRE(encode_request("r", v).value() == "r\n2=i:0\n10=i:0\na=i:0");
}

TEST_CASE("ipc: encoder refuses what the wire cannot carry", "[menuipc]") {
  Value big;
  big.set("x", Value::integer(kMaxInteger + 1));
  REQUIRE(encode_request("r", big).error() == "float_not_allowed");
  Value negative_key;
  negative_key.set(std::int64_t{-1}, Value::integer(1));
  REQUIRE(encode_request("r", negative_key).error() == "bad_key");
  REQUIRE(encode_request("bad route", Value::table()).error() == "bad_route");
  REQUIRE(encode_request("", Value::table()).error() == "bad_route");
  REQUIRE(encode_error("bad code", Value::table()).error() == "bad_code");

  Value deep = Value::integer(1);
  for (int i = 0; i < 9; ++i) {
    Value outer;
    outer.set("k", std::move(deep));
    deep = std::move(outer);
  }
  REQUIRE(encode_request("r", deep).error() == "too_deep");

  Value huge;
  huge.set("s", Value::string(std::string(kMaxBody, 'a')));
  REQUIRE(encode_request("r", huge).error() == "too_large");
}

TEST_CASE("ipc: the deepest legal table round trips", "[menuipc]") {
  Value leaf = Value::integer(5);
  for (int i = 0; i < 8; ++i) {
    Value outer;
    outer.set("k", std::move(leaf));
    leaf = std::move(outer);
  }
  const auto body = encode_request("r", leaf);
  REQUIRE(body.ok());
  REQUIRE(body.value() == "r\nk.k.k.k.k.k.k.k=i:5");
  const auto back = decode_request(body.value());
  REQUIRE(back.ok());
  REQUIRE(back.value().fields == leaf);
}

TEST_CASE("ipc: malformed requests are rejected with the Lua reasons", "[menuipc]") {
  REQUIRE(decode_request("r\nnoequals").error() == "bad_line");
  REQUIRE(decode_request("r\na=i:12x").error() == "bad_integer");
  REQUIRE(decode_request("r\na=i:").error() == "bad_integer");
  REQUIRE(decode_request("r\na=s:%zz").error() == "bad_escape");
  REQUIRE(decode_request("r\na=s:%4").error() == "bad_escape");
  REQUIRE(decode_request("r\na=s:100%").error() == "bad_escape");
  REQUIRE(decode_request("r\na=i:1\na=i:2").error() == "duplicate_path");
  REQUIRE(decode_request("r\na=i:1\na.b=i:2").error() == "path_conflict");
  REQUIRE(decode_request("r\na=q:1").error() == "bad_tag");
  REQUIRE(decode_request("r\na=b:yes").error() == "bad_bool");
  REQUIRE(decode_request("bad route\na=i:1").error() == "bad_route");
  REQUIRE(decode_request("").error() == "bad_route");
  REQUIRE(decode_request(std::string(kMaxBody + 1, 'x')).error() == "too_large");
}

TEST_CASE("ipc: paths are checked", "[menuipc]") {
  REQUIRE(decode_request("r\na..b=i:1").error() == "bad_path");
  REQUIRE(decode_request("r\n.a=i:1").error() == "bad_path");
  REQUIRE(decode_request("r\na.=i:1").error() == "bad_path");
  REQUIRE(decode_request("r\na.b.c.d.e.f.g.h.i=i:1").error() == "bad_path");
  REQUIRE(decode_request("r\na.b.c.d.e.f.g.h=i:1").ok());
  // integers that do not fit the wire limit, as value and as key
  REQUIRE(decode_request("r\na=i:9007199254740993").error() == "bad_integer");
  REQUIRE(decode_request("r\na=i:99999999999999999999999").error() == "bad_integer");
  REQUIRE(decode_request("r\n99999999999999999999=i:1").error() == "bad_path");
  REQUIRE(decode_request("r\na=i:-9007199254740992").ok());
}

TEST_CASE("ipc: an empty table may later receive children, a scalar may not", "[menuipc]") {
  const auto ok = decode_request("r\na=l:\na.b=i:1");
  REQUIRE(ok.ok());
  REQUIRE(ok.value().fields.find("a")->find("b")->as_integer() == 1);
  REQUIRE(decode_request("r\na.b=i:1\na=l:").error() == "duplicate_path");
}

TEST_CASE("ipc: the line limit counts a trailing LF like the Lua decoder", "[menuipc]") {
  std::string body = "r";
  for (std::size_t i = 1; i <= kMaxLines; ++i) {
    body += "\n" + std::to_string(i) + "=i:1";
  }
  REQUIRE(decode_request(body).ok());
  REQUIRE(decode_request(body + "\n").error() == "too_many_lines");
  REQUIRE(decode_request(body + "\n99999=i:1").error() == "too_many_lines");
}

TEST_CASE("ipc: blank lines are ignored", "[menuipc]") {
  const auto r = decode_request("r\n\na=i:1\n\n");
  REQUIRE(r.ok());
  REQUIRE(r.value().fields.find("a")->as_integer() == 1);
}

TEST_CASE("ipc: the empty key, escapes and non-ASCII bytes round trip", "[menuipc]") {
  Value v;
  v.set("", Value::string(""));
  v.set("a.b", Value::string(std::string("x\0y", 3)));
  v.set("\xC5\x82\xC3\xB3", Value::string("\xC5\x82\xC3\xB3"
                                          "d\xC5\xBA"));  // UTF-8 key and value
  const auto body = encode_request("r", v);
  REQUIRE(body.ok());
  const auto back = decode_request(body.value());
  REQUIRE(back.ok());
  REQUIRE(back.value().fields == v);
  REQUIRE(back.value().fields.find("a.b")->as_string()->size() == 3);
}

TEST_CASE("ipc: replies", "[menuipc]") {
  const auto ok = decode_reply("ok");
  REQUIRE(ok.ok());
  REQUIRE(ok.value().ok);
  REQUIRE(ok.value().fields == Value::table());
  REQUIRE(encode_reply(Value::table()).value() == "ok");

  Value snap;
  snap.set("phase", Value::string("lobby"));
  snap.set("rev", Value::integer(3));
  const auto body = encode_reply(snap);
  REQUIRE(body.value() == "ok\nphase=s:lobby\nrev=i:3");
  const auto back = decode_reply(body.value());
  REQUIRE(back.ok());
  REQUIRE(back.value().fields == snap);

  Value detail;
  detail.set("detail", Value::string("x y"));
  const auto err = encode_error("port_in_use", detail);
  REQUIRE(err.value() == "err:port_in_use\ndetail=s:x y");
  const auto parsed = decode_reply(err.value());
  REQUIRE(parsed.ok());
  REQUIRE_FALSE(parsed.value().ok);
  REQUIRE(parsed.value().code == "port_in_use");
  REQUIRE(parsed.value().fields == detail);
  REQUIRE(encode_error("x", Value::table()).value() == "err:x");

  REQUIRE(decode_reply("garbage").error() == "bad_reply");
  REQUIRE(decode_reply("").error() == "bad_reply");
  REQUIRE(decode_reply("ok\nbroken").error() == "bad_line");
  // a damaged detail of an error does not hide the error code
  const auto damaged = decode_reply("err:boom\nbroken");
  REQUIRE(damaged.ok());
  REQUIRE(damaged.value().code == "boom");
  REQUIRE(damaged.value().fields == Value::table());
}

TEST_CASE("ipc: truncated and mutated bodies never crash and never decode to garbage",
          "[menuipc]") {
  const std::string body = kLuaHost;
  for (std::size_t i = 0; i <= body.size(); ++i) {
    const auto r = decode_request(body.substr(0, i));
    if (r.ok()) {
      // whatever decodes must re-encode and decode to itself
      const auto again = encode_request(r.value().route, r.value().fields);
      REQUIRE(again.ok());
      REQUIRE(decode_request(again.value()).value().fields == r.value().fields);
    }
  }
  for (std::size_t i = 0; i < body.size(); ++i) {
    for (const char c : {'\0', '=', '.', '%', ':', '\n', 'z'}) {
      std::string mutated = body;
      mutated[i] = c;
      const auto r = decode_request(mutated);
      if (r.ok()) {
        REQUIRE(encode_request(r.value().route, r.value().fields).ok());
      }
    }
  }
}
