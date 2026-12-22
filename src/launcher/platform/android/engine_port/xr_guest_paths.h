// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

namespace venture::xr_guest_paths {

// One guest -> host path prefix mapping.  Entries are ordered most specific
// first; matching requires a path boundary after `from`.
struct Mapping {
  std::string from;
  std::string to;
};

// Build the XRDroid guest path table shared by the Java guest layout and the
// native seccomp SIGSYS path rewriter.  External files/cache roots stay
// separate so both Java Context directories and native syscalls observe the
// same host directories without duplicating path components.
inline std::vector<Mapping> build_mappings(const std::string& package,
                                           const std::string& data,
                                           const std::string& device_data,
                                           const std::string& external_files,
                                           const std::string& external_cache,
                                           const std::string& obb) {
  std::vector<Mapping> out;
  auto add = [&](std::string from, const std::string& to) {
    if (from.empty() || to.empty()) return;
    out.push_back(Mapping{std::move(from), to});
  };
  if (package.empty() || data.empty()) return out;
  add("/data/data/" + package, data);
  add("/data/user/0/" + package, data);
  if (!device_data.empty())
    add("/data/user_de/0/" + package, device_data);
  if (!external_files.empty()) {
    for (const char* base : {"/storage/emulated/0/Android/data/",
                             "/sdcard/Android/data/"}) {
      const std::string root = std::string(base) + package;
      add(root + "/files", external_files);
      if (!external_cache.empty())
        add(root + "/cache", external_cache);
      add(root, external_files);
    }
  } else if (!external_cache.empty()) {
    for (const char* base : {"/storage/emulated/0/Android/data/",
                             "/sdcard/Android/data/"})
      add(std::string(base) + package + "/cache", external_cache);
  }
  if (!obb.empty()) {
    add("/storage/emulated/0/Android/obb/" + package, obb);
    add("/sdcard/Android/obb/" + package, obb);
  }
  return out;
}

}  // namespace venture::xr_guest_paths
