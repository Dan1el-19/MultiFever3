#include <catch2/catch_test_macros.hpp>
#include <type_traits>

#include "mf3/core/company/context.hpp"
#include "mf3/core/sync/interfaces.hpp"

using namespace mf3::core;

static_assert(std::is_abstract_v<IStateHasher>);
static_assert(std::is_abstract_v<IStatePatcher>);
static_assert(std::is_abstract_v<ICompanyContext>);
static_assert(std::has_virtual_destructor_v<IStateHasher>);
static_assert(std::has_virtual_destructor_v<IStatePatcher>);
static_assert(std::has_virtual_destructor_v<ICompanyContext>);

namespace {

class FakeHasher final : public IStateHasher {
 public:
  Result<Hash256> root_hash(Tick tick) override {
    Hash256 h{};
    h[0] = static_cast<std::uint8_t>(tick);
    return h;
  }
  Result<std::vector<Hash256>> node_hashes(Tick, std::uint16_t,
                                           std::span<const std::uint32_t> idx) override {
    return std::vector<Hash256>(idx.size());
  }
};

class FakePatcher final : public IStatePatcher {
 public:
  Result<void> apply(PatchKind kind, std::span<const std::uint8_t>) override {
    if (kind != PatchKind::ApiCmd) {
      return fail(Errc::BadValue);
    }
    ++applied;
    return {};
  }
  int applied = 0;
};

class FakeCompany final : public ICompanyContext {
 public:
  explicit FakeCompany(WorldNonce nonce) : nonce_(nonce) {}
  Result<void> enter(CompanyId c, WorldNonce n) override {
    if (n != nonce_) {
      return fail(Errc::WrongNonce);
    }
    current_ = c;
    return {};
  }
  void leave() noexcept override { current_.reset(); }
  [[nodiscard]] std::optional<CompanyId> current() const noexcept override { return current_; }

 private:
  WorldNonce nonce_;
  std::optional<CompanyId> current_;
};

}  // namespace

TEST_CASE("v2 interfaces are usable through base pointers", "[interfaces]") {
  FakeHasher hasher;
  IStateHasher& h = hasher;
  REQUIRE(h.root_hash(3).has_value());
  REQUIRE((*h.root_hash(3))[0] == 3);
  const std::vector<std::uint32_t> idx = {1, 2, 3};
  REQUIRE(h.node_hashes(1, 2, idx)->size() == 3);

  FakePatcher patcher;
  IStatePatcher& p = patcher;
  REQUIRE(p.apply(PatchKind::ApiCmd, {}).has_value());
  REQUIRE(patcher.applied == 1);
  REQUIRE(p.apply(static_cast<PatchKind>(99), {}).error() == Errc::BadValue);

  FakeCompany company(5);
  ICompanyContext& c = company;
  REQUIRE_FALSE(c.current().has_value());
  REQUIRE(c.enter(2, 5).has_value());
  REQUIRE(c.current() == 2);
  REQUIRE(c.enter(3, 6).error() == Errc::WrongNonce);
  c.leave();
  REQUIRE_FALSE(c.current().has_value());
}
