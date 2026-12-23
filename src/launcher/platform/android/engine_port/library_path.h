// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <string_view>

namespace desk {
// Native directory setup only. Never call into Java while holding the writer lock.
bool prepare_image_paths(std::string_view directory, const std::function<bool()>& prepare);
}  // namespace desk
