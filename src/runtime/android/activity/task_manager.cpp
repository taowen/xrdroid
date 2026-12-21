// SPDX-License-Identifier: GPL-3.0-or-later
#include "task_manager.h"
#include <algorithm>

namespace venture::private_app {
namespace {
fs::path ledger(const fs::path& files) { return files / "xr-tasks.json"; }
}

std::vector<int> TaskManager::read(const fs::path& files, const std::string& session) {
  auto path = ledger(files);
  if (!fs::exists(path)) return {};
  auto saved = paths::read_json(path);
  if (saved.at("session") != session) return {};
  return saved.at("tasks").get<std::vector<int>>();
}

void TaskManager::attach(const fs::path& files, const std::string& session) {
  files_ = files;
  session_ = session;
  tasks_ = read(files, session);
}

// Framework callbacks cannot be rolled back. Keep the latest complete snapshot
// dirty until its atomic replacement succeeds, even for duplicate callbacks.
void TaskManager::flush() {
  if (!dirty_) return;
  paths::atomic_write(ledger(files_), Json{{"session", session_}, {"tasks", tasks_}}.dump());
  dirty_ = false;
}

void TaskManager::created(int instance, int task) {
  instances_.try_emplace(instance, Record{task});
  if (task >= 0 && !exiting_ && std::ranges::find(tasks_, task) == tasks_.end()) {
    tasks_.push_back(task);
    dirty_ = true;
  }
  flush();
}

void TaskManager::resumed(int instance) {
  auto it = instances_.find(instance);
  if (it != instances_.end() && !exiting_ && !it->second.resumed) {
    it->second.resumed = true;
    auto task = std::ranges::find(tasks_, it->second.task);
    if (task != tasks_.end() && task != tasks_.begin()) {
      std::rotate(tasks_.begin(), task, task + 1);
      dirty_ = true;
    }
  }
  flush();
}

void TaskManager::paused(int instance) {
  auto it = instances_.find(instance);
  if (it != instances_.end()) it->second.resumed = false;
  flush();
}

bool TaskManager::destroyed(int instance, bool changing, bool finishing) {
  auto it = instances_.find(instance);
  if (it != instances_.end()) {
    int task = it->second.task;
    instances_.erase(it);
    // Keep task ownership across recreation and system-initiated destruction.
    if (finishing && !changing && std::ranges::none_of(instances_, [task](const auto& pair) {
          return pair.second.task == task;
        }) && std::erase(tasks_, task)) dirty_ = true;
  }
  flush();
  return instances_.empty() && (exiting_ || !changing);
}

bool TaskManager::begin_exit() {
  if (exiting_) return false;
  exiting_ = true;
  return true;
}
}
