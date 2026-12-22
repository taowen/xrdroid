// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/paths.h"
#include <vector>
#include <map>
#include <array>

namespace venture::private_app {
struct Session {
  std::string pkg, entry, implementation, application, category, image, id, root;
  std::string primary;
  std::vector<std::string> workers;
  // Target manifest's android:appComponentFactory (optional).
  std::string factory;
  // Virtual device configuration id (xr-config.json deviceProfileId).  Kept
  // in the immutable session so every component/worker of the launch sees the
  // same profile as the launcher and the root Activity slot key.
  std::string profile;
  int process_index(const std::string& name) const;
};

// Only the library publishes selections. Each guest takes one immutable snapshot.
using ServiceDemand = std::map<std::string, std::array<int, 2>>;
Session publish_session(const fs::path& files, Session session, bool panel, int mode,
                        const ServiceDemand& demand = {});
Session read_session(const fs::path& files);
}
