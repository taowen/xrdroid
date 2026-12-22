// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>

namespace venture::private_app::limits {
// Service-process capacity limits used by the session planner. Preserve
// existing slots when expanding the process pool.
inline constexpr std::array worker_services{24,20,16,16,12,12,12,12,6,6,6,6,6,6,6,6,2,2,2,2,2,2,2,2,2,2,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};
inline constexpr int workers = static_cast<int>(worker_services.size());
inline constexpr int services = 256;
}  // namespace venture::private_app::limits
