#include <catch2/catch_test_macros.hpp>
#include <string_view>

#include "command_list_image.hpp"
#include "mf3/bridge/symbol_resolver.hpp"
#include "script_image.hpp"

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

TEST_CASE("the script runner and the Lua installer are found from their strings",
          "[resolver][script]") {
  PeBuilder pe;
  add_scripts(pe);

  const auto found = mf3::bridge::resolve_script_targets(pe.bytes());

  REQUIRE(found);
  CHECK(found->update_rva == kUpdate);
  CHECK(found->script_update_rva == kRunner);
  CHECK(found->random_install_rva == kInstaller);
}

TEST_CASE("every step of the script chain has to be unique", "[resolver][script]") {
  PeBuilder pe;
  add_scripts(pe);
  const auto failure = [&](Errc error, std::string_view step) {
    const char* failed = "";
    const auto found = mf3::bridge::resolve_script_targets(pe.bytes(), &failed);
    REQUIRE_FALSE(found);
    CHECK(found.error() == error);
    CHECK(std::string_view(failed) == step);
  };

  SECTION("no lookup string") {
    pe.put8(kLookupString, 'X');
    failure(Errc::NotFound, "script lookup string");
  }
  SECTION("a second caller of the runner") {
    pe.function(kOtherCaller, kOtherCaller + 0x40);
    pe.call(kOtherCaller + 0x10, kRunner);
    failure(Errc::NotFound, "script runner chain");
  }
  SECTION("the loop starter does not use the thread pool") {
    for (std::uint32_t at = 3; at < 31; ++at) pe.put8(kPoolString + at, 'X');
    failure(Errc::NotFound, "script runner chain");
  }
  SECTION("two callers of the loop starter") {
    pe.function(kOtherCaller, kOtherCaller + 0x40);
    pe.call(kOtherCaller + 0x10, kStarter);
    failure(Errc::Ambiguous, "caller of the loop starter");
  }
  SECTION("two installers") {
    pe.lea(kRandomUser + 0x18, kRandomSeedString);
    failure(Errc::Ambiguous, "math.random installer");
  }
  SECTION("no installer") {
    pe.put8(kRandomSeedString, 'X');
    failure(Errc::NotFound, "math.random installer");
  }
}
