#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#include "../support/sha256_portable.hpp"
#include "mf3/bridge/handshake_hashes.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
namespace fs = std::filesystem;

namespace {

class TempDir {
 public:
  TempDir() {
    static std::atomic<unsigned> counter{0};
    path_ = fs::temp_directory_path() /
            ("mf3_hshash_test_" + std::to_string(counter++) + "_" +
             std::to_string(static_cast<unsigned long long>(
                 fs::file_time_type::clock::now().time_since_epoch().count())));
    fs::create_directories(path_);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path_, ec);
  }
  [[nodiscard]] const fs::path& path() const { return path_; }
  void write(const std::string& rel, const std::string& content) const {
    const fs::path p = path_ / rel;
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << content;
  }

 private:
  fs::path path_;
};

const mf3::test::PortableSha256 kSha;
const WholeFileHasher kHasher(kSha);

void user_mod(const TempDir& d, const std::string& id, const std::string& lua) {
  d.write("user/mods/" + id + "/mod.json", R"({"modId":")" + id + R"(","revision":1})");
  d.write("user/mods/" + id + "/content/mod.script.lua", lua);
}

HandshakeInputs inputs_for(const TempDir& d) {
  HandshakeInputs in;
  in.game_build = 40444;
  in.mf3_version = 0x100;
  in.hook_ids = {"makeseed", "reseed"};
  in.roots = ModRoots{d.path() / "game", d.path() / "user"};
  return in;
}

HandshakeHashes compute(const HandshakeInputs& in) {
  std::string error;
  const auto h = compute_handshake_hashes(in, kSha, kHasher, error);
  INFO(error);
  REQUIRE(h.has_value());
  return *h;
}

}  // namespace

TEST_CASE("hook registry: sorted, deduplicated, ignores empty ids", "[handshake_hashes]") {
  clear_active_hooks_for_test();
  note_active_hook("reseed");
  note_active_hook("makeseed");
  note_active_hook("reseed");
  note_active_hook("");
  CHECK(active_hook_ids() == std::vector<std::string>{"makeseed", "reseed"});
  clear_active_hooks_for_test();
  CHECK(active_hook_ids().empty());
}

TEST_CASE("hook digest depends on the ids, the build and the version", "[handshake_hashes]") {
  const TempDir d;
  const auto base = compute(inputs_for(d));
  auto in = inputs_for(d);
  in.hook_ids.emplace_back("lua_bridge");
  CHECK(compute(in).hook_set != base.hook_set);
  in = inputs_for(d);
  in.game_build = 40445;
  CHECK(compute(in).hook_set != base.hook_set);
  in = inputs_for(d);
  in.mf3_version = 0x101;
  CHECK(compute(in).hook_set != base.hook_set);
  in = inputs_for(d);
  std::ranges::reverse(in.hook_ids);  // the order of registration does not matter
  CHECK(compute(in).hook_set == base.hook_set);
  // The mod digest does not depend on the hooks.
  in = inputs_for(d);
  in.hook_ids.emplace_back("x");
  CHECK(compute(in).mod_set == base.mod_set);
}

TEST_CASE("duplicate hook ids are refused", "[handshake_hashes]") {
  const TempDir d;
  auto in = inputs_for(d);
  in.hook_ids = {"a", "a"};
  std::string error;
  CHECK_FALSE(compute_handshake_hashes(in, kSha, kHasher, error).has_value());
  CHECK_FALSE(error.empty());
}

TEST_CASE("mod digest: same files agree, a changed file or an extra mod differs",
          "[handshake_hashes]") {
  const TempDir a;
  const TempDir b;
  user_mod(a, "m1", "print(1)");
  user_mod(b, "m1", "print(1)");
  const auto ha = compute(inputs_for(a));
  CHECK(compute(inputs_for(b)).mod_set == ha.mod_set);
  CHECK(ha.mod_count == 1);
  CHECK(ha.mod_file_count == 2);  // mod.json + content/mod.script.lua

  b.write("user/mods/m1/content/mod.script.lua", "print(2)");
  CHECK(compute(inputs_for(b)).mod_set != ha.mod_set);

  b.write("user/mods/m1/content/mod.script.lua", "print(1)");
  user_mod(b, "m2", "x");
  CHECK(compute(inputs_for(b)).mod_set != ha.mod_set);
}

TEST_CASE("mod digest: Installed sorts by id, a List keeps the given order", "[handshake_hashes]") {
  const TempDir d;
  user_mod(d, "a", "1");
  user_mod(d, "b", "2");
  auto in = inputs_for(d);
  const auto installed = compute(in);
  in.mods = parse_mod_selection("a,b");
  const auto ab = compute(in);
  in.mods = parse_mod_selection("b, a");
  const auto ba = compute(in);
  CHECK(installed.mod_set == ab.mod_set);  // sorted by id = a, b
  CHECK(ab.mod_set != ba.mod_set);         // the load order is part of the digest
  in.mods = parse_mod_selection("none");
  CHECK(compute(in).mod_count == 0);
  CHECK(compute(in).mod_set != ab.mod_set);
}

TEST_CASE("mod digest: an id that is not installed, or installed twice, fails",
          "[handshake_hashes]") {
  const TempDir d;
  user_mod(d, "a", "1");
  auto in = inputs_for(d);
  in.mods = parse_mod_selection("a,missing");
  std::string error;
  CHECK_FALSE(compute_handshake_hashes(in, kSha, kHasher, error).has_value());
  CHECK(error.find("missing") != std::string::npos);

  // The same modId in a second folder.
  d.write("user/mods/copy_of_a/mod.json", R"({"modId":"a","revision":1})");
  in.mods = ModSelection{};
  error.clear();
  CHECK_FALSE(compute_handshake_hashes(in, kSha, kHasher, error).has_value());
  CHECK(error.find("more than once") != std::string::npos);
}

TEST_CASE("auto-activate DLC counts, a plain DLC does not", "[handshake_hashes]") {
  const TempDir d;
  const auto empty = compute(inputs_for(d));
  d.write("game/dlcs/pack/mod.json", R"({"modId":"pack","revision":1,"autoActivate":true})");
  d.write("game/dlcs/pack/content/a.lua", "1");
  const auto with_dlc = compute(inputs_for(d));
  CHECK(with_dlc.dlc_count == 1);
  CHECK(with_dlc.mod_set != empty.mod_set);
  d.write("game/dlcs/other/mod.json", R"({"modId":"other","revision":1})");
  CHECK(compute(inputs_for(d)).mod_set == with_dlc.mod_set);
}

TEST_CASE("save digest: streamed file hash, zero when no path is given", "[handshake_hashes]") {
  const TempDir d;
  auto in = inputs_for(d);
  const auto none = compute(in);
  CHECK_FALSE(none.save_verified);
  CHECK(none.save == Hash256{});

  std::string big(300'000, 'x');  // more than one read chunk
  d.write("a.sav", big);
  in.save_path = d.path() / "a.sav";
  const auto a = compute(in);
  CHECK(a.save_verified);
  CHECK(a.save == kSha.compute(std::span<const std::uint8_t>(
                      reinterpret_cast<const std::uint8_t*>(big.data()), big.size())));

  big[123'456] = 'y';
  d.write("b.sav", big);
  in.save_path = d.path() / "b.sav";
  CHECK(compute(in).save != a.save);
}

TEST_CASE("save digest: an unreadable file fails (fail-closed)", "[handshake_hashes]") {
  const TempDir d;
  auto in = inputs_for(d);
  in.save_path = d.path() / "missing.sav";
  std::string error;
  CHECK_FALSE(compute_handshake_hashes(in, kSha, kHasher, error).has_value());
  CHECK(error.find("save") != std::string::npos);
}

TEST_CASE("async source: Pending, then Ready with the same digests", "[handshake_hashes]") {
  const TempDir d;
  user_mod(d, "m", "1");
  const auto expected = compute(inputs_for(d));
  AsyncHandshakeHashes source(inputs_for(d), kSha, kHasher);
  HashPoll poll;
  for (int i = 0; i < 2000 && poll.state == HashPollState::Pending; ++i) {
    poll = source.poll();
    if (poll.state == HashPollState::Pending)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(poll.state == HashPollState::Ready);
  CHECK(poll.hashes.hook_set == expected.hook_set);
  CHECK(poll.hashes.mod_set == expected.mod_set);
}

TEST_CASE("async source: a failure is reported, not swallowed", "[handshake_hashes]") {
  const TempDir d;
  auto in = inputs_for(d);
  in.save_path = d.path() / "missing.sav";
  AsyncHandshakeHashes source(std::move(in), kSha, kHasher);
  HashPoll poll;
  for (int i = 0; i < 2000 && poll.state == HashPollState::Pending; ++i) {
    poll = source.poll();
    if (poll.state == HashPollState::Pending)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(poll.state == HashPollState::Failed);
  CHECK_FALSE(poll.error.empty());
}

TEST_CASE("parse_mod_selection", "[handshake_hashes]") {
  CHECK(parse_mod_selection("").kind == ModSelection::Kind::Installed);
  CHECK(parse_mod_selection("installed").kind == ModSelection::Kind::Installed);
  const auto none = parse_mod_selection("none");
  CHECK(none.kind == ModSelection::Kind::List);
  CHECK(none.ids.empty());
  const auto list = parse_mod_selection(" a , ,b_1 ,c.d");
  CHECK(list.kind == ModSelection::Kind::List);
  CHECK(list.ids == std::vector<std::string>{"a", "b_1", "c.d"});
}

TEST_CASE("short_hex", "[handshake_hashes]") {
  Hash256 h{};
  h[0] = 0xAB;
  h[1] = 0x01;
  CHECK(short_hex(h, 2) == "ab01");
}
