#pragma once

// A synthetic image holding the chain `resolve_command_list_add` follows.

#include <cstdint>

#include "pe_builder.hpp"

namespace mf3::test {

constexpr std::uint32_t kLambda = kText + 0x000;
constexpr std::uint32_t kThunk = kText + 0x080;
constexpr std::uint32_t kThunkJump = kThunk + 3;
constexpr std::uint32_t kBuilder = kText + 0x100;
constexpr std::uint32_t kWrapper = kText + 0x180;
constexpr std::uint32_t kAdd = kText + 0x200;
constexpr std::uint32_t kFirstCaller = kText + 0x400;
constexpr std::uint32_t kLambdaString = kRdata + 0x800;
constexpr std::uint32_t kBulldozerString = kRdata + 0x880;
// {manager, invoker}: code takes the address of the first, the second points to
// the thunk.
constexpr std::uint32_t kVtable = kRdata + 0xC00;

struct CommandListImage {
  std::uint64_t base = 0x140000000;  // what the stored pointers are relative to
  std::uint32_t callers = 20;
  bool bulldozer_calls_add = true;
};

inline void add_command_list(PeBuilder& pe, const CommandListImage& options = {}) {
  pe.text(kLambdaString, "CommandList::Add::<lambda_1>::operator ()");
  pe.text(kBulldozerString, "C:\\\\src\\\\Game\\\\UI\\\\Actions\\\\Bulldozer.cpp");
  pe.function(kLambda, kLambda + 0x40);
  pe.lea(kLambda + 0x10, kLambdaString);
  pe.jmp(kThunkJump, kLambda);  // the thunk has no .pdata entry
  pe.put64(kVtable + 8, options.base + kThunk);
  pe.function(kBuilder, kBuilder + 0x40);
  pe.lea(kBuilder + 0x10, kVtable);
  pe.function(kWrapper, kWrapper + 0x40);
  pe.call(kWrapper + 0x10, kBuilder);
  pe.function(kAdd, kAdd + 0x80);
  pe.call(kAdd + 0x60, kWrapper);
  for (std::uint32_t i = 0; i < options.callers; ++i) {
    const std::uint32_t caller = kFirstCaller + 0x20 * i;
    pe.function(caller, caller + 0x20);
    pe.call(caller + 0x10, kAdd);
  }
  // The first caller (or an unrelated function) holds the Bulldozer.cpp assertion.
  const std::uint32_t bulldozer = options.bulldozer_calls_add ? kFirstCaller : kBuilder;
  pe.lea(bulldozer + 0x02, kBulldozerString);
}

}  // namespace mf3::test
