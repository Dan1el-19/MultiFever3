#pragma once

// Interface reserved for Separate Companies (phase 4). In v1 there is one shared
// company and no implementation.

#include <optional>

#include "mf3/core/types.hpp"

namespace mf3::core {

// Selects the acting company on the simulation thread. The game_bridge
// implementation is a scoped (RAII) guard bound to the world session nonce.
class ICompanyContext {
 public:
  ICompanyContext() = default;
  ICompanyContext(const ICompanyContext&) = delete;
  ICompanyContext& operator=(const ICompanyContext&) = delete;
  ICompanyContext(ICompanyContext&&) = delete;
  ICompanyContext& operator=(ICompanyContext&&) = delete;
  virtual ~ICompanyContext() = default;

  // Fails with WrongNonce when `nonce` is not the current world session.
  [[nodiscard]] virtual Result<void> enter(CompanyId company, WorldNonce nonce) = 0;
  virtual void leave() noexcept = 0;
  [[nodiscard]] virtual std::optional<CompanyId> current() const noexcept = 0;
};

}  // namespace mf3::core
