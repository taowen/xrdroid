// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>

namespace venture::private_app::limits {
// Also consumed by tools/android/build_apk.py to generate the Android manifest.
// Preserve existing slots when expanding the process pool. Android counts
// services for both stopWithTask policies against a single manifest limit.
inline constexpr std::array worker_services{24,20,16,16,12,12,12,12,6,6,6,6,6,6,6,6,2,2,2,2,2,2,2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
inline constexpr int workers = static_cast<int>(worker_services.size());
inline constexpr int services = 256;
inline constexpr int standard = 128;
inline constexpr int singleTop = 64;
inline constexpr int singleTask = 32;
inline constexpr int singleInstance = 8;
inline constexpr int singleInstancePerTask = 8;

inline constexpr std::array activities{standard, singleTop, singleTask, singleInstance, singleInstancePerTask};
}
