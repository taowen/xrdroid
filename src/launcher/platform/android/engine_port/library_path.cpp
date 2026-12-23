// SPDX-License-Identifier: GPL-3.0-or-later
#include "library_path.h"

#include <android/log.h>
#include <cerrno>
#include <cstdlib>
#include <mutex>
#include <string>

namespace desk {

// All engine writers use this lock. Preserve existing entries and compare
// entire components so that e.g. lib64 never suppresses a sibling lib.
PathUpdate append_library_path(std::string_view directory) noexcept {
  if (directory.empty()) return PathUpdate::skipped;
  if (directory.find(':') != directory.npos) return PathUpdate::failed;
  try {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    const char* old = std::getenv("LD_LIBRARY_PATH");
    std::string next(old ? old : "");
    std::string_view remaining(next);
    while (!remaining.empty()) {
      auto end = remaining.find(':');
      if (remaining.substr(0, end) == directory) return PathUpdate::already_present;
      if (end == remaining.npos) break;
      remaining.remove_prefix(end + 1);
    }
    if (!next.empty()) next += ':';
    next.append(directory);
    if (setenv("LD_LIBRARY_PATH", next.c_str(), 1) == 0) return PathUpdate::appended;
    __android_log_print(ANDROID_LOG_WARN, "XrGame", "Library path update failed errno=%d", errno);
  } catch (const std::exception& error) {
    __android_log_print(ANDROID_LOG_WARN, "XrGame", "Library path update failed: %s", error.what());
  }
  return PathUpdate::failed;
}

}  // namespace desk
