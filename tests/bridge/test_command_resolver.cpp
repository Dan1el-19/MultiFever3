#include <catch2/catch_test_macros.hpp>
#include <string_view>

#include "command_list_image.hpp"
#include "mf3/bridge/symbol_resolver.hpp"

namespace {

using mf3::bridge::resolve_command_list_add;
using mf3::core::Errc;
using namespace mf3::test;

void require_failure(PeBuilder& pe, Errc error, std::string_view step,
                     std::uint64_t base = CommandListImage{}.base) {
  const char* failed = "";
  const auto found = resolve_command_list_add(pe.bytes(), base, &failed);
  REQUIRE_FALSE(found);
  CHECK(found.error() == error);
  CHECK(std::string_view(failed) == step);
}

}  // namespace

TEST_CASE("Add is found from the name of its lambda", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe);

  const auto found = resolve_command_list_add(pe.bytes(), CommandListImage{}.base);

  REQUIRE(found);
  REQUIRE(found->add_rva == kAdd);
  REQUIRE(found->lambda_rva == kLambda);
  REQUIRE(found->callers == 20);
}

TEST_CASE("pointers are read relative to the given image base", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe);

  require_failure(pe, Errc::NotFound, "pointer to the thunk", 0x180000000);
}

TEST_CASE("an image without the lambda name is not resolved", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe);
  pe.put8(kLambdaString, 'X');

  require_failure(pe, Errc::NotFound, "lambda name string");
}

TEST_CASE("every step of the chain has to be unique", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe);

  SECTION("two jumps to the lambda") {
    pe.jmp(kThunk + 0x20, kLambda);
    require_failure(pe, Errc::Ambiguous, "jump to the lambda");
  }
  SECTION("two pointers to the thunk") {
    pe.put64(kVtable + 0x40, CommandListImage{}.base + kThunk);
    require_failure(pe, Errc::Ambiguous, "pointer to the thunk");
  }
  SECTION("two functions using the vtable") {
    pe.lea(kWrapper + 0x20, kVtable);
    require_failure(pe, Errc::Ambiguous, "function using the vtable");
  }
  SECTION("two callers of the vtable user") {
    pe.call(kAdd + 0x20, kBuilder);
    require_failure(pe, Errc::Ambiguous, "caller of the vtable user");
  }
  SECTION("two callers of the caller") {
    pe.call(kLambda + 0x20, kWrapper);
    require_failure(pe, Errc::Ambiguous, "caller of the caller");
  }
}

TEST_CASE("a function with few callers is not taken for Add", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe, {.callers = mf3::bridge::kMinAddCallers - 1});

  require_failure(pe, Errc::NotFound, "too few callers");
}

TEST_CASE("Add has to be called by the bulldozer code", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe, {.bulldozer_calls_add = false});

  require_failure(pe, Errc::NotFound, "no Bulldozer.cpp function calls it");
}

TEST_CASE("a malformed image is rejected", "[resolver][command]") {
  PeBuilder pe;
  add_command_list(pe);
  pe.put8(0, 0);

  require_failure(pe, Errc::BadValue, "image headers");
}
