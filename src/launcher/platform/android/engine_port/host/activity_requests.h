// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <mutex>
#include <cstdint>

namespace desk::host {

// ARM64 1.6 0x1580c0 and 0x157bf8. Both nativeExc results consume
// one of eight pairs. A generation identifies a pending launch during
// exception rollback. It never participates in request lookup.
class ActivityRequests {
  static constexpr int kCapacity = 8;
  struct Entry {
    int owner = 0;
    int code = 0;
    uint64_t generation = 0;
  };

 public:
  struct Change {
    uint64_t generation;
    Entry displaced;
  };

  Change begin(int owner, int code) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry next{owner, code, ++sequence_};
    int pos = find(code);
    if (pos >= 0) {
      Entry previous = entries_[pos];
      entries_[pos] = next;
      return {next.generation, previous};
    }
    Entry evicted;
    if (count_ == kCapacity) evicted = remove(0);
    entries_[count_++] = next;
    return {next.generation, evicted};
  }

  void rollback(Change change) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (int i = 0; i < count_; ++i) {
      if (entries_[i].generation != change.generation) continue;
      // Preserve a reentrant consumption, replacement or retirement.
      Entry old = change.displaced;
      if (old.owner && old.code == entries_[i].code) {
        entries_[i] = old;
      } else {
        remove(i);
        if (old.owner && find(old.code) < 0) {
          for (int n = count_; n > 0; --n) entries_[n] = entries_[n - 1];
          entries_[0] = old;
          ++count_;
        }
      }
      return;
    }
  }

  int take(int code) {
    std::lock_guard<std::mutex> lock(mutex_);
    int pos = find(code);
    return pos < 0 ? -1 : remove(pos).owner;
  }

  void retire(int owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (int i = count_ - 1; i >= 0; --i)
      if (entries_[i].owner == owner) remove(i);
  }

 private:
  int find(int code) const {
    for (int i = 0; i < count_; ++i)
      if (entries_[i].code == code) return i;
    return -1;
  }

  Entry remove(int pos) {
    Entry old = entries_[pos];
    for (int i = pos + 1; i < count_; ++i) entries_[i - 1] = entries_[i];
    --count_;
    return old;
  }

  Entry entries_[kCapacity]{};
  int count_ = 0;
  uint64_t sequence_ = 0;
  std::mutex mutex_;
};

inline ActivityRequests activity_requests;

}  // namespace desk::host
