#include "mf3/bridge/deferred_add.hpp"

#include <cstring>
#include <utility>

namespace mf3::bridge {
namespace {

std::uint64_t load_u64(const std::byte* bytes) noexcept {
  std::uint64_t value = 0;
  std::memcpy(&value, bytes, sizeof value);
  return value;
}

void store_u64(std::byte* bytes, std::uint64_t value) noexcept {
  std::memcpy(bytes, &value, sizeof value);
}

// MSVC control block of a shared_ptr / weak_ptr: vtable, then the use count (+8).
constexpr std::uint64_t kUsesOffset = 8;

// True when the weak_ptr {pointer, control block} certainly still has an owner. An empty
// weak_ptr has no owner to wait for; that is not "expired" (nothing to guard the callback).
bool progress_alive(const std::byte* weak, ReadFn read) noexcept {
  const std::uint64_t control = load_u64(weak + 8);
  if (control == 0) return true;
  std::int32_t uses = 0;
  return read(control + kUsesOffset, &uses, sizeof uses) && uses > 0;
}

}  // namespace

mf3::core::Result<std::uint64_t> DeferredStore::take(const AddCall& call) noexcept {
  using mf3::core::Errc;
  try {
    {
      const std::lock_guard lock(mutex_);
      if (entries_.size() >= kMaxPending) {
        ++stats_.take_failed;
        return mf3::core::fail(Errc::TooLarge);
      }
    }
    if (call.command == 0 || call.callback == 0) {
      const std::lock_guard lock(mutex_);
      ++stats_.take_failed;
      return mf3::core::fail(Errc::BadValue);
    }
    auto entry = std::make_unique<Entry>();
    entry->list = call.list;
    bool ok = read_(call.command, entry->command.data(), entry->command.size()) &&
              read_(call.callback, entry->function.data(), entry->function.size());
    if (ok && call.progress != 0) {
      ok = read_(call.progress, entry->progress.data(), entry->progress.size());
    }
    if (!ok) {
      const std::lock_guard lock(mutex_);
      ++stats_.take_failed;
      return mf3::core::fail(Errc::BadValue);
    }

    // A functor in the buffer of the std::function: its implementation pointer points
    // into the function object itself, so it must point into our copy.
    std::byte* implementation = entry->function.data() + kFunctionBufferSize;
    const std::uint64_t impl = load_u64(implementation);
    if (impl >= call.callback && impl < call.callback + kFunctionBufferSize) {
      store_u64(implementation,
                reinterpret_cast<std::uint64_t>(entry->function.data()) + (impl - call.callback));
    }

    // Empty the sources, command first: if that fails nothing has been moved.
    const std::array<std::byte, kFunctionSize> no_function{};
    const std::array<std::byte, kWeakPtrSize> no_weak{};
    const std::array<std::byte, kCommandSize> no_command{};
    bool emptied = write_(call.command, no_command.data(), no_command.size());
    if (!emptied) {
      const std::lock_guard lock(mutex_);
      ++stats_.take_failed;
      return mf3::core::fail(Errc::BadValue);
    }
    emptied = write_(call.callback, no_function.data(), no_function.size());
    if (emptied && call.progress != 0) {
      emptied = write_(call.progress, no_weak.data(), no_weak.size());
    }
    const std::lock_guard lock(mutex_);
    if (!emptied) {
      // The Command is already moved and the rest is half moved: neither side may use
      // it again. Our copy is only bytes, freeing it destroys nothing of the game's: what
      // it points to is leaked on purpose rather than risk a double free.
      ++stats_.leaked;
      ++stats_.take_failed;
      return mf3::core::fail(Errc::BadValue);
    }
    const std::uint64_t token = next_token_++;
    entries_.emplace(token, std::move(entry));
    ++stats_.taken;
    return token;
  } catch (...) {
    return mf3::core::fail(Errc::BadValue);
  }
}

std::unique_ptr<DeferredStore::Entry> DeferredStore::extract(std::uint64_t token) noexcept {
  const std::lock_guard lock(mutex_);
  const auto it = entries_.find(token);
  if (it == entries_.end()) return nullptr;
  auto entry = std::move(it->second);
  entries_.erase(it);
  return entry;
}

void DeferredStore::run(Entry& entry, bool failed) noexcept {
  bool callback_dropped = false;
  if (!progress_alive(entry.progress.data(), read_)) {
    // Nobody waits for the result any more: an empty std::function is a no-op for Add.
    entry.function.fill(std::byte{0});
    callback_dropped = true;
  }
  std::uint64_t result = 0;
  original_.call(reinterpret_cast<void*>(entry.list),  // NOLINT(performance-no-int-to-ptr)
                 &result, entry.command.data(), entry.function.data(), entry.progress.data());
  const std::lock_guard lock(mutex_);
  ++stats_.released;
  if (failed) ++stats_.released_failed;
  if (callback_dropped) ++stats_.released_no_callback;
}

bool DeferredStore::release(std::uint64_t token) noexcept {
  auto entry = extract(token);
  if (!entry) return false;
  run(*entry, false);
  return true;  // the storage is freed; what Add took over is the game's now
}

bool DeferredStore::release_failed(std::uint64_t token) noexcept {
  auto entry = extract(token);
  if (!entry) return false;
  // Spoil the first revision: {entity, 12 bytes of revision} in the heap buffer of the
  // revisions vector, which we own now.
  const std::uint64_t begin = load_u64(entry->command.data() + kCommandRevisionsOffset);
  const std::uint64_t end = load_u64(entry->command.data() + kCommandRevisionsOffset + 8);
  std::array<std::byte, kRevisionBytes - 4> revision{};
  const bool has_revision = begin != 0 && end >= begin && end - begin >= kRevisionBytes;
  if (has_revision && read_(begin + 4, revision.data(), revision.size())) {
    for (std::byte& b : revision) b ^= std::byte{0xFF};
    if (write_(begin + 4, revision.data(), revision.size())) {
      run(*entry, true);
      return true;
    }
  }
  const std::lock_guard lock(mutex_);
  ++stats_.discarded;  // what the copy points to is leaked on purpose, see discard
  ++stats_.leaked;
  return false;
}

bool DeferredStore::discard(std::uint64_t token) noexcept {
  auto entry = extract(token);
  if (!entry) return false;
  const std::lock_guard lock(mutex_);
  ++stats_.discarded;  // the game's objects the copy points to live on, never destroyed here
  ++stats_.leaked;
  return true;
}

std::size_t DeferredStore::release_all() noexcept {
  std::size_t count = 0;
  for (;;) {
    std::uint64_t token = 0;
    {
      const std::lock_guard lock(mutex_);
      if (entries_.empty()) break;
      token = entries_.begin()->first;
    }
    if (release(token)) ++count;
  }
  return count;
}

std::size_t DeferredStore::discard_all() noexcept {
  const std::lock_guard lock(mutex_);
  const std::size_t count = entries_.size();
  entries_.clear();
  stats_.discarded += count;  // the unloaded world's objects stay leaked intentionally
  stats_.leaked += count;
  return count;
}

std::size_t DeferredStore::pending() const noexcept {
  const std::lock_guard lock(mutex_);
  return entries_.size();
}

DeferredStats DeferredStore::stats() const noexcept {
  const std::lock_guard lock(mutex_);
  return stats_;
}

}  // namespace mf3::bridge
