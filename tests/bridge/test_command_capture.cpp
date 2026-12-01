#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/bridge/command_capture.hpp"

namespace {

using namespace mf3::bridge;

constexpr std::uint64_t kImageBase = 0x140000000;
constexpr std::uint64_t kHeapBase = 0x20000000;
constexpr std::uint64_t kLocator = 0x100;
constexpr std::uint64_t kVtableRva = 0x208;
constexpr std::uint64_t kTypeDescriptor = 0x300;
constexpr std::string_view kName = ".?AUExample@CmdData@@";

// Addresses from kHeapBase on are backed by this buffer, all others unreadable.
std::vector<std::byte> g_heap;

bool fake_read(std::uint64_t address, void* out, std::size_t size) noexcept {
  const std::uint64_t at = address - kHeapBase;
  if (address < kHeapBase || at > g_heap.size() || g_heap.size() - at < size) return false;
  std::memcpy(out, g_heap.data() + at, size);
  return true;
}

void put(std::vector<std::byte>& bytes, std::size_t at, std::uint64_t value, int width = 8) {
  for (int i = 0; i < width; ++i) {
    bytes.at(at + i) = static_cast<std::byte>((value >> (8 * i)) & 0xFF);
  }
}

// An image with one class that has RTTI and whose vtable is at kVtableRva.
std::vector<std::byte> image_with_rtti() {
  std::vector<std::byte> image(0x400);
  put(image, kVtableRva - 8, kImageBase + kLocator);
  put(image, kLocator, 1, 4);
  put(image, kLocator + 12, kTypeDescriptor, 4);
  put(image, kLocator + 20, kLocator, 4);
  std::memcpy(image.data() + kTypeDescriptor + 16, kName.data(), kName.size());
  return image;
}

// Command at +0, its data at +0x100, a vector at +0x1000, an object with a
// vtable at +0x1100, std::function at +0x1200, weak_ptr at +0x1300.
CommandSample sample_of_fake_command() {
  g_heap.assign(0x1400, std::byte{0});
  put(g_heap, 0x00, kHeapBase + 0x100);   // data
  put(g_heap, 0x08, kHeapBase + 0x1000);  // vector begin
  put(g_heap, 0x10, kHeapBase + 0x1020);  // vector end: two elements
  put(g_heap, 0x100 + kCommandTypeOffset, 12, 1);
  put(g_heap, 0x100 + 0x20, kImageBase + kVtableRva);  // direct vtable pointer
  put(g_heap, 0x100 + 0x28, kHeapBase + 0x1100);       // pointer to an object
  put(g_heap, 0x1000, 0x1122334455667788);
  put(g_heap, 0x1100, kImageBase + kVtableRva);
  put(g_heap, 0x1200 + 0x38, kHeapBase + 0x1100);
  put(g_heap, 0x1300, 0xAAAA);
  put(g_heap, 0x100 + 0x40, kHeapBase + 0x1000);  // a vector member of the data
  put(g_heap, 0x100 + 0x48, kHeapBase + 0x1010);
  put(g_heap, 0x100 + 0x50, kHeapBase + 0x1020);

  CommandSample sample;
  sample.call = {
      .command = kHeapBase, .callback = kHeapBase + 0x1200, .progress = kHeapBase + 0x1300};
  sample.caller_rva = 0x4d4f0f;
  sample.sample = 1;
  sample.type = read_command_type(kHeapBase, fake_read);
  capture_command(sample, kImageBase, 0x400, fake_read);
  return sample;
}

}  // namespace

TEST_CASE("RTTI names are read only from real vtables", "[command]") {
  const auto image = image_with_rtti();

  CHECK(rtti_type_name(image, kImageBase, kImageBase + kVtableRva) == kName);
  CHECK(rtti_type_name(image, kImageBase, kImageBase + kVtableRva + 8).empty());
  CHECK(rtti_type_name(image, kImageBase, kImageBase).empty());
  CHECK(rtti_type_name(image, kImageBase, 0).empty());
  CHECK(rtti_type_name(image, kImageBase, kImageBase + image.size()).empty());
}

TEST_CASE("a command is copied with its data, vector and RTTI", "[command]") {
  const auto image = image_with_rtti();
  const CommandSample sample = sample_of_fake_command();

  CHECK(sample.type == 12);
  CHECK(sample.command_read);
  CHECK(sample.data_read);
  CHECK(sample.vector_count == 2);
  CHECK(sample.vector_bytes == 32);
  CHECK(sample.callback_vtable == kImageBase + kVtableRva);
  CHECK(sample.progress[0] == 0xAAAA);
  REQUIRE(sample.vectors_count == 1);
  CHECK(sample.vectors[0].offset == 0x40);
  CHECK(sample.vectors[0].size == 16);
  CHECK(sample.vectors[0].copied == 16);
  REQUIRE(sample.indirect_count == 1);
  CHECK(sample.indirect[0].offset == 0x28);
  CHECK(sample.indirect[0].in_data);

  const std::string text = format_sample(sample, image, kImageBase, 3);
  CHECK(text.find("caller=0x4d4f0f type=12 sample=1/3") != std::string::npos);
  CHECK(text.find("vec count=2 8877665544332211") != std::string::npos);
  CHECK(text.find("rtti data+0x20 .?AUExample@CmdData@@") != std::string::npos);
  CHECK(text.find("rtti data+0x28 -> .?AUExample@CmdData@@") != std::string::npos);
  CHECK(text.find("vector data+0x40 size=16 copied=16 8877665544332211") != std::string::npos);
  CHECK(text.find("\ndata 0000") != std::string::npos);
}

TEST_CASE("vector contents are copied only up to the budget", "[command]") {
  g_heap.assign(0x10000, std::byte{0});
  put(g_heap, 0x00, kHeapBase + 0x100);  // data
  const auto vector = [](std::size_t at, std::uint64_t begin, std::uint64_t size) {
    put(g_heap, 0x100 + at, begin);
    put(g_heap, 0x100 + at + 8, begin + size);
    put(g_heap, 0x100 + at + 16, begin + size);
  };
  vector(0x00, kHeapBase + 0x2000, 0x3000);
  vector(0x18, kHeapBase + 0x6000, 0x3000);  // only the first 0x1000 fit
  vector(0x30, kHeapBase + 0x9000, 0x100);   // nothing left
  vector(0x48, 0x50000000, 0x100);           // unreadable
  vector(0x60, kImageBase + 0x100, 0x20);    // inside the module: not a heap vector

  CommandSample sample;
  sample.call = {.command = kHeapBase};
  capture_command(sample, kImageBase, 0x400, fake_read);

  REQUIRE(sample.vectors_count == 4);
  CHECK(sample.vectors[0].copied == 0x3000);
  CHECK(sample.vectors[1].copied == kVectorBudget - 0x3000);
  CHECK(sample.vectors[1].size == 0x3000);
  CHECK(sample.vectors[2].copied == 0);
  CHECK(sample.vectors[3].copied == 0);
  CHECK(sample.vector_pool_used == kVectorBudget);
}

TEST_CASE("unreadable memory yields a marked sample, not a fault", "[command]") {
  g_heap.clear();
  CommandSample sample;
  sample.call = {.command = 0x1234, .callback = 0, .progress = 0};
  sample.type = read_command_type(0x1234, fake_read);

  capture_command(sample, kImageBase, 0x400, fake_read);

  CHECK(sample.type == kUnknownType);
  CHECK_FALSE(sample.command_read);
  CHECK_FALSE(sample.data_read);
  const std::string text = format_sample(sample, {}, kImageBase, 3);
  CHECK(text.find("cmd unreadable") != std::string::npos);
  CHECK(text.find("data unreadable") != std::string::npos);
  CHECK(text.find("caller=outside") != std::string::npos);
}

TEST_CASE("MSVC strings are read inline and from the heap", "[command]") {
  g_heap.assign(0x400, std::byte{0});
  // "abc" inline at 0x00, a 20 byte string at 0x40 pointing to 0x100, a cut one.
  std::memcpy(g_heap.data(), "abc", 3);
  put(g_heap, 0x10, 3);
  put(g_heap, 0x18, 15);
  put(g_heap, 0x40, kHeapBase + 0x100);
  put(g_heap, 0x50, 20);
  put(g_heap, 0x58, 31);
  std::memcpy(g_heap.data() + 0x100, "twenty bytes of text", 20);
  put(g_heap, 0x80 + 0x10, 1000);
  put(g_heap, 0x80 + 0x18, 1000);

  CHECK(read_msvc_string(kHeapBase, fake_read) == "abc");
  CHECK(read_msvc_string(kHeapBase + 0x40, fake_read) == "twenty bytes of text");
  CHECK(read_msvc_string(kHeapBase + 0x80, fake_read).empty());
  CHECK(read_msvc_string(0x1234, fake_read).empty());
}

TEST_CASE("pairs are counted separately and the table is bounded", "[command]") {
  PairCounter counter;

  CHECK(counter.record(1, 2) == 1);
  CHECK(counter.record(1, 2) == 2);
  CHECK(counter.record(2, 1) == 1);
  CHECK(counter.entries().size() == 2);
  CHECK(counter.total() == 3);
  for (std::uint32_t i = 0; i < PairCounter::kCapacity; ++i)
    static_cast<void>(counter.record(i, 99));
  CHECK(counter.record(0xFFFFFFF0, 99) == 0);
  CHECK(counter.record(1, 2) == 3);
}

TEST_CASE("calls are counted per caller and command type", "[command]") {
  CommandSampler sampler;

  CHECK(sampler.record(1, 2) == 1);
  CHECK(sampler.record(1, 2) == 2);
  CHECK(sampler.record(1, 3) == 1);
  CHECK(sampler.record(4, 2) == 1);
  CHECK(sampler.total() == 4);
  CHECK(sampler.entries().size() == 3);
}

TEST_CASE("a full sampler keeps counting its known keys", "[command]") {
  CommandSampler sampler;
  for (std::uint32_t i = 0; i < CommandSampler::kCapacity; ++i) {
    REQUIRE(sampler.record(i, 0) == 1);
  }

  CHECK(sampler.record(0xFFFF0000, 0) == 0);
  CHECK(sampler.record(0, 0) == 2);
  CHECK(sampler.total() == CommandSampler::kCapacity + 2);
}
