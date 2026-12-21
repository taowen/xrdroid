// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace venture::private_app {
// Ordinals reference this process's PackageInfo arrays from the pinned image.
// Activity aliases keep their declared names, even with a shared implementation.
class ComponentRegistry {
 public:
  struct Record { int ordinal; bool enabled; };
  using Index = std::unordered_map<std::string, Record>;
  void publish(int kind, Index index);
  int find(int kind, const std::string& name, bool include_disabled) const;

 private:
  mutable std::mutex mutex_;
  std::array<std::optional<Index>, 4> components_;
};
}
