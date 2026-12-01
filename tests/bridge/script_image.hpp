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
  pe.function(kInstaller, kInstaller + 0x20);
  pe.lea(kInstaller + 0x08, kRandomString);
  pe.lea(kInstaller + 0x10, kRandomSeedString);
  pe.function(kRandomUser, kRandomUser + 0x20);
  pe.lea(kRandomUser + 0x08, kRandomString);
}

}  // namespace mf3::test
