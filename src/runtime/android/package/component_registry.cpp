// SPDX-License-Identifier: GPL-3.0-or-later
#include "component_registry.h"
#include <stdexcept>

namespace venture::private_app {
void ComponentRegistry::publish(int kind, Index index) {
  std::lock_guard lock(mutex_);
  auto& current = components_.at(kind);
  if (current) throw std::logic_error("Component index already published");
  current.emplace(std::move(index));
}

int ComponentRegistry::find(int kind, const std::string& name, bool include_disabled) const {
  std::lock_guard lock(mutex_);
  const auto& index = components_.at(kind).value();
  auto it = index.find(name);
  if (it == index.end() || (!include_disabled && !it->second.enabled)) return -1;
  return it->second.ordinal;
}
}
