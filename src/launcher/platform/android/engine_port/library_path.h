// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

namespace desk {
enum class PathUpdate { skipped, appended, already_present, failed };
PathUpdate append_library_path(std::string_view directory) noexcept;
}  // namespace desk
