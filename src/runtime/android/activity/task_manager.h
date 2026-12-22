// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/paths.h"
#include <vector>

namespace venture::private_app {
// Reads the task ownership ledger recorded for one private session.
class TaskManager {
 public:
  static std::vector<int> read(const fs::path& files, const std::string& session);
};
}  // namespace venture::private_app
