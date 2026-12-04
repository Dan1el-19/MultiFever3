#pragma once

// Builds a tiny synthetic PE32+ image in "mapped" layout (file offset == RVA),
// just enough for symbol_resolver: headers, imports, .pdata and a code section.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace mf3::test {

constexpr std::uint32_t kText = 0x1000;
constexpr std::uint32_t kTextSize = 0x2000;
constexpr std::uint32_t kRdata = kText + kTextSize;
constexpr std::uint32_t kRdataSize = 0x2000;
constexpr std::uint32_t kPdata = kRdata + kRdataSize;
constexpr std::uint32_t kImageSize = kPdata + 0x1000;
// IAT slot of the single imported function.
constexpr std::uint32_t kIatSlot = kRdata + 0x100;

class PeBuilder {
 public:
  explicit PeBuilder(std::string_view imported = "_time64") : bytes_(kImageSize) {
    put16(0, 0x5A4D);  // MZ
    put32(0x3C, kPe);
    put32(kPe, 0x00004550);  // PE\0\0
    put16(kPe + 4, 0x8664);  // machine
    put16(kPe + 6, 3);       // sections
    put16(kPe + 20, 0xF0);   // optional header size
    put16(kOpt, 0x20B);      // PE32+
    put32(kOpt + 56, kImageSize);
    put32(kOpt + 108, 16);          // data directories
    put32(kOpt + 112 + 8, kRdata);  // import directory
    put32(kOpt + 112 + 8 + 4, 40);
    section(0, ".text", kText, kTextSize, 0x60000020);
    section(1, ".rdata", kRdata, kRdataSize, 0x40000040);
    section(2, ".pdata", kPdata, 0x1000, 0x40000040);

    put32(kRdata + 0, kRdata + 0x80);    // OriginalFirstThunk
    put32(kRdata + 12, kRdata + 0x200);  // DLL name
    put32(kRdata + 16, kIatSlot);        // FirstThunk
    put64(kRdata + 0x80, kRdata + 0x240);
    put64(kIatSlot, kRdata + 0x240);
    text(kRdata + 0x200, "api-ms-win-crt-time-l1-1-0.dll");
    text(kRdata + 0x240 + 2, imported);
  }

  // Imports one more function by name and returns the RVA of its IAT slot. The
  // constructor's function is the first import; up to 12 imports fit.
  std::uint32_t import(std::string_view name) {
    if (imports_ >= kMaxImports) throw std::length_error("too many imports for the builder");
    const std::uint32_t index = imports_++;
    const std::uint32_t hint_name = kRdata + 0x240 + 0x20 * index;
    put64(kRdata + 0x80 + 8 * index, hint_name);
    put64(kIatSlot + 8 * index, hint_name);
    text(hint_name + 2, name);
    return kIatSlot + 8 * index;
  }

  // Registers a function in .pdata with plain (unchained) unwind info.
  void function(std::uint32_t begin, std::uint32_t end) {
    const std::uint32_t unwind = next_unwind_;
    next_unwind_ += 0x10;
    put8(unwind, 0x01);
    pdata(begin, end, unwind);
  }

  // Registers a chunk whose unwind info chains to the function [begin, end).
  void chunk(std::uint32_t chunk_begin, std::uint32_t chunk_end, std::uint32_t begin,
             std::uint32_t end) {
    const std::uint32_t unwind = next_unwind_;
    next_unwind_ += 0x10;
    put8(unwind, 0x01 | (0x4 << 3));  // UNW_FLAG_CHAININFO, no unwind codes
    put32(unwind + 4, begin);
    put32(unwind + 8, end);
    put32(unwind + 12, 0);
    pdata(chunk_begin, chunk_end, unwind);
  }

  void call(std::uint32_t at, std::uint32_t target) {  // E8 rel32
    put8(at, 0xE8);
    put32(at + 1, target - (at + 5));
  }
  void call_import(std::uint32_t at, std::uint32_t slot = kIatSlot) {  // FF 15
    put8(at, 0xFF);
    put8(at + 1, 0x15);
    put32(at + 2, slot - (at + 6));
  }
  void jmp_import(std::uint32_t at, std::uint32_t slot = kIatSlot) {  // FF 25
    put8(at, 0xFF);
    put8(at + 1, 0x25);
    put32(at + 2, slot - (at + 6));
  }
  void lea(std::uint32_t at, std::uint32_t target) {  // 48 8D 05 rel32
    put8(at, 0x48);
    put8(at + 1, 0x8D);
    put8(at + 2, 0x05);
    put32(at + 3, target - (at + 7));
  }

  void jmp(std::uint32_t at, std::uint32_t target) {  // E9 rel32
    put8(at, 0xE9);
    put32(at + 1, target - (at + 5));
  }
  // The bytes of `s`; the terminating zero is already there in a fresh image.
  void text(std::uint32_t at, std::string_view s) {
    for (const char c : s) put8(at++, static_cast<unsigned char>(c));
  }

  void put8(std::uint32_t at, std::uint32_t v) { bytes_.at(at) = static_cast<std::byte>(v); }
  void put16(std::uint32_t at, std::uint32_t v) { le(at, v, 2); }
  void put32(std::uint32_t at, std::uint32_t v) { le(at, v, 4); }
  void put64(std::uint32_t at, std::uint64_t v) { le(at, v, 8); }

  [[nodiscard]] std::vector<std::byte>& bytes() { return bytes_; }

 private:
  static constexpr std::uint32_t kMaxImports = 12;
  static constexpr std::uint32_t kPe = 0x80;
  static constexpr std::uint32_t kOpt = kPe + 24;

  void le(std::uint32_t at, std::uint64_t v, int n) {
    for (int i = 0; i < n; ++i) put8(at + i, static_cast<std::uint32_t>((v >> (8 * i)) & 0xFF));
  }
  void section(int index, std::string_view name, std::uint32_t rva, std::uint32_t size,
               std::uint32_t flags) {
    const std::uint32_t at = kOpt + 0xF0 + 40 * static_cast<std::uint32_t>(index);
    text(at, name);
    put32(at + 8, size);
    put32(at + 12, rva);
    put32(at + 16, size);
    put32(at + 20, rva);
    put32(at + 36, flags);
  }
  void pdata(std::uint32_t begin, std::uint32_t end, std::uint32_t unwind) {
    put32(kPdata + pdata_size_, begin);
    put32(kPdata + pdata_size_ + 4, end);
    put32(kPdata + pdata_size_ + 8, unwind);
    pdata_size_ += 12;
    put32(kOpt + 112 + 8 * 3, kPdata);
    put32(kOpt + 112 + 8 * 3 + 4, pdata_size_);
  }

  std::vector<std::byte> bytes_;
  std::uint32_t imports_ = 1;
  std::uint32_t pdata_size_ = 0;
  std::uint32_t next_unwind_ = kRdata + 0x400;
};

}  // namespace mf3::test
