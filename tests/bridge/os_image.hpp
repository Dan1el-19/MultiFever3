#pragma once

// A synthetic image holding what `resolve_os_time_targets` follows: the luaL_Reg
// table of the `os` library and the call sites of the CRT imports in the functions
// behind it. The functions are laid out so that the Windows tests can fill them with
// real code (add_os_code).

#include <cstdint>

#include "pe_builder.hpp"

namespace mf3::test {

constexpr std::uint64_t kOsBase = 0x140000000;

// The second half of the text and data sections of the builder, which the other
// fixtures leave alone, so that this image can be added to theirs.
constexpr std::uint32_t kOsText = kText + 0x1000;
constexpr std::uint32_t kOsData = kRdata + 0x1000;

constexpr std::uint32_t kOsClock = kOsText + 0x000;
constexpr std::uint32_t kOsTime = kOsText + 0x080;
constexpr std::uint32_t kOsDate = kOsText + 0x100;
constexpr std::uint32_t kLocalTime = kOsText + 0x180;
constexpr std::uint32_t kGmTime = kOsText + 0x200;
constexpr std::uint32_t kOsGetenv = kOsText + 0x280;
constexpr std::uint32_t kGetenvWrapper = kOsText + 0x300;
constexpr std::uint32_t kOtherOsFunction = kOsText + 0x380;  // the other entries of the table
constexpr std::uint32_t kOsFunctionSize = 0x60;

// Call sites (the offsets inside the functions are the ones the code builders use).
constexpr std::uint32_t kClockSite = kOsClock + 0x08;
constexpr std::uint32_t kTimeInTimeSite = kOsTime + 0x08;
constexpr std::uint32_t kMktimeSite = kOsTime + 0x20;
constexpr std::uint32_t kTimeInDateSite = kOsDate + 0x08;
constexpr std::uint32_t kStrftimeSite = kOsDate + 0x20;
constexpr std::uint32_t kLocalCallSite = kOsDate + 0x30;
constexpr std::uint32_t kGmtCallSite = kOsDate + 0x40;
constexpr std::uint32_t kLocalSite = kLocalTime + 0x08;
constexpr std::uint32_t kGmtimeSite = kGmTime + 0x08;
constexpr std::uint32_t kGetenvSite = kOsGetenv + 0x08;
constexpr std::uint32_t kWrapperSite = kGetenvWrapper + 0x08;

constexpr std::uint32_t kOsTable = kOsData + 0x000;
constexpr std::uint32_t kOsNames = kOsData + 0x100;

struct OsImage {
  std::uint64_t base = kOsBase;  // what the stored pointers are relative to
};

struct OsSlots {
  std::uint32_t clock = 0;
  std::uint32_t time = 0;
  std::uint32_t mktime = 0;
  std::uint32_t strftime = 0;
  std::uint32_t localtime = 0;
  std::uint32_t gmtime = 0;
  std::uint32_t getenv = 0;
};

// Writes the functions (as .pdata entries and call instructions) and the table, and
// imports the CRT functions (`_time64` is the builder's first import).
inline OsSlots add_os_time(PeBuilder& pe, const OsImage& options = {}) {
  OsSlots slots;
  slots.time = kIatSlot;
  slots.clock = pe.import("clock");
  slots.mktime = pe.import("_mktime64");
  slots.strftime = pe.import("strftime");
  slots.localtime = pe.import("_localtime64");
  slots.gmtime = pe.import("_gmtime64");
  slots.getenv = pe.import("getenv");

  for (const std::uint32_t function : {kOsClock, kOsTime, kOsDate, kLocalTime, kGmTime, kOsGetenv,
                                       kGetenvWrapper, kOtherOsFunction}) {
    pe.function(function, function + kOsFunctionSize);
  }
  pe.call_import(kClockSite, slots.clock);
  pe.call_import(kTimeInTimeSite, slots.time);
  pe.call_import(kMktimeSite, slots.mktime);
  pe.call_import(kTimeInDateSite, slots.time);
  pe.call_import(kStrftimeSite, slots.strftime);
  pe.call(kLocalCallSite, kLocalTime);
  pe.call(kGmtCallSite, kGmTime);
  pe.call_import(kLocalSite, slots.localtime);
  pe.call_import(kGmtimeSite, slots.gmtime);
  pe.call(kGetenvSite, kGetenvWrapper);
  pe.call_import(kWrapperSite, slots.getenv);

  // The standard order of the Lua 5.2 library; the unused ones point to one function.
  struct Entry {
    const char* name;
    std::uint32_t function;
  };
  const Entry entries[] = {{"clock", kOsClock},
                           {"date", kOsDate},
                           {"difftime", kOtherOsFunction},
                           {"execute", kOtherOsFunction},
                           {"exit", kOtherOsFunction},
                           {"getenv", kOsGetenv},
                           {"remove", kOtherOsFunction},
                           {"rename", kOtherOsFunction},
                           {"setlocale", kOtherOsFunction},
                           {"time", kOsTime},
                           {"tmpname", kOtherOsFunction}};
  std::uint32_t name_at = kOsNames;
  std::uint32_t entry_at = kOsTable;
  for (const Entry& entry : entries) {
    pe.text(name_at, entry.name);
    pe.put64(entry_at, options.base + name_at);
    pe.put64(entry_at + 8, options.base + entry.function);
    name_at += 0x10;
    entry_at += 16;
  }
  // The terminating null entry is already zero.
  return slots;
}

}  // namespace mf3::test
