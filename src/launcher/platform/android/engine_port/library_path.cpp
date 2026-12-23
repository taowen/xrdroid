// SPDX-License-Identifier: GPL-3.0-or-later
#include "library_path.h"
#include "xr_art.h"

#include <android/log.h>
#include <cerrno>
#include <cstdlib>
#include <mutex>
#include <string>

namespace desk {

// 0x7eab4 updates the path before preparing directories. Keep engine
// writers serialized through rollback, including exceptions from prepare.
bool prepare_runtime_image(ImageRole role, std::string_view directory,
                           const std::function<bool()>& prepare) {
  if (directory.empty() || directory.find(':') != directory.npos) return false;
  // The shared 0x7eab4 path requires a selected image. Observe ART here,
  // before LD_LIBRARY_PATH and directory setup, never on a bare NC1 query.
  venture::xr_art::report_capabilities(role == ImageRole::renderer ? "renderer" : "worker");
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  constexpr auto key = "LD_LIBRARY_PATH";
  const char* old = std::getenv(key);
  const bool existed = old != nullptr;
  const std::string previous(old ? old : "");
  std::string_view remaining(previous);
  while (!remaining.empty()) {
    const auto end = remaining.find(':');
    if (remaining.substr(0, end) == directory) return prepare();
    if (end == remaining.npos) break;
    remaining.remove_prefix(end + 1);
  }
  std::string next(previous);
  if (!next.empty()) next += ':';
  next.append(directory);
  if (setenv(key, next.c_str(), 1) != 0) return false;
  auto restore = [&] {
    const int rc = existed ? setenv(key, previous.c_str(), 1) : unsetenv(key);
    if (rc != 0)
      __android_log_print(ANDROID_LOG_ERROR, "XrGame", "Library path rollback failed errno=%d", errno);
  };
  try {
    if (prepare()) return true;
  } catch (...) {
    restore();
    throw;
  }
  restore();
  return false;
}

}  // namespace desk
