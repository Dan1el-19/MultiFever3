#pragma once

// Structural equality of channel values, for tests only (the production type has none: a recursive
// operator== is a call cycle for the static analysis and nothing in the bridge needs it).

#include <algorithm>

#include "mf3/bridge/menu_ipc.hpp"

namespace mf3::bridge::ipc {

inline bool operator==(const Value& a, const Value& b) {
  if (a.kind() != b.kind()) {
    return false;
  }
  switch (a.kind()) {
    case Value::Kind::String:
      return a.text() == b.text();
    case Value::Kind::Integer:
      return a.number() == b.number();
    case Value::Kind::Boolean:
      return a.flag() == b.flag();
    case Value::Kind::Table:
      return std::ranges::equal(a.entries(), b.entries(), [](const Entry& x, const Entry& y) {
        return x.key == y.key && x.value == y.value;
      });
  }
  return false;
}

}  // namespace mf3::bridge::ipc
