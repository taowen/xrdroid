// SPDX-License-Identifier: GPL-3.0-or-later
#include "task_manager.h"

namespace venture::private_app {

std::vector<int> TaskManager::read(const fs::path& files, const std::string& session) {
  auto path = files / "xr-tasks.json";
  if (!fs::exists(path)) return {};
  auto saved = paths::read_json(path);
  if (saved.at("session") != session) return {};
  return saved.at("tasks").get<std::vector<int>>();
}

}  // namespace venture::private_app
