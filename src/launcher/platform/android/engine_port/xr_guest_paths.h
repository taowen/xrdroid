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
// native seccomp SIGSYS path rewriter.  The guest only observes virtual
// device-shaped paths (Sanbuff 0x17e238 / 0x2ec4e8):
//   /data/data/<pkg>, /data/user/0/<pkg>, /data/user_de/0/<pkg>
//   /data/app/<pkg>-1/...            (code path, e.g. .../base.apk)
//   /storage/emulated/0/Android/data/<pkg>[/...]   (and /sdcard alias)
//   /storage/emulated/0/Android/obb/<pkg>[/...]    (and /sdcard alias)
// Every prefix maps to the host's real private storage directory.  The
// seccomp-bpf trap rewrites matching syscall path arguments, so Java and
// native file access both observe the virtual paths while bytes live in the
// host app's private tree.
inline std::vector<Mapping> build_mappings(const std::string& package,
                                           const std::string& data,
                                           const std::string& device_data,
                                           const std::string& external_root,
                                           const std::string& obb,
                                           const std::string& code_dir) {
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
  if (!external_root.empty()) {
    for (const char* base : {"/storage/emulated/0/Android/data/",
                             "/sdcard/Android/data/"})
      add(std::string(base) + package, external_root);
  }
  if (!obb.empty()) {
    add("/storage/emulated/0/Android/obb/" + package, obb);
    add("/sdcard/Android/obb/" + package, obb);
  }
  if (!code_dir.empty()) {
    add("/data/app/" + package + "-1", code_dir);
    add("/data/app/" + package, code_dir);
  }
  return out;
}

}  // namespace venture::xr_guest_paths
