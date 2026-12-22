// SPDX-License-Identifier: GPL-3.0-or-later
#include "dispatcher.h"
#include "slot_limits.h"

namespace venture::private_app {
RuntimeDispatcher& runtime() {
  static RuntimeDispatcher instance;
  return instance;
}

void RuntimeDispatcher::attach(const fs::path& files, const Session& selected, int worker) {
  std::lock_guard lock(mutex_);
  if (session_) {
    // Framework hooks can re-enter class-loader creation for the same host
    // process (for example when loading guest resources).  Reusing the same
    // immutable session and role is a no-op; any other session/role is still
    // rejected so one process can never host two private sessions.
    if (session_->id == selected.id && worker_ == worker &&
        session_->pkg == selected.pkg)
      return;
    throw std::runtime_error("Process already attached to a different private session");
  }
  if (worker < -1 || worker >= limits::workers || selected.workers.size() > limits::workers)
    throw std::runtime_error("Invalid private worker plan");
  if (worker < 0) {
    slots_.emplace(files, selected.id);
    tasks.attach(files, selected.id);
  } else if (static_cast<size_t>(worker) >= selected.workers.size())
    throw std::runtime_error("Expired private worker");
  worker_ = worker;
  session_ = selected;
}

const ProviderRegistry& RuntimeDispatcher::register_providers(
    const std::string& host, std::vector<ProviderRegistry::Declaration> declarations) {
  std::lock_guard lock(mutex_);
  if (providers_) throw std::logic_error("Provider registry already published");
  return providers_.emplace(session_.value(), worker_, host, std::move(declarations));
}

int RuntimeDispatcher::process_index(const std::string& name) const {
  if (!session_) throw std::runtime_error("Missing private session");
  return session_->process_index(name);
}

bool RuntimeDispatcher::request_exit(const std::string& session) {
  std::lock_guard lock(mutex_);
  if (!session_ || session_->id != session || !services.begin_close()) return false;
  deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  return true;
}

RuntimeDispatcher::Action RuntimeDispatcher::poll() {
  std::lock_guard lock(mutex_);
  // Binder closes admission first. The main thread must issue finish requests
  // before draining services, even if an idle callback was already queued.
  if (!tasks.exiting()) return tasks.live() || deadline_ ? Action::idle : Action::check_task;
  if (tasks.live() && deadline_ && std::chrono::steady_clock::now() < *deadline_)
    return Action::wait_activity;
  if (!disconnected_) {
    disconnected_ = true;
    return Action::disconnect;
  }
  return Action::stop_services;
}

RuntimeDispatcher::Action RuntimeDispatcher::task_checked(bool exists) const {
  return exists ? Action::idle : Action::check_services;
}

// Positive results are Handler delays. Only explicit shutdown has a deadline.
int RuntimeDispatcher::components_checked(bool busy) const {
  std::lock_guard lock(mutex_);
  // Re-poll until disconnect has been dispatched, even when the deadline
  // expires between poll() and the Framework reporting component state.
  if (deadline_ && !disconnected_)
    return std::chrono::steady_clock::now() < *deadline_ ? 250 : 1;
  if (!busy && !services.pending() && !tasks.live()) return 0;
  if (!deadline_) return 2000;
  return std::chrono::steady_clock::now() < *deadline_ ? 250 : -1;
}
}
