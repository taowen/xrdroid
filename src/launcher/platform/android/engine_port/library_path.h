// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <string_view>

namespace desk {
enum class ImageRole { worker, renderer };
// Native directory setup only. Never call into Java while holding the writer lock.
bool prepare_runtime_image(ImageRole role, std::string_view directory,
                           const std::function<bool()>& prepare);
}  // namespace desk
