#include <catch2/catch_test_macros.hpp>

#include "fake_add.hpp"

using namespace mf3::bridge;
using namespace mf3::bridge::test;
using mf3::core::Errc;

namespace {

bool unreadable(std::uint64_t, void*, std::size_t) noexcept { return false; }
bool unwritable(std::uint64_t, const void*, std::size_t) noexcept { return false; }

std::array<std::byte, 16> zero16() { return {}; }

}  // namespace

TEST_CASE("take moves the arguments out and empties the sources", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall fake(52);
  const auto data_pointer = FakeCall::get(fake.command.data());

  const auto token = store.take(fake.call());
  REQUIRE(token.has_value());
  CHECK(*token != 0);
  CHECK(store.pending() == 1);
  CHECK(original.calls.empty());  // nothing reaches the game yet

  // The caller's objects are empty: destroying them frees nothing of the command.
  CHECK(fake.command == std::array<std::byte, kCommandSize>{});
  CHECK(fake.function == std::array<std::byte, kFunctionSize>{});
  CHECK(fake.progress == zero16());
  CHECK(data_pointer != 0);
}

TEST_CASE("release calls the original with the same command, callback and progress", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall fake(52, 2);
  const auto before = fake.command;
  const auto weak_before = fake.progress;
  const auto token = store.take(fake.call());
  REQUIRE(token.has_value());

  CHECK(store.release(*token));
  REQUIRE(original.calls.size() == 1);
  const Seen& seen = original.calls[0];
  CHECK(seen.list == fake.list);
  CHECK(seen.command == before);  // same variant, same revisions vector, same weak_ptr slot
  CHECK(seen.progress == weak_before);
  CHECK(seen.revisions.size() == 2);
  // A functor in the buffer: the implementation pointer points into the copy that was passed.
  CHECK(FakeCall::get(seen.function.data()) == 0x1234);
  CHECK(FakeCall::get(seen.function.data() + kFunctionBufferSize) == seen.function_address);
  CHECK(seen.function_address != addr(fake.function.data()));

  CHECK(store.pending() == 0);
  CHECK_FALSE(store.release(*token));  // once only
  CHECK(original.calls.size() == 1);
  CHECK(store.stats().taken == 1);
  CHECK(store.stats().released == 1);
}

TEST_CASE("a large functor keeps its heap pointer", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall fake(52, 1, /*small_functor=*/false, 7);
  const auto token = store.take(fake.call());
  REQUIRE(token);
  REQUIRE(store.release(*token));
  CHECK(FakeCall::get(original.calls[0].function.data() + kFunctionBufferSize) == 0xDEAD0000 + 7);
}

TEST_CASE("an empty callback stays empty", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall fake(52);
  fake.function.fill(std::byte{0});
  const auto token = store.take(fake.call());
  REQUIRE(token);
  REQUIRE(store.release(*token));
  CHECK(original.calls[0].function == std::array<std::byte, kFunctionSize>{});
}

TEST_CASE("the callback is dropped when the tool's progress has expired", "[deferred][callback]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);

  SECTION("expired: use count 0") {
    FakeCall fake(52);
    fake.control.uses = 0;  // the tool was closed or changed before the tick
    const auto token = store.take(fake.call());
    REQUIRE(token);
    REQUIRE(store.release(*token));
    REQUIRE(original.calls.size() == 1);  // the command still runs: other peers run it too
    CHECK(original.calls[0].function == std::array<std::byte, kFunctionSize>{});
    CHECK(store.stats().released_no_callback == 1);
  }
  SECTION("alive") {
    FakeCall fake(52);
    const auto token = store.take(fake.call());
    REQUIRE(token);
    REQUIRE(store.release(*token));
    CHECK(FakeCall::get(original.calls[0].function.data()) == 0x1234);
    CHECK(store.stats().released_no_callback == 0);
  }
  SECTION("expires between take and release") {
    FakeCall fake(52);
    const auto token = store.take(fake.call());
    REQUIRE(token);
    fake.control.uses = 0;  // the control block outlives the weak_ptr we hold
    REQUIRE(store.release(*token));
    CHECK(original.calls[0].function == std::array<std::byte, kFunctionSize>{});
  }
  SECTION("no progress at all (empty weak_ptr) is not expiry") {
    FakeCall fake(52);
    fake.progress.fill(std::byte{0});
    const auto token = store.take(fake.call());
    REQUIRE(token);
    REQUIRE(store.release(*token));
    CHECK(FakeCall::get(original.calls[0].function.data()) == 0x1234);
  }
}

TEST_CASE("release_failed spoils the revision so the game reports failure",
          "[deferred][callback]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall fake(52, 2);
  const auto first = fake.revisions[0];
  const auto second = fake.revisions[1];
  const auto token = store.take(fake.call());
  REQUIRE(token);

  CHECK(store.release_failed(*token));
  REQUIRE(original.calls.size() == 1);
  const Seen& seen = original.calls[0];
  REQUIRE(seen.revisions.size() == 2);
  CHECK(seen.revisions[0] != first);
  // The entity id (first 4 bytes) is kept, the revision bytes are inverted.
  CHECK(std::equal(first.begin(), first.begin() + 4, seen.revisions[0].begin()));
  for (std::size_t i = 4; i < 16; ++i) CHECK(seen.revisions[0][i] == (first[i] ^ std::byte{0xFF}));
  CHECK(seen.revisions[1] == second);
  CHECK(FakeCall::get(seen.function.data()) == 0x1234);  // the callback is still delivered
  CHECK(store.stats().released_failed == 1);
}

TEST_CASE("release_failed on a command without entities discards it", "[deferred][callback]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall fake(17, 0);
  const auto token = store.take(fake.call());
  REQUIRE(token);
  CHECK_FALSE(store.release_failed(*token));
  CHECK(original.calls.empty());
  CHECK(store.pending() == 0);
  CHECK(store.stats().discarded == 1);
}

TEST_CASE("take fails without touching the sources", "[deferred]") {
  FakeOriginal original;
  FakeCall fake(52);
  const auto command = fake.command;
  const auto function = fake.function;

  SECTION("unreadable") {
    DeferredStore store(original, unreadable, real_write);
    const auto token = store.take(fake.call());
    REQUIRE_FALSE(token.has_value());
    CHECK(token.error() == Errc::BadValue);
  }
  SECTION("unwritable") {
    DeferredStore store(original, real_read, unwritable);
    const auto token = store.take(fake.call());
    REQUIRE_FALSE(token.has_value());
    CHECK(store.pending() == 0);
    CHECK(store.stats().take_failed == 1);
  }
  SECTION("no callback address") {
    DeferredStore store(original, real_read, real_write);
    auto call = fake.call();
    call.callback = 0;
    CHECK_FALSE(store.take(call).has_value());
  }
  CHECK(fake.command == command);
  CHECK(fake.function == function);
}

TEST_CASE("the store is bounded", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  std::vector<std::unique_ptr<FakeCall>> calls;
  for (std::size_t i = 0; i < DeferredStore::kMaxPending; ++i) {
    calls.push_back(std::make_unique<FakeCall>(24));
    REQUIRE(store.take(calls.back()->call()).has_value());
  }
  FakeCall extra(24);
  const auto refused = store.take(extra.call());
  REQUIRE_FALSE(refused.has_value());
  CHECK(refused.error() == Errc::TooLarge);
  CHECK(FakeCall::get(extra.command.data()) != 0);  // untouched
}

TEST_CASE("release_all runs everything oldest first, discard forgets", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall a(1, 1, true, 0xA);
  FakeCall b(2, 1, true, 0xB);
  FakeCall c(3, 1, true, 0xC);
  const auto ta = store.take(a.call());
  const auto tb = store.take(b.call());
  const auto tc = store.take(c.call());
  REQUIRE((ta && tb && tc));
  CHECK(store.discard(*tb));
  CHECK_FALSE(store.discard(*tb));

  CHECK(store.release_all() == 2);
  REQUIRE(original.calls.size() == 2);
  CHECK(FakeCall::get(original.calls[0].function.data()) == 0xA);
  CHECK(FakeCall::get(original.calls[1].function.data()) == 0xC);
  CHECK(store.pending() == 0);
  CHECK(store.stats().discarded == 1);
}

TEST_CASE("discard_all drops everything pending without calling original", "[deferred]") {
  FakeOriginal original;
  DeferredStore store(original, real_read, real_write);
  FakeCall a(1, 1, true, 0x11);
  FakeCall b(2, 1, true, 0x22);
  REQUIRE(store.take(a.call()).has_value());
  REQUIRE(store.take(b.call()).has_value());
  REQUIRE(store.pending() == 2);

  CHECK(store.discard_all() == 2);
  CHECK(store.pending() == 0);
  CHECK(original.calls.empty());
  CHECK(store.stats().discarded == 2);
  CHECK(store.stats().leaked == 2);
  CHECK(store.discard_all() == 0);
}
