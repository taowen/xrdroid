// SPDX-License-Identifier: GPL-3.0-or-later
#include "service_manager.h"

namespace venture::private_app {
bool ServiceManager::reserve_start() {
  std::lock_guard lock(mutex_);
  if (closing_) return false;
  ++pending_;
  return true;
}

bool ServiceManager::begin_close() {
  std::lock_guard lock(mutex_);
  if (closing_) return false;
  closing_ = true;
  return true;
}

bool ServiceManager::closing() const {
  std::lock_guard lock(mutex_);
  return closing_;
}

int ServiceManager::pending() const {
  std::lock_guard lock(mutex_);
  return pending_;
}

bool ServiceManager::complete() {
  std::lock_guard lock(mutex_);
  return --pending_ == 0 && closing_;
}

ServiceManager::Id ServiceManager::begin_bind(Id existing) {
  std::lock_guard lock(mutex_);
  if (closing_) return 0;
  const auto id = existing ? existing : ++next_;
  auto& binding = bindings_[id];
  if (binding.released) return 0;
  ++binding.inflight;
  ++pending_;
  return id;
}

bool ServiceManager::active(Id id) const {
  std::lock_guard lock(mutex_);
  auto it = bindings_.find(id);
  return !closing_ && it != bindings_.end() && !it->second.released;
}

ServiceManager::Completion ServiceManager::finish_bind(Id id, bool returned) {
  std::lock_guard lock(mutex_);
  auto it = bindings_.find(id);
  if (it == bindings_.end()) return Completion::forget;
  auto& b = it->second;
  // A false bind result can still leave a dispatcher registered with Android.
  b.registered |= returned;
  if (--b.inflight || (b.registered && !b.released && !closing_)) return Completion::retain;
  auto result = b.registered ? Completion::detach : Completion::forget;
  bindings_.erase(it);
  return result;
}

bool ServiceManager::release(Id id, bool count_request) {
  std::lock_guard lock(mutex_);
  auto it = bindings_.find(id);
  if (it == bindings_.end()) return false;
  it->second.released = true;
  // The final outstanding bind owns the unbind. Subsequent binds from the
  // same client already use a new dispatcher and cannot be detached here.
  if (it->second.inflight) return false;
  bool detach = it->second.registered;
  bindings_.erase(it);
  if (detach && count_request) ++pending_;
  return detach;
}

void ServiceManager::collected(Id id) {
  std::lock_guard lock(mutex_);
  auto it = bindings_.find(id);
  if (it != bindings_.end() && !it->second.inflight) bindings_.erase(it);
}
}
