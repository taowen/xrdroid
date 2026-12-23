// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <mutex>
#include <array>
#include <cstdint>
#include <utility>
#include "../binder_identity.h"

namespace desk::host {

// ARM64 1.6 0x1580c0 and 0x157bf8. Both nativeExc results consume
// one of eight pairs. A generation identifies a pending launch during
// exception rollback. It never participates in request lookup.
class ActivityOwners {
  static constexpr int kCapacity = 8;
  struct Entry {
    int owner = 0;
    int code = 0;
    uint64_t generation = 0;
    std::shared_ptr<AIBinder> released;
  };

 public:
  using RequestCodes = std::array<jint, kCapacity>;

  int snapshot(int slot, RequestCodes& codes) {
    std::lock_guard<std::mutex> lock(mutex_);
    int n = 0;
    for (int i = 0; i < count_; ++i)
      if (entries_[i].owner == slot) codes[n++] = entries_[i].code;
    return n;
  }

  // A restored caller predates all live launches in this process. Never
  // replace a newer code or evict a live owner to make room for it.
  void restore(int slot, const RequestCodes& codes, int count) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (int i = count - 1; i >= 0 && count_ < kCapacity; --i) {
      if (codes[i] < 0 || find(codes[i]) >= 0) continue;
      for (int j = count_; j > 0; --j) entries_[j] = entries_[j - 1];
      entries_[0] = Entry{slot, codes[i], ++sequence_, {}};
      ++count_;
    }
  }

  // ELF 0x158078 reads the selected owner adjacent to the request pairs.
  // A host registration without a guest slot cannot become the NC14 owner.
  void select(int slot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slot > 0) current_ = slot;
  }

  int current() {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_;
  }

  // A stopped instance may be destroyed without finishing its task record.
  // Keep only the token in pending requests, never the guest or its window.
  void detach(int slot, AIBinder* released) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_ == slot) current_ = -1;
    if (!released) return;
    std::shared_ptr<AIBinder> pin;
    for (int i = 0; i < count_; ++i) {
      auto& entry = entries_[i];
      if (entry.owner != slot) continue;
      if (!pin) {
        AIBinder_incStrong(released);
        pin.reset(released, ReleaseBinder{});
      }
      entry.owner = -1;
      entry.released = pin;
    }
  }

  void rebind(int slot, AIBinder* token) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (int i = 0; i < count_; ++i) {
      auto& entry = entries_[i];
      if (entry.released.get() != token) continue;
      entry.owner = slot;
      entry.released.reset();
    }
  }

  // Stack-owned by forward_launch until finish(). Only the eight live
  // pairs can select a callback recipient, never the rollback records.
  struct Change {
    Change() = default;
    Change(const Change&) = delete;
    Change& operator=(const Change&) = delete;

    uint64_t generation = 0;
    Entry displaced;
    Change* next = nullptr;
    bool evicted = false;
    bool consumed = false;
  };

  void begin(Change& change, int owner, int code) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry next{owner, code, ++sequence_, {}};
    int pos = find(code);
    change.generation = next.generation;
    if (pos >= 0) {
      change.displaced = entries_[pos];
      entries_[pos] = next;
    } else {
      if (count_ == kCapacity) {
        change.evicted = true;
        change.displaced = remove(0);
      }
      entries_[count_++] = next;
    }
    if (change.displaced.owner) {
      change.next = pending_;
      pending_ = &change;
    }
  }

  void finish(Change& change, bool failed, bool owner_live) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (change.displaced.owner) {
      auto** link = &pending_;
      while (*link && *link != &change) link = &(*link)->next;
      if (*link) *link = change.next;
    }
    if (!failed) {
      // A successful nested insertion permanently evicts the oldest
      // displaced pair. Shift the newer candidates to enclosing launches
      // so a later rejection restores the most recent eviction first.
      // Same-code replacements did not consume capacity.
      if (change.evicted) {
        for (auto* outer = change.next; outer; outer = outer->next) {
          if (!outer->evicted) continue;
          std::swap(change.displaced, outer->displaced);
          std::swap(change.consumed, outer->consumed);
        }
      }
      return;
    }
    for (int i = 0; i < count_; ++i) {
      if (entries_[i].generation != change.generation) continue;
      // Preserve a reentrant consumption, replacement or retirement.
      Entry old = (owner_live || change.displaced.released) && !change.consumed
          ? change.displaced : Entry{};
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
    if (pos < 0 || entries_[pos].released) return -1;
    // A nested launch can reuse a code while its previous entry is
    // temporarily evicted. Neither NC13 nor NC20 may revive that entry.
    for (auto* change = pending_; change; change = change->next)
      if (change->displaced.code == code) change->consumed = true;
    return remove(pos).owner;
  }

  void retire(int owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_ == owner) current_ = -1;
    // Slot reuse must never restore the previous token's displaced request.
    for (auto* change = pending_; change; change = change->next)
      if (change->displaced.owner == owner) change->consumed = true;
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
    entries_[--count_] = {};
    return old;
  }

  Change* pending_ = nullptr;
  int current_ = -1;
  Entry entries_[kCapacity]{};
  int count_ = 0;
  uint64_t sequence_ = 0;
  std::mutex mutex_;
};

inline ActivityOwners activity_owners;

}  // namespace desk::host
