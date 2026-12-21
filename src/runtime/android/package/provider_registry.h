// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../core/session_manager.h"
#include <unordered_map>

namespace venture::private_app {
// Immutable, process-local routing table derived from the pinned archive.
// Only the Framework adapter owns live ContentProvider instances and binders.
class ProviderRegistry {
 public:
  struct Declaration {
    std::string authorities, process;
    int priority;
    bool enabled, multiprocess;
  };

  ProviderRegistry(const Session& session, int current, const std::string& host,
                   std::vector<Declaration> providers);
  int find(const std::string& authority, bool include_disabled) const;
  const std::string& names(int index) const { return providers_.at(index).authorities; }
  const std::vector<int>& startup() const { return startup_; }

 private:
  std::vector<Declaration> providers_;
  std::unordered_map<std::string, int> authorities_;
  std::vector<int> startup_;
};
}
