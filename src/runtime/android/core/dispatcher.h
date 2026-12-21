// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session_manager.h"
#include "../service/service_manager.h"
#include "../activity/slot_allocator.h"
#include "../activity/task_manager.h"
#include "../package/component_registry.h"
#include "../package/provider_registry.h"
#include <mutex>
#include <chrono>
#include <optional>

namespace venture::private_app {
class RuntimeDispatcher {
 public:
  ComponentRegistry components;
  ServiceManager services;
  void attach(const fs::path& files, const Session& selected, int worker);
  int process_index(const std::string& name) const;

  // A worker cannot acquire a local allocator, even on the same UID.
  template<class Request> auto coordinate(Request request) {
    std::lock_guard lock(mutex_);
    if (!slots_) throw std::runtime_error("Private coordinator required");
    return request(*slots_);
  }

  // Binder thread admission; subsequent shutdown transitions run on the main thread.
  bool request_exit(const std::string& session);
  enum class Action { idle, check_task, disconnect, check_services, stop_services, wait_activity };
  Action poll();
  Action task_checked(bool exists) const;
  int components_checked(bool busy) const;
  TaskManager tasks;
  const ProviderRegistry& register_providers(const std::string& host,
                                             std::vector<ProviderRegistry::Declaration> declarations);
  const ProviderRegistry& providers() const { return providers_.value(); }

 private:
  mutable std::mutex mutex_;
  bool disconnected_ = false;
  std::optional<SlotAllocator> slots_;
  std::optional<Session> session_;
  int worker_ = -1;
  std::optional<std::chrono::steady_clock::time_point> deadline_;
  std::optional<ProviderRegistry> providers_;
};
RuntimeDispatcher& runtime();
}
