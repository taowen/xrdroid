// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

// Directory layout of a private guest package, ported from the Sanbuff 1.6
// application rebind stage (libnative 0x17e238).
//
// The original prepares the virtual package tree before loading target code:
// the private data root gets cache/files/code_cache/no_backup plus a temporary
// process directory holding a ".cmdline" package marker, and the external
// data root gets its cache/files directories.  XRDroid maps the same roles
// onto its own private roots:
//   data_root            <hostData>/app_xrdroid/<package>        (0x356ff8)
//   device_root          <hostDeviceData>/app_xrdroid/<package>
//   external_files_root  <hostExternalFiles>/xrdroid/<package>   (0x357440)
//   external_cache_root  <hostExternalCache>/xrdroid/<package>
//   obb_root             <files>/xrdroid/<package>/obb
namespace venture::xr_guest_dirs {

struct Layout {
  std::string package;
  std::string data_root;
  std::string device_root;
  std::string external_files_root;
  std::string external_cache_root;
  std::string obb_root;
};

// Create the package directory tree with the original modes (0700 for the
// internal roots and subdirectories, 0755 for the external roots).  Throws
// std::runtime_error when any required directory cannot be created.
void prepare(const Layout& layout);

}  // namespace venture::xr_guest_dirs

namespace desk {

struct GuestTarget {
  venture::xr_guest_dirs::Layout layout;
  std::string apk, library, application, host_package, host_data, profile;
};

bool configure_guest_target(const GuestTarget& target);
bool engine_configure_target(const GuestTarget& target);

}  // namespace desk
