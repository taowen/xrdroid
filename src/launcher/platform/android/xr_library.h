// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stop_token>
#include <string>
#include "common/android/manifest.h"
#include <string_view>
namespace venture::xr_library {
struct LaunchTarget {
  std::string name;  // Declared launcher, including an activity-alias.
  bool panel;
  std::string implementation;
  std::string matched_category;
};
LaunchTarget resolve_entry(const android::Manifest& manifest);
void open_library();
void import_game(std::string_view spec, std::string_view package, std::stop_token stop);
}
