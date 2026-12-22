// SPDX-License-Identifier: GPL-3.0-or-later
#include "session_manager.h"
#include "slot_limits.h"
#include <algorithm>
#include <random>

namespace venture::private_app {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Session, pkg, entry, implementation, application,
                                               category, image, id, root, primary, workers, factory,
                                               profile)

static void validate_workers(const Session& session) {
  if (session.workers.size() > limits::workers)
    throw std::runtime_error("Private process capacity exceeded: " + std::to_string(session.workers.size())
                             + " > " + std::to_string(limits::workers));
}

static fs::path selection(const fs::path& files) { return files / "xr-session.json"; }

static std::string session_id() {
  std::random_device random;
  std::string id;
  for (int i = 0; i < 4; ++i) {
    auto word = random();
    for (int j = 0; j < 8; ++j, word >>= 4) id += "0123456789abcdef"[word & 15];
  }
  return id;
}

// Each worker has independent pools of equal size for the two stop policies.
// Largest peak first is sufficient because capacities are non-increasing.
static void plan_workers(Session& s, const ServiceDemand& demand) {
  static_assert(std::ranges::is_sorted(limits::worker_services, std::greater{}));
  for (const auto& [name, counts] : demand) s.workers.push_back(name);
  std::erase(s.workers, s.primary);
  auto peak = [&](const std::string& name) {
    auto it = demand.find(name);
    return it == demand.end() ? 0 : std::ranges::max(it->second);
  };
  std::ranges::sort(s.workers, [&](const auto& a, const auto& b) {
    return peak(a) == peak(b) ? a < b : peak(a) > peak(b);
  });
  s.workers.erase(std::unique(s.workers.begin(), s.workers.end()), s.workers.end());
  validate_workers(s);
  auto check = [&](const std::string& name, int capacity) {
    if (peak(name) > capacity)
      throw std::runtime_error("Private service capacity exceeded for " + name + ": " +
                               std::to_string(peak(name)) + " > " + std::to_string(capacity));
  };
  check(s.primary, limits::services);
  for (size_t i = 0; i < s.workers.size(); ++i) check(s.workers[i], limits::worker_services[i]);
}

Session publish_session(const fs::path& files, Session s, bool panel, int mode, const ServiceDemand& demand) {
  if (!paths::safe_package(s.pkg) || s.entry.empty() || s.implementation.empty() ||
      s.category.empty() || s.image.empty() || mode < 0 || mode > 4)
    throw std::runtime_error("Invalid private launch");
  s.id = session_id();
  if (s.root.empty()) {
    s.root = panel ? "com.xrdroid.venture.XrPanelActivity" : "com.xrdroid.venture.XrGameActivity";
    if (mode) s.root += std::to_string(mode);
  }
  if (s.primary.empty()) s.primary = s.pkg;
  if (s.profile.empty()) s.profile = "default";
  plan_workers(s, demand);
  paths::atomic_write(selection(files), Json(s).dump());
  return s;
}

Session read_session(const fs::path& files) {
  auto s = paths::read_json(selection(files)).get<Session>();
  validate_workers(s);
  return s;
}

int Session::process_index(const std::string& name) const {
  validate_workers(*this);
  if (name.empty() || name == primary) return -1;
  auto found = std::ranges::find(workers, name);
  if (found == workers.end()) throw std::runtime_error("Unknown private process: " + name);
  return static_cast<int>(found - workers.begin());
}
}
