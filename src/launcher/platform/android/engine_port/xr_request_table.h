// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace venture::xr_component {

// Request ownership table ported from libnative 0x2580c0 / 0x18adb0 (the
// request-code table used by NC_STUB_ACTIVITY_RESULT and
// NC_STUB_PERMISSION_RESULT through nativeExc 0x17d0c0 cases 13 and 20).
//
// The original table keeps at most eight {activity slot, request code}
// records, updates the owner when the same request code is issued again and
// drops the oldest record when full.  XRDroid keys the owner by the Activity
// instance identity so a result is only accepted by the component that issued
// the request.
class RequestTable {
 public:
  static constexpr int kCapacity = 8;

  // Record or refresh the owner of request_code.
  void begin(int owner, int request_code);

  // Claim a result for request_code.  Returns true when no record exists
  // (the normal Android delivery is authoritative for requests issued outside
  // the wrapper) or when the recorded owner matches.  A mismatching owner is
  // consumed and rejected.  A repeated callback for the same owner and code
  // without a new begin() is also rejected, so one event is delivered once.
  bool consume(int owner, int request_code);

  int pending() const { return count_; }
  void clear() { count_ = 0; consumed_count_ = 0; }

 private:
  struct Record {
    int owner = 0;
    int request_code = 0;
  };
  void remember(int owner, int request_code);
  bool duplicated(int owner, int request_code) const;
  void forget(int request_code);

  Record records_[kCapacity] = {};
  int count_ = 0;
  Record consumed_[kCapacity] = {};
  int consumed_count_ = 0;
};

inline void RequestTable::forget(int request_code) {
  for (int i = 0; i < consumed_count_; ++i) {
    if (consumed_[i].request_code != request_code) continue;
    for (int j = i; j + 1 < consumed_count_; ++j)
      consumed_[j] = consumed_[j + 1];
    --consumed_count_;
    return;
  }
}

inline void RequestTable::remember(int owner, int request_code) {
  if (owner == 0) return;
  for (int i = 0; i < consumed_count_; ++i) {
    if (consumed_[i].owner == owner && consumed_[i].request_code == request_code)
      return;
  }
  if (consumed_count_ >= kCapacity) {
    for (int i = 1; i < consumed_count_; ++i)
      consumed_[i - 1] = consumed_[i];
    consumed_count_ = kCapacity - 1;
  }
  consumed_[consumed_count_++] = Record{owner, request_code};
}

inline bool RequestTable::duplicated(int owner, int request_code) const {
  for (int i = 0; i < consumed_count_; ++i)
    if (consumed_[i].owner == owner && consumed_[i].request_code == request_code)
      return true;
  return false;
}

inline void RequestTable::begin(int owner, int request_code) {
  if (owner == 0) return;
  forget(request_code);
  for (int i = 0; i < count_; ++i) {
    if (records_[i].request_code == request_code) {
      records_[i].owner = owner;
      return;
    }
  }
  if (count_ >= kCapacity) {
    for (int i = 1; i < count_; ++i)
      records_[i - 1] = records_[i];
    count_ = kCapacity - 1;
  }
  records_[count_++] = Record{owner, request_code};
}

inline bool RequestTable::consume(int owner, int request_code) {
  for (int i = 0; i < count_; ++i) {
    if (records_[i].request_code != request_code) continue;
    const int recorded = records_[i].owner;
    for (int j = i; j + 1 < count_; ++j)
      records_[j] = records_[j + 1];
    --count_;
    if (recorded != owner) return false;
    remember(owner, request_code);
    return true;
  }
  if (duplicated(owner, request_code)) return false;
  return true;
}

}  // namespace venture::xr_component
