// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/paths.h"
#include <unordered_map>
#include <vector>

namespace venture::private_app {
// Activity objects stay on Android's main thread. Persist only task ownership
// and foreground order, never instance handles or Android objects.
class TaskManager {
 public:
  void attach(const fs::path& files, const std::string& session);
  static std::vector<int> read(const fs::path& files, const std::string& session);
  void created(int instance, int task);
  bool destroyed(int instance, bool changing, bool finishing);
  void resumed(int instance);
  void paused(int instance);
  void flush();
  bool begin_exit();
  bool exiting() const { return exiting_; }
  int live() const { return static_cast<int>(instances_.size()); }

 private:
  struct Record { int task; bool resumed = false; };
  bool dirty_ = false;
  fs::path files_;
  std::string session_;
  std::vector<int> tasks_;
  std::unordered_map<int, Record> instances_;
  bool exiting_ = false;
};
}
