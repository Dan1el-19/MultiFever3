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

namespace {

using mf3::bridge::ReseedTargets;
using mf3::bridge::resolve_reseed_targets;

mf3::bridge::ScriptTargets installer_only() { return {.random_install_rva = kInstaller}; }

void reseed_failure(PeBuilder& pe, Errc error, std::string_view step,
                    std::uint64_t base = kReseedBase) {
  const char* failed = "";
  const auto found = resolve_reseed_targets(pe.bytes(), base, installer_only(), &failed);
  REQUIRE_FALSE(found);
  CHECK(found.error() == error);
  CHECK(std::string_view(failed) == step);
}

}  // namespace

TEST_CASE("the reseed targets are found from their strings and RTTI", "[resolver][reseed]") {
  PeBuilder pe;
  add_scripts(pe);
  add_reseed(pe);

  const auto found = resolve_reseed_targets(pe.bytes(), kReseedBase, installer_only());

  REQUIRE(found);
  REQUIRE(found->callback_count == ReseedTargets::kExpectedCallbacks);
  for (std::uint32_t i = 0; i < found->callback_count; ++i) {
    CHECK(found->callbacks[i] == kFirstCallback + kCallbackSize * i);
  }
  CHECK(found->random_call_rva == kRandomCall);
  CHECK(found->random_seed_call_rva == kSeedCall);
}

TEST_CASE("exactly the expected number of callbacks is accepted", "[resolver][reseed]") {
  PeBuilder pe;
  add_scripts(pe);

  SECTION("one too few") {
    add_reseed(pe, {.callbacks = ReseedTargets::kExpectedCallbacks - 1});
    reseed_failure(pe, Errc::Ambiguous, "script callback count");
  }
  SECTION("one too many") {
    add_reseed(pe, {.callbacks = ReseedTargets::kExpectedCallbacks + 1});
    reseed_failure(pe, Errc::Ambiguous, "script callback count");
  }
  SECTION("none") {
    add_reseed(pe, {.callbacks = 0});
    reseed_failure(pe, Errc::NotFound, "script callbacks");
  }
  SECTION("more than the table holds") {
    add_reseed(pe, {.callbacks = ReseedTargets::kMaxCallbacks + 1});
    reseed_failure(pe, Errc::Ambiguous, "too many script callbacks");
  }
  SECTION("a callback that calls only one function of ScriptRep.cpp does not count") {
    add_reseed(pe);
    pe.put8(kFirstCallback + 0x20, 0x90);  // the second call
    reseed_failure(pe, Errc::Ambiguous, "script callback count");
  }
  SECTION("without the marker string") {
    add_reseed(pe);
    pe.put8(kMarkerString, 'X');
    reseed_failure(pe, Errc::NotFound, "script callbacks");
  }
}

TEST_CASE("the closures have to be found exactly", "[resolver][reseed]") {
  PeBuilder pe;
  add_scripts(pe);
  add_reseed(pe);

  SECTION("no RTTI on the vtable of math.random") {
    pe.put32(kRandomLocator, 0);
    reseed_failure(pe, Errc::NotFound, "math.random closure");
  }
  SECTION("no RTTI on the vtable of math.randomseed") {
    // The search then falls back to the vtable of math.random: the same function.
    pe.put32(kSeedLocator, 0);
    reseed_failure(pe, Errc::Ambiguous, "the two closures are one");
  }
  SECTION("both closures are the same function") {
    pe.put64(kSeedVtable + 16, kReseedBase + kRandomCall);
    reseed_failure(pe, Errc::Ambiguous, "the two closures are one");
  }
  SECTION("the slot does not point into code") {
    pe.put64(kRandomVtable + 16, kReseedBase + kRdata);
    reseed_failure(pe, Errc::NotFound, "math.random closure");
  }
  SECTION("the pointers are relative to another base") {
    reseed_failure(pe, Errc::NotFound, "math.random closure", 0x180000000);
  }
}

TEST_CASE("the game time targets are found from their strings", "[resolver][gametime]") {
  PeBuilder pe;
  add_game_time(pe);

  const auto found = mf3::bridge::resolve_game_time_targets(pe.bytes());

  REQUIRE(found);
  CHECK(found->changed_rva == kChanged);
  CHECK(found->getter_rva == kComponentGetter);
}

TEST_CASE("every step of the game time chain has to be unique", "[resolver][gametime]") {
  PeBuilder pe;
  add_game_time(pe);
  const auto failure = [&](Errc error, std::string_view step) {
    const char* failed = "";
    const auto found = mf3::bridge::resolve_game_time_targets(pe.bytes(), &failed);
    REQUIRE_FALSE(found);
    CHECK(found.error() == error);
    CHECK(std::string_view(failed) == step);
  };

  SECTION("no GameTimeChanged string") {
    pe.put8(kChangedString, 'X');
    failure(Errc::NotFound, "GameTimeChanged string");
  }
  SECTION("no GetDate string") {
    pe.put8(kDateString, 'X');
    failure(Errc::NotFound, "GetDate string");
  }
  SECTION("two functions refer to GameTimeChanged") {
    pe.function(kOtherCaller, kOtherCaller + 0x40);
    pe.lea(kOtherCaller + 0x00, kChangedString);
    failure(Errc::Ambiguous, "GameTimeChanged string");
  }
  SECTION("the two functions do not call the same getter first") {
    pe.call(kDate + 0x10, kOtherGetter);
    failure(Errc::Ambiguous, "component getter differs");
  }
  SECTION("GameTimeChanged calls nothing") {
    pe.put8(kChanged + 0x10, 0x90);
    failure(Errc::NotFound, "component getter call");
  }
}
