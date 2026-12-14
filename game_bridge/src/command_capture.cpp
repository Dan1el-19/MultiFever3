#include "mf3/bridge/command_capture.hpp"

#include <algorithm>
#include <cstring>

namespace mf3::bridge {
namespace {

constexpr std::size_t kMaxTypeName = 512;
constexpr std::uint64_t kMaxSaneVector = 1U << 20U;
// std::function (MSVC): the pointer to the implementation is its last slot.
constexpr std::uint64_t kFunctionImplOffset = 0x38;

std::uint64_t load_u64(std::span<const std::byte> bytes, std::size_t at) noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value |= std::to_integer<std::uint64_t>(bytes[at + i]) << (8 * i);
  }
  return value;
}

std::uint32_t load_u32(std::span<const std::byte> bytes, std::size_t at) noexcept {
  return static_cast<std::uint32_t>(load_u64(bytes, at) & 0xFFFFFFFFU);
}

std::uint64_t read_u64(std::uint64_t address, ReadFn read) noexcept {
  std::uint64_t value = 0;
  return read(address, &value, sizeof value) ? value : 0;
}

void append_hex_number(std::string& out, std::uint64_t value) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::array<char, 16> text{};
  std::size_t size = 0;
  do {
    text[size++] = kDigits[value & 0xFU];
    value >>= 4U;
  } while (value != 0);
  out += "0x";
  while (size != 0) out += text[--size];
}

void append_hex_bytes(std::string& out, std::span<const std::byte> bytes) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  for (const std::byte b : bytes) {
    const auto value = std::to_integer<unsigned>(b);
    out += kDigits[value >> 4U];
    out += kDigits[value & 0xFU];
  }
}

// Remembers the objects behind the pointers of `bytes` that carry a vtable.
void find_indirect(CommandSample& sample, std::span<const std::byte> bytes, bool in_data,
                   std::uint64_t image_base, std::uint64_t image_size, ReadFn read) noexcept {
  const auto in_image = [&](std::uint64_t v) { return v - image_base < image_size; };
  for (std::size_t at = 0; at + 8 <= bytes.size(); at += 8) {
    if (sample.indirect_count == kMaxIndirect) return;
    const std::uint64_t pointer = load_u64(bytes, at);
    // Heap pointers are aligned and in the user half of the address space.
    if (pointer < 0x10000 || (pointer & 7U) != 0 || (pointer >> 47U) != 0 || in_image(pointer)) {
      continue;
    }
    const std::uint64_t first = read_u64(pointer, read);
    if (!in_image(first)) continue;
    sample.indirect[sample.indirect_count++] = {
        .offset = static_cast<std::uint32_t>(at), .in_data = in_data, .vtable = first};
  }
}

// Copies what the vectors of the command data hold, within the budget.
void copy_vectors(CommandSample& sample, std::uint64_t image_base, std::uint64_t image_size,
                  ReadFn read) noexcept {
  const auto data = std::span<const std::byte>(sample.data).first(kCommandTypeOffset);
  for (std::size_t at = 0; at + 24 <= data.size() && sample.vectors_count < kMaxVectors; at += 8) {
    const std::uint64_t begin = load_u64(data, at);
    const std::uint64_t end = load_u64(data, at + 8);
    const std::uint64_t capacity = load_u64(data, at + 16);
    if (begin < 0x10000 || (begin & 3U) != 0 || (capacity >> 47U) != 0 || end <= begin ||
        capacity < end || capacity - begin > kMaxSaneVector || begin - image_base < image_size) {
      continue;
    }
    VectorCopy copy{.offset = static_cast<std::uint32_t>(at),
                    .size = end - begin,
                    .at = static_cast<std::uint32_t>(sample.vector_pool_used)};
    const std::size_t wanted = std::min<std::uint64_t>(copy.size, kVectorBudget - copy.at);
    if (wanted != 0 && read(begin, sample.vector_pool.data() + copy.at, wanted)) {
      copy.copied = static_cast<std::uint32_t>(wanted);
      sample.vector_pool_used += wanted;
    }
    sample.vectors[sample.vectors_count++] = copy;
    at += 16;  // the loop adds the third pointer
  }
}

void append_direct(std::string& out, std::string_view where, std::span<const std::byte> bytes,
                   std::span<const std::byte> image, std::uint64_t image_base) {
  for (std::size_t at = 0; at + 8 <= bytes.size(); at += 8) {
    const auto name = rtti_type_name(image, image_base, load_u64(bytes, at));
    if (name.empty()) continue;
    out += "rtti ";
    out += where;
    out += '+';
    append_hex_number(out, at);
    out += ' ';
    out += name;
    out += '\n';
  }
}

}  // namespace

std::uint8_t read_command_type(std::uint64_t command, ReadFn read) noexcept {
  const std::uint64_t data = read_u64(command, read);
  std::uint8_t type = kUnknownType;
  if (data == 0 || !read(data + kCommandTypeOffset, &type, 1)) return kUnknownType;
  return type;
}

std::optional<GameSaveFlags> read_game_save_flags(std::uint64_t command, ReadFn read) noexcept {
  const std::uint64_t data = read_u64(command, read);
  std::uint8_t autosave = 0xFF;
  std::uint8_t mapsave = 0xFF;
  if (data == 0 || !read(data + kGameSaveIsAutosaveOffset, &autosave, 1) ||
      !read(data + kGameSaveIsMapsaveOffset, &mapsave, 1) || autosave > 1 || mapsave > 1) {
    return std::nullopt;
  }
  return GameSaveFlags{.autosave = autosave == 1, .mapsave = mapsave == 1};
}

std::optional<ScriptEventNames> read_script_event_names(std::uint64_t command, ReadFn read) {
  const std::uint64_t data = read_u64(command, read);
  if (data == 0) return std::nullopt;
  ScriptEventNames names;
  names.file = read_msvc_string(data + kScriptEventFileOffset, read, kScriptEventMaxText);
  names.id = read_msvc_string(data + kScriptEventIdOffset, read, kScriptEventMaxText);
  names.name = read_msvc_string(data + kScriptEventNameOffset, read, kScriptEventMaxText);
  return names;
}

bool is_local_script_event(std::string_view id) noexcept { return id == "Notifications"; }

void capture_command(CommandSample& sample, std::uint64_t image_base, std::uint64_t image_size,
                     ReadFn read) noexcept {
  const AddCall& call = sample.call;
  sample.command_read = read(call.command, sample.command.data(), sample.command.size());
  if (sample.command_read) {
    sample.data_address = load_u64(sample.command, 0);
    sample.data_read = sample.data_address != 0 &&
                       read(sample.data_address, sample.data.data(), sample.data.size());
    const std::uint64_t begin = load_u64(sample.command, 8);
    const std::uint64_t end = load_u64(sample.command, 16);
    if (begin != 0 && end >= begin && end - begin <= kMaxSaneVector) {
      sample.vector_count = (end - begin) / kVectorElementSize;
      const std::size_t bytes = std::min<std::uint64_t>(end - begin, sample.vector.size());
      if (bytes != 0 && read(begin, sample.vector.data(), bytes)) sample.vector_bytes = bytes;
    }
  }
  const std::uint64_t implementation = read_u64(call.callback + kFunctionImplOffset, read);
  if (implementation != 0) sample.callback_vtable = read_u64(implementation, read);
  sample.progress = {read_u64(call.progress, read), read_u64(call.progress + 8, read)};

  if (sample.command_read) {
    find_indirect(sample, sample.command, false, image_base, image_size, read);
  }
  if (sample.data_read) {
    find_indirect(sample, sample.data, true, image_base, image_size, read);
    copy_vectors(sample, image_base, image_size, read);
  }
}

std::string_view rtti_type_name(std::span<const std::byte> image, std::uint64_t image_base,
                                std::uint64_t vtable) noexcept {
  // vtable[-1] points to the RTTICompleteObjectLocator (x64: 24 bytes of
  // 32-bit fields: signature 1, offsets, type descriptor, hierarchy, self).
  const std::uint64_t at = vtable - image_base;
  if (at < 8 || at >= image.size() || image.size() - at < 8 || (at & 7U) != 0) return {};
  const std::uint64_t locator = load_u64(image, at - 8) - image_base;
  if (locator >= image.size() || image.size() - locator < 24) return {};
  if (load_u32(image, locator) != 1 || load_u32(image, locator + 20) != locator) return {};
  // TypeDescriptor: vtable pointer, spare pointer, then the decorated name.
  const std::uint64_t name = std::uint64_t{load_u32(image, locator + 12)} + 16;
  if (name >= image.size()) return {};
  const std::size_t limit = std::min<std::uint64_t>(image.size() - name, kMaxTypeName);
  const auto* text = reinterpret_cast<const char*>(image.data() + name);  // NOLINT: bytes as text
  // Names longer than the limit are cut.
  const auto* end = std::find(text, text + limit, '\0');
  const std::string_view found(text, static_cast<std::size_t>(end - text));
  return found.starts_with(".?A") ? found : std::string_view{};
}

std::string format_sample(const CommandSample& sample, std::span<const std::byte> image,
                          std::uint64_t image_base, std::uint32_t samples_per_key) {
  std::string out;
  out.reserve(2 * (kCommandDataSize + sample.vector_pool_used) + 4096);
  out += "add seq=" + std::to_string(sample.sequence);
  out += " tid=" + std::to_string(sample.thread);
  out += " caller=";
  if (sample.caller_rva == kOutsideImage) {
    out += "outside";
  } else {
    append_hex_number(out, sample.caller_rva);
  }
  out += " type=" + std::to_string(sample.type);
  out += " sample=" + std::to_string(sample.sample) + '/' + std::to_string(samples_per_key);
  out += " list=";
  append_hex_number(out, sample.call.list);
  out += " command=";
  append_hex_number(out, sample.call.command);
  out += " data=";
  append_hex_number(out, sample.data_address);
  out += '\n';

  if (sample.command_read) {
    out += "cmd ";
    append_hex_bytes(out, sample.command);
    out += '\n';
  } else {
    out += "cmd unreadable\n";
  }
  out += "vec count=" + std::to_string(sample.vector_count) + ' ';
  append_hex_bytes(out, std::span(sample.vector).first(sample.vector_bytes));
  out += "\ncallback vtable=";
  append_hex_number(out, sample.callback_vtable);
  out += ' ';
  out += rtti_type_name(image, image_base, sample.callback_vtable);
  out += "\nprogress ";
  append_hex_number(out, sample.progress[0]);
  out += ' ';
  append_hex_number(out, sample.progress[1]);
  out += '\n';

  if (sample.command_read) append_direct(out, "cmd", sample.command, image, image_base);
  if (sample.data_read) append_direct(out, "data", sample.data, image, image_base);
  for (const Indirect& item : std::span(sample.indirect).first(sample.indirect_count)) {
    out += item.in_data ? "rtti data+" : "rtti cmd+";
    append_hex_number(out, item.offset);
    out += " -> ";
    const auto name = rtti_type_name(image, image_base, item.vtable);
    if (name.empty()) {
      out += "rva ";
      append_hex_number(out, item.vtable - image_base);
    } else {
      out += name;
    }
    out += '\n';
  }

  for (const VectorCopy& copy : std::span(sample.vectors).first(sample.vectors_count)) {
    out += "vector data+";
    append_hex_number(out, copy.offset);
    out += " size=" + std::to_string(copy.size) + " copied=" + std::to_string(copy.copied) + ' ';
    append_hex_bytes(out, std::span(sample.vector_pool).subspan(copy.at, copy.copied));
    out += '\n';
  }

  if (sample.data_read) {
    out += "data ";
    append_hex_bytes(out, sample.data);
    out += '\n';
  } else {
    out += "data unreadable\n";
  }
  return out;
}

std::string read_msvc_string(std::uint64_t address, ReadFn read, std::size_t max_size) {
  std::array<std::byte, 32> header{};
  if (!read(address, header.data(), header.size())) return {};
  const std::uint64_t size = load_u64(header, 16);
  const std::uint64_t capacity = load_u64(header, 24);
  if (size > max_size || capacity < size) return {};
  std::string text(size, '\0');
  if (size == 0) return text;
  if (capacity < 16) {
    std::memcpy(text.data(), header.data(), size);
  } else if (!read(load_u64(header, 0), text.data(), size)) {
    return {};
  }
  return text;
}

std::uint64_t PairCounter::record(std::uint32_t first, std::uint32_t second) noexcept {
  ++total_;
  for (Entry& entry : std::span(entries_).first(used_)) {
    if (entry.first == first && entry.second == second) return ++entry.count;
  }
  if (used_ == kCapacity) return 0;
  entries_[used_++] = {.first = first, .second = second, .count = 1};
  return 1;
}

std::uint64_t CommandSampler::record(std::uint32_t caller, std::uint8_t type) noexcept {
  ++total_;
  for (Entry& entry : std::span(entries_).first(used_)) {
    if (entry.caller == caller && entry.type == type) return ++entry.count;
  }
  if (used_ == kCapacity) return 0;
  entries_[used_++] = {.caller = caller, .type = type, .count = 1};
  return 1;
}

}  // namespace mf3::bridge
