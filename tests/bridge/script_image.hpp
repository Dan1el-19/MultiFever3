#pragma once

// A synthetic image holding the chain `resolve_script_targets` follows.

#include <cstdint>

#include "pe_builder.hpp"

namespace mf3::test {

constexpr std::uint32_t kLookupString = kRdata + 0x980;
constexpr std::uint32_t kPoolString = kRdata + 0xA00;
constexpr std::uint32_t kRandomString = kRdata + 0xA80;
constexpr std::uint32_t kRandomSeedString = kRdata + 0xAA0;
constexpr std::uint32_t kLookup = kText + 0x800;
constexpr std::uint32_t kRunner = kText + 0x840;
constexpr std::uint32_t kLoop = kText + 0x880;
constexpr std::uint32_t kStarter = kText + 0x8C0;
constexpr std::uint32_t kUpdate = kText + 0x900;
constexpr std::uint32_t kInstaller = kText + 0x940;
constexpr std::uint32_t kRandomUser = kText + 0x980;
constexpr std::uint32_t kOtherCaller = kText + 0x9C0;

inline void add_scripts(PeBuilder& pe) {
  pe.text(kLookupString, "ResTypeRep<struct GameScriptDesc,int>::FindExisting");
  pe.text(kPoolString, "C:\\\\src\\\\framework/core/ThreadPool.h");
  pe.text(kRandomString, "random");
  pe.text(kRandomSeedString, "randomseed");
  pe.function(kLookup, kLookup + 0x20);
  pe.lea(kLookup + 0x08, kLookupString);
  pe.function(kRunner, kRunner + 0x20);
  pe.call(kRunner + 0x08, kLookup);
  pe.function(kLoop, kLoop + 0x20);
  pe.call(kLoop + 0x08, kRunner);
  pe.function(kStarter, kStarter + 0x20);
  pe.call(kStarter + 0x08, kLoop);
  pe.lea(kStarter + 0x10, kPoolString);
  pe.function(kUpdate, kUpdate + 0x20);
  pe.call(kUpdate + 0x08, kStarter);
  pe.function(kInstaller, kInstaller + 0x40);
  pe.lea(kInstaller + 0x18, kRandomString);
  pe.lea(kInstaller + 0x28, kRandomSeedString);
  pe.function(kRandomUser, kRandomUser + 0x20);
  pe.lea(kRandomUser + 0x08, kRandomString);
}

// The parts of `resolve_reseed_targets`: the functions that call a script callback
// (they refer to a marker string and call functions of ScriptRep.cpp), and in the
// installer of add_scripts the vtables of the closures behind math.random and
// math.randomseed (with RTTI, `_Do_call` in the slot at +16).
constexpr std::uint32_t kMarkerString = kRdata + 0xB00;
constexpr std::uint32_t kScriptRepString = kRdata + 0xB40;
constexpr std::uint32_t kRandomVtable = kRdata + 0xD08;
constexpr std::uint32_t kSeedVtable = kRdata + 0xD48;
constexpr std::uint32_t kRandomLocator = kRdata + 0xE00;
constexpr std::uint32_t kSeedLocator = kRdata + 0xE20;
constexpr std::uint32_t kRandomType = kRdata + 0xE40;
constexpr std::uint32_t kSeedType = kRdata + 0xE80;
constexpr std::uint32_t kFirstCallback = kText + 0xA00;
constexpr std::uint32_t kCallbackSize = 0x40;
constexpr std::uint32_t kRepA = kText + 0xD00;
constexpr std::uint32_t kRepB = kText + 0xD40;
constexpr std::uint32_t kRandomCall = kText + 0xE00;
constexpr std::uint32_t kSeedCall = kText + 0xE40;
constexpr std::uint64_t kReseedBase = 0x140000000;

struct ReseedImage {
  std::uint32_t callbacks = 9;
  std::uint64_t base = kReseedBase;  // what the stored pointers are relative to
};

inline void add_reseed(PeBuilder& pe, const ReseedImage& options = {}) {
  pe.text(kMarkerString, "UseFunctionAndCallScriptCreateParamFn");
  pe.text(kScriptRepString, "C:\\\\src\\\\ScriptRep.cpp");
  for (const std::uint32_t rep : {kRepA, kRepB}) {
    pe.function(rep, rep + 0x20);
    pe.lea(rep + 0x08, kScriptRepString);
  }
  for (std::uint32_t i = 0; i < options.callbacks; ++i) {
    const std::uint32_t callback = kFirstCallback + kCallbackSize * i;
    pe.function(callback, callback + kCallbackSize);
    pe.lea(callback + 0x00, kMarkerString);
    pe.call(callback + 0x10, kRepA);
    pe.call(callback + 0x20, kRepB);
  }
  struct Closure {
    std::uint32_t vtable, locator, type, call, lea_at;
  };
  for (const Closure c : {Closure{kRandomVtable, kRandomLocator, kRandomType, kRandomCall, 0x10},
                          Closure{kSeedVtable, kSeedLocator, kSeedType, kSeedCall, 0x20}}) {
    pe.put64(c.vtable - 8, options.base + c.locator);
    pe.put32(c.locator, 1);
    pe.put32(c.locator + 12, c.type);
    pe.put32(c.locator + 20, c.locator);
    pe.text(c.type + 16, ".?AV?$_Func_impl_no_alloc@XX@std@@");
    pe.put64(c.vtable + 16, options.base + c.call);
    pe.lea(kInstaller + c.lea_at, c.vtable);
  }
}

// The parts of `resolve_game_time_targets`: CGameTime::GameTimeChanged and the
// function that refers to CGameTime::GetDate both call the component getter first.
constexpr std::uint32_t kChangedString = kRdata + 0xF00;
constexpr std::uint32_t kDateString = kRdata + 0xF40;
constexpr std::uint32_t kChanged = kText + 0xF00;
constexpr std::uint32_t kDate = kText + 0xF40;
constexpr std::uint32_t kComponentGetter = kText + 0xF80;
constexpr std::uint32_t kOtherGetter = kText + 0xFC0;

inline void add_game_time(PeBuilder& pe) {
  pe.text(kChangedString, "CGameTime::GameTimeChanged");
  pe.text(kDateString, "CGameTime::GetDate");
  pe.function(kChanged, kChanged + 0x20);
  pe.lea(kChanged + 0x00, kChangedString);
  pe.call(kChanged + 0x10, kComponentGetter);
  pe.function(kDate, kDate + 0x20);
  pe.lea(kDate + 0x00, kDateString);
  pe.call(kDate + 0x10, kComponentGetter);
  pe.function(kComponentGetter, kComponentGetter + 0x20);
  pe.function(kOtherGetter, kOtherGetter + 0x20);
}

}  // namespace mf3::test
