// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/paths.h"
#include <unordered_map>

namespace venture::private_app {
// Owned exclusively by the coordinator. Keep assignments after destruction:
// Android may recreate an Activity or restart a sticky Service without extras.
class SlotAllocator {
 public:
  SlotAllocator(const fs::path& files, std::string session);
  std::string activity(const std::string& name, int mode, int capacity);
  std::string service(const std::string& name, bool stop, int worker, int capacity);
  std::string assigned(const std::string& name) const;
  std::string target(const std::string& slot) const;

 private:
  std::string assign(const std::string& name, const std::string& prefix, int capacity);
  fs::path file_;
  std::string session_;
  std::unordered_map<std::string, std::string> by_name_, by_slot_;
  std::unordered_map<std::string, int> next_;
};
}
