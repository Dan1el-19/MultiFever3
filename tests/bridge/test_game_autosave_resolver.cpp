#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string_view>

#include "mf3/bridge/symbol_resolver.hpp"
#include "pe_builder.hpp"

// A synthetic image with the shape that docs/re_notes/game_autosave_40444.md describes for
// UI::CGameUI::AutoSave (D-161): AutoSave with its name, assertion and overlay strings, its
// completion lambda and that lambda's std::function vtable, AutoSave2 calling CommandList::Add,
// and DoStep, the only caller of AutoSave.

namespace {

using mf3::bridge::resolve_game_autosave_targets;
using mf3::core::Errc;
using namespace mf3::test;

constexpr std::uint64_t kBase = 0x140000000;
constexpr std::uint32_t kAddFn = kText + 0x100;
constexpr std::uint32_t kAutoSave = kText + 0x200;
constexpr std::uint32_t kAutoSave2 = kText + 0x400;
constexpr std::uint32_t kLambdaFn = kText + 0x500;
constexpr std::uint32_t kDoStep = kText + 0x600;
constexpr std::uint32_t kHelper = kText + 0x700;  // a plain callee of AutoSave
constexpr std::uint32_t kOther = kText + 0x800;   // an unrelated function
constexpr std::uint32_t kNameString = kRdata + 0x1000;
constexpr std::uint32_t kAssertString = kRdata + 0x1040;
constexpr std::uint32_t kOverlayString = kRdata + 0x1080;
constexpr std::uint32_t kLambdaNameString = kRdata + 0x10C0;
constexpr std::uint32_t kLambdaAssertString = kRdata + 0x1100;
constexpr std::uint32_t kLambdaVtable = kRdata + 0x1800;  // {.., .., _Do_call}

void build(PeBuilder& pe) {
  pe.text(kNameString, "UI::CGameUI::AutoSave");
  pe.text(kAssertString, "!IsCurrentlySaving()");
  pe.text(kOverlayString, "Autosave...");
  pe.text(kLambdaNameString, "UI::CGameUI::AutoSave::<lambda_1>::operator ()");
  pe.text(kLambdaAssertString, "IsCurrentlySaving()");

  pe.function(kAddFn, kAddFn + 0x40);

  pe.function(kAutoSave, kAutoSave + 0x180);
  pe.lea(kAutoSave + 0x20, kOverlayString);
  pe.call(kAutoSave + 0x30, kHelper);
  pe.lea(kAutoSave + 0x60, kLambdaVtable);
  pe.call(kAutoSave + 0x80, kAutoSave2);
  pe.lea(kAutoSave + 0x150, kNameString);
  pe.lea(kAutoSave + 0x160, kAssertString);

  pe.function(kAutoSave2, kAutoSave2 + 0x80);
  pe.call(kAutoSave2 + 0x40, kAddFn);

  pe.function(kLambdaFn, kLambdaFn + 0x80);
  pe.lea(kLambdaFn + 0x40, kLambdaNameString);
  pe.lea(kLambdaFn + 0x50, kLambdaAssertString);
  pe.put64(kLambdaVtable + 0x10, kBase + kLambdaFn);

  pe.function(kDoStep, kDoStep + 0x80);
  pe.call(kDoStep + 0x20, kAutoSave);

  pe.function(kHelper, kHelper + 0x20);
  pe.function(kOther, kOther + 0x80);
}

void require_failure(PeBuilder& pe, Errc error, std::string_view step) {
  const char* failed = "";
  const auto found = resolve_game_autosave_targets(pe.bytes(), kBase, kAddFn, &failed);
  REQUIRE_FALSE(found);
  CHECK(found.error() == error);
  CHECK(std::string_view(failed) == step);
}

}  // namespace

TEST_CASE("AutoSave is found with every cross-check of the note", "[resolver][autosave]") {
  PeBuilder pe;
  build(pe);

  const auto found = resolve_game_autosave_targets(pe.bytes(), kBase, kAddFn);

  REQUIRE(found);
  CHECK(found->auto_save_rva == kAutoSave);
  CHECK(found->lambda_rva == kLambdaFn);
  CHECK(found->vtable_rva == kLambdaVtable);
  CHECK(found->auto_save2_rva == kAutoSave2);
  CHECK(found->call_site_rva == kDoStep + 0x20);
}

TEST_CASE("the AutoSave resolver needs CommandList::Add", "[resolver][autosave]") {
  PeBuilder pe;
  build(pe);
  const char* failed = "";
  const auto found = resolve_game_autosave_targets(pe.bytes(), kBase, 0, &failed);
  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::BadValue);
  CHECK(std::string_view(failed) == "CommandList::Add");
}

TEST_CASE("the AutoSave strings must be unique and in AutoSave", "[resolver][autosave]") {
  PeBuilder pe;
  build(pe);

  SECTION("name missing") {
    pe.put8(kNameString, 'X');
    require_failure(pe, Errc::NotFound, "AutoSave name string");
  }
  SECTION("name twice in the data") {
    pe.text(kRdata + 0x1200, "UI::CGameUI::AutoSave");
    require_failure(pe, Errc::Ambiguous, "AutoSave name string");
  }
  SECTION("name taken twice in the code") {
    pe.lea(kOther + 0x10, kNameString);
    require_failure(pe, Errc::Ambiguous, "AutoSave name string");
  }
  SECTION("assertion in another function") {
    pe.put8(kAutoSave + 0x160, 0x90);
    pe.lea(kOther + 0x10, kAssertString);
    require_failure(pe, Errc::Ambiguous, "AutoSave assertion string");
  }
  SECTION("overlay text missing") {
    pe.put8(kOverlayString, 'X');
    require_failure(pe, Errc::NotFound, "AutoSave overlay string");
  }
  SECTION("overlay text in another function") {
    pe.put8(kAutoSave + 0x20, 0x90);
    pe.lea(kOther + 0x20, kOverlayString);
    require_failure(pe, Errc::Ambiguous, "AutoSave overlay string");
  }
}

TEST_CASE("the completion lambda and its vtable cross-check AutoSave", "[resolver][autosave]") {
  PeBuilder pe;
  build(pe);

  SECTION("lambda name missing") {
    pe.put8(kLambdaNameString, 'X');
    require_failure(pe, Errc::NotFound, "AutoSave lambda name string");
  }
  SECTION("lambda assertion in another function") {
    pe.put8(kLambdaFn + 0x50, 0x90);
    pe.lea(kOther + 0x30, kLambdaAssertString);
    require_failure(pe, Errc::Ambiguous, "AutoSave lambda assertion string");
  }
  SECTION("no pointer to the lambda") {
    pe.put64(kLambdaVtable + 0x10, 0);
    require_failure(pe, Errc::NotFound, "pointer to the AutoSave lambda");
  }
  SECTION("two pointers to the lambda") {
    pe.put64(kLambdaVtable + 0x100, kBase + kLambdaFn);
    require_failure(pe, Errc::Ambiguous, "pointer to the AutoSave lambda");
  }
  SECTION("pointers are read relative to the image base") {
    const char* failed = "";
    const auto found = resolve_game_autosave_targets(pe.bytes(), 0x180000000, kAddFn, &failed);
    REQUIRE_FALSE(found);
    CHECK(std::string_view(failed) == "pointer to the AutoSave lambda");
  }
  SECTION("AutoSave does not take the vtable") {
    pe.put8(kAutoSave + 0x60, 0x90);
    require_failure(pe, Errc::NotFound, "AutoSave takes the lambda vtable");
  }
  SECTION("AutoSave takes the vtable twice") {
    pe.lea(kAutoSave + 0x100, kLambdaVtable);
    require_failure(pe, Errc::Ambiguous, "AutoSave takes the lambda vtable");
  }
}

TEST_CASE("AutoSave reaches CommandList::Add through one AutoSave2", "[resolver][autosave]") {
  PeBuilder pe;
  build(pe);

  SECTION("AutoSave2 does not send the command") {
    pe.put8(kAutoSave2 + 0x40, 0x90);
    require_failure(pe, Errc::NotFound, "AutoSave2 calls CommandList::Add");
  }
  SECTION("AutoSave2 inlined: AutoSave sends the command itself") {
    pe.put8(kAutoSave + 0x80, 0x90);
    pe.call(kAutoSave + 0x90, kAddFn);
    require_failure(pe, Errc::NotFound, "AutoSave2 calls CommandList::Add");
  }
  SECTION("AutoSave2 sends twice") {
    pe.call(kAutoSave2 + 0x60, kAddFn);
    require_failure(pe, Errc::Ambiguous, "AutoSave2 calls CommandList::Add");
  }
  SECTION("two callees of AutoSave send the command") {
    pe.call(kHelper + 0x08, kAddFn);
    require_failure(pe, Errc::Ambiguous, "AutoSave2 calls CommandList::Add");
  }
  SECTION("AutoSave2 has a second caller") {
    pe.call(kOther + 0x40, kAutoSave2);
    require_failure(pe, Errc::Ambiguous, "callers of AutoSave2");
  }
}

TEST_CASE("AutoSave must have exactly one direct call site", "[resolver][autosave]") {
  PeBuilder pe;
  build(pe);

  SECTION("no caller (inlined into DoStep)") {
    pe.put8(kDoStep + 0x20, 0x90);
    require_failure(pe, Errc::NotFound, "callers of AutoSave");
  }
  SECTION("a second caller") {
    pe.call(kOther + 0x50, kAutoSave);
    require_failure(pe, Errc::Ambiguous, "callers of AutoSave");
  }
  SECTION("a tail jump instead of a call") {
    pe.put8(kDoStep + 0x20, 0xE9);
    require_failure(pe, Errc::NotFound, "callers of AutoSave");
  }
}
