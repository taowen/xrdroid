// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <mutex>
#include <array>
#include <vector>
#include <memory>
#include "../binder_identity.h"

namespace desk::host {

// ARM64 1.6 0x1580c0 and 0x157bf8. Both nativeExc results consume
// one of eight pairs. A journal index identifies a pending launch during
// exception rollback. It never participates in request lookup.
class ActivityOwners {
  static constexpr int kCapacity = 8;
  struct Entry {
    int owner = 0;
    int code = 0;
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
    for (int i = count - 1; i >= 0; --i)
      if (codes[i] >= 0) record({Op::restore, {slot, codes[i], {}}});
  }

  // ELF 0x158078 reads the selected owner adjacent to the request pairs.
  // 0x257fa0 stores the selected slot and, when a slot is selected,
  // 0x256cd4 marks that slot's state word (+0xc) as ready under its lock.
  void select(int slot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (slot <= 0) return;
    current_ = slot;
    if (slot <= kCapacity) state_[slot - 1] = 1;
  }

  // 0x256cd4: selected slot state word (0 = unset, 1 = ready).
  int selected_state(int slot) {
    std::lock_guard<std::mutex> lock(mutex_);
    return slot >= 1 && slot <= kCapacity ? state_[slot - 1] : 0;
  }

  int current() {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_;
  }

  // Preserve the token across recreation, never a guest Activity or window.
  void detach(int slot, AIBinder* released) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_ == slot) current_ = -1;
    if (released) record({Op::detach, {slot, 0, pin(released)}});
  }

  void rebind(int slot, AIBinder* token) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (token) record({Op::rebind, {slot, 0, pin(token)}});
  }

  // Only entries_ can receive NC13/NC20. Keep the order of changes while a
  // delegate is outstanding: an apparent insertion may become an in-place
  // update when an enclosing launch that evicted the code is rejected.
  using Change = std::size_t;

  Change begin(int owner, int code) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (pending_++ == 0) {
      for (int i = 0; i < count_; ++i) journal_.push_back({Op::put, entries_[i]});
    }
    const auto index = journal_.size();
    record({Op::put, {owner, code, {}}});
    return index;
  }

  void finish(Change index, bool failed) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (failed) {
      journal_[index].op = Op::skip;
      while (count_) entries_[--count_] = {};
      for (const auto& edit : journal_) apply(edit);
    }
    if (--pending_ == 0) journal_.clear();
  }

  int take(int code) {
    std::lock_guard<std::mutex> lock(mutex_);
    int pos = find(code);
    if (pos < 0 || entries_[pos].released) return -1;
    int owner = entries_[pos].owner;
    // A delivered callback is irreversible even if the delegate later throws.
    record({Op::consume, {owner, code, {}}});
    return owner;
  }

  void retire(int owner) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current_ == owner) current_ = -1;
    record({Op::retire, {owner, 0, {}}});
  }

 private:
  enum class Op { put, restore, consume, detach, rebind, retire, skip };
  struct Edit {
    Op op;
    Entry value;
  };

  static std::shared_ptr<AIBinder> pin(AIBinder* token) {
    AIBinder_incStrong(token);
    return {token, ReleaseBinder{}};
  }

  void record(const Edit& edit) {
    if (pending_) journal_.push_back(edit);
    apply(edit);
  }

  // Replay mutates only the eight pairs. Never call Java or redeliver a
  // result. Retirement and token changes stay ordered with slot reuse.
  void apply(const Edit& edit) {
    const auto& value = edit.value;
    switch (edit.op) {
      case Op::put:
        if (int pos = find(value.code); pos >= 0) {
          entries_[pos] = value;
        } else {
          if (count_ == kCapacity) remove(0);
          entries_[count_++] = value;
        }
        break;
      case Op::restore:
        if (count_ == kCapacity || find(value.code) >= 0) break;
        for (int i = count_; i > 0; --i) entries_[i] = entries_[i - 1];
        entries_[0] = value;
        ++count_;
        break;
      case Op::consume:
        if (int pos = find(value.code); pos >= 0) remove(pos);
        break;
      case Op::detach:
        for (int i = 0; i < count_; ++i) {
          if (entries_[i].owner != value.owner) continue;
          entries_[i].owner = -1;
          entries_[i].released = value.released;
        }
        break;
      case Op::rebind:
        for (int i = 0; i < count_; ++i) {
          if (entries_[i].released != value.released) continue;
          entries_[i].owner = value.owner;
          entries_[i].released.reset();
        }
        break;
      case Op::retire:
        for (int i = count_ - 1; i >= 0; --i)
          if (entries_[i].owner == value.owner) remove(i);
        break;
      case Op::skip:
        break;
    }
  }

  int find(int code) const {
    for (int i = 0; i < count_; ++i)
      if (entries_[i].code == code) return i;
    return -1;
  }

  void remove(int pos) {
    for (int i = pos + 1; i < count_; ++i) entries_[i - 1] = entries_[i];
    entries_[--count_] = {};
  }

  std::vector<Edit> journal_;
  std::size_t pending_ = 0;
  int current_ = -1;
  int state_[kCapacity]{};
  Entry entries_[kCapacity]{};
  int count_ = 0;
  std::mutex mutex_;
};

inline ActivityOwners activity_owners;

}  // namespace desk
