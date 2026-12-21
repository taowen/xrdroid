// SPDX-License-Identifier: GPL-3.0-or-later
#include "provider_registry.h"
#include <algorithm>
#include <sstream>

namespace venture::private_app {
ProviderRegistry::ProviderRegistry(const Session& session, int current, const std::string& host,
                                   std::vector<Declaration> providers)
    : providers_(std::move(providers)) {
  const auto prefix = session.pkg + ".";
  std::vector<std::pair<std::string, int>> aliases;
  for (int i = 0; i < static_cast<int>(providers_.size()); ++i) {
    const auto& provider = providers_[i];
    if (provider.authorities.empty()) continue;
    authorities_.try_emplace(provider.authorities, i);
    std::istringstream input(provider.authorities);
    for (std::string name; std::getline(input, name, ';');) {
      if (name.empty()) continue;
      authorities_.try_emplace(name, i);
      if (name.starts_with(prefix)) aliases.emplace_back(host + name.substr(session.pkg.size()), i);
    }
    if (provider.enabled && (provider.multiprocess || session.process_index(provider.process) == current))
      startup_.push_back(i);
  }
  // Explicit declarations, including disabled ones, always reserve their names.
  for (const auto& [alias, index] : aliases)
    if (authorities_.try_emplace(alias, index).second) providers_[index].authorities += ";" + alias;

  // Some attachInfo implementations query their full semicolon-separated value.
  for (int i = 0; i < static_cast<int>(providers_.size()); ++i)
    if (providers_[i].authorities.find(';') != std::string::npos) authorities_.try_emplace(providers_[i].authorities, i);
  std::stable_sort(startup_.begin(), startup_.end(), [&](int a, int b) {
    return providers_[a].priority > providers_[b].priority;
  });
}

int ProviderRegistry::find(const std::string& authority, bool include_disabled) const {
  auto it = authorities_.find(authority);
  if (it == authorities_.end() || (!include_disabled && !providers_[it->second].enabled)) return -1;
  return it->second;
}
}
