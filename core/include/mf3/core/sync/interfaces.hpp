#pragma once

// Interfaces reserved for v2. Nothing implements them in v1; they exist so that
// v2 features (Merkle state hashing, in-place patching) plug into core/ without
// reshaping the v1 code.

#include <cstdint>
#include <span>
#include <vector>

#include "mf3/core/types.hpp"

namespace mf3::core {

// v2: hierarchical state hash (Merkle) used to locate a diverging subtree.
class IStateHasher {
 public:
  IStateHasher() = default;
  IStateHasher(const IStateHasher&) = delete;
  IStateHasher& operator=(const IStateHasher&) = delete;
  IStateHasher(IStateHasher&&) = delete;
  IStateHasher& operator=(IStateHasher&&) = delete;
  virtual ~IStateHasher() = default;

  [[nodiscard]] virtual Result<Hash256> root_hash(Tick tick) = 0;
  [[nodiscard]] virtual Result<std::vector<Hash256>> node_hashes(
      Tick tick, std::uint16_t depth, std::span<const std::uint32_t> node_indices) = 0;
};

enum class PatchKind : std::uint32_t {
  ApiCmd = 1,
};

// v2: corrects a diverged state without a full reload.
class IStatePatcher {
 public:
  IStatePatcher() = default;
  IStatePatcher(const IStatePatcher&) = delete;
  IStatePatcher& operator=(const IStatePatcher&) = delete;
  IStatePatcher(IStatePatcher&&) = delete;
  IStatePatcher& operator=(IStatePatcher&&) = delete;
  virtual ~IStatePatcher() = default;

  [[nodiscard]] virtual Result<void> apply(PatchKind kind,
                                           std::span<const std::uint8_t> payload) = 0;
};

}  // namespace mf3::core
