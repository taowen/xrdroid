// SPDX-License-Identifier: GPL-3.0-or-later
#include "slot_allocator.h"

namespace venture::private_app {
SlotAllocator::SlotAllocator(const fs::path& files, std::string session)
    : file_(files / "xr-slots.json"), session_(std::move(session)) {
  if (!fs::exists(file_)) return;
  auto saved = paths::read_json(file_);
  if (saved.at("session") != session_) return;
  saved.at("slots").get_to(by_slot_);
  for (const auto& [slot, name] : by_slot_)
    if (!by_name_.emplace(name, slot).second) throw std::runtime_error("Duplicate private component");
}

std::string SlotAllocator::assigned(const std::string& name) const {
  auto it = by_name_.find(name);
  return it == by_name_.end() ? "" : it->second;
}

std::string SlotAllocator::target(const std::string& slot) const {
  auto it = by_slot_.find(slot);
  return it == by_slot_.end() ? "" : it->second;
}

std::string SlotAllocator::activity(const std::string& name, int mode, int capacity) {
  return assign(name, "com.xrdroid.venture.XrChildActivity" + std::to_string(mode) + "_", capacity);
}

std::string SlotAllocator::service(const std::string& name, bool stop, int worker, int capacity) {
  std::string prefix = "com.xrdroid.venture.XrService";
  prefix += stop ? "Task" : "App";
  if (worker >= 0) prefix += "W" + std::to_string(worker) + "_";
  return assign(name, prefix, capacity);
}

std::string SlotAllocator::assign(const std::string& name, const std::string& prefix, int capacity) {
  if (auto existing = assigned(name); !existing.empty()) {
    auto suffix = std::string_view(existing).substr(std::min(existing.size(), prefix.size()));
    if (!existing.starts_with(prefix) || suffix.empty() || suffix.find_first_not_of("0123456789") != suffix.npos ||
        std::stoi(std::string(suffix)) >= capacity)
      throw std::runtime_error("Invalid private slot for " + name);
    return existing;
  }
  auto& next = next_[prefix];
  while (next < capacity && by_slot_.contains(prefix + std::to_string(next))) ++next;
  if (next >= capacity) return {};
  auto slot = prefix + std::to_string(next);
  by_slot_.emplace(slot, name);
  try {
    by_name_.emplace(name, slot);
    paths::atomic_write(file_, Json{{"session", session_}, {"slots", by_slot_}}.dump());
  } catch (...) {
    by_slot_.erase(slot);
    by_name_.erase(name);
    throw;
  }
  ++next;
  return slot;
}
}
