// SPDX-License-Identifier: GPL-3.0-or-later
// Lightweight logger and inline frame stats for the PICO Space Pro OpenXR layer.
#pragma once

#include <openxr/openxr.h>

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/stat.h>
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>

namespace venture::quest_layer {

namespace pico_log {

inline std::mutex& mutex() {
  static std::mutex m;
  return m;
}

inline std::ofstream& stream() {
  static std::ofstream s;
  return s;
}

inline void write(std::string_view line) {
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "VentureQuestLayer", "%.*s",
                      static_cast<int>(line.size()), line.data());
#endif
  std::lock_guard lock(mutex());
  auto& out = stream();
  if (!out.is_open()) return;
  out << line << '\n';
  out.flush();
}

inline std::filesystem::path resolve_log_path() {
  if (const char* env = std::getenv("VENTURE_QUEST_LAYER_LOG"); env && *env)
    return env;
  if (const char* obb = std::getenv("VENTURE_GAME_OBB_DIR"); obb && *obb)
    return std::filesystem::path(obb) / "venture" / "questlayer.log";
  return {};
}

inline std::filesystem::path start(const XrInstanceCreateInfo& info) {
  const auto path = resolve_log_path();
  std::filesystem::path folder;
  if (!path.empty()) {
    folder = path.parent_path();
    std::lock_guard lock(mutex());
    auto& out = stream();
    if (!out.is_open()) {
      std::error_code ec;
      if (!folder.empty()) std::filesystem::create_directories(folder, ec);
      if (std::filesystem::exists(path, ec)) {
        const auto prev = folder / "questlayer.prev.log";
        std::filesystem::rename(path, prev, ec);
      }
      out.open(path, std::ios::out | std::ios::trunc);
#ifdef __ANDROID__
      // Keep the log readable by adb shell (xr_input.py / xr_probe_test.py)
      // even when the game process runs with a restrictive umask.
      ::chmod(path.c_str(), 0664);
#endif
    }
  }
  const auto& app = info.applicationInfo;
  std::string line = "instance: ";
  line += app.applicationName;
  line += " " + std::to_string(app.applicationVersion) + ", engine ";
  line += app.engineName;
  line += " " + std::to_string(app.engineVersion) + ", OpenXR " +
          std::to_string(XR_VERSION_MAJOR(app.apiVersion)) + "." +
          std::to_string(XR_VERSION_MINOR(app.apiVersion)) + "." +
          std::to_string(XR_VERSION_PATCH(app.apiVersion));
  write(line);
  return folder;
}

inline std::string result_name(XrResult r) {
  switch (r) {
    case XR_SUCCESS: return "XR_SUCCESS";
    case XR_EVENT_UNAVAILABLE: return "XR_EVENT_UNAVAILABLE";
    case XR_ERROR_VALIDATION_FAILURE: return "XR_ERROR_VALIDATION_FAILURE";
    case XR_ERROR_RUNTIME_FAILURE: return "XR_ERROR_RUNTIME_FAILURE";
    case XR_ERROR_HANDLE_INVALID: return "XR_ERROR_HANDLE_INVALID";
    case XR_ERROR_TIME_INVALID: return "XR_ERROR_TIME_INVALID";
    case XR_ERROR_FUNCTION_UNSUPPORTED: return "XR_ERROR_FUNCTION_UNSUPPORTED";
    case XR_ERROR_EXTENSION_NOT_PRESENT: return "XR_ERROR_EXTENSION_NOT_PRESENT";
    case XR_ERROR_FEATURE_UNSUPPORTED: return "XR_ERROR_FEATURE_UNSUPPORTED";
    case XR_ERROR_PATH_UNSUPPORTED: return "XR_ERROR_PATH_UNSUPPORTED";
    case XR_ERROR_PATH_INVALID: return "XR_ERROR_PATH_INVALID";
    case XR_ERROR_SIZE_INSUFFICIENT: return "XR_ERROR_SIZE_INSUFFICIENT";
    case XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB:
      return "XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB";
    default: return "XrResult(" + std::to_string(static_cast<int>(r)) + ")";
  }
}

}  // namespace pico_log

// Keep alias compatible with reused hands.cpp / hand_actions.cpp helpers.
#define PICO_LOG_ONCE(text)                                           \
  do {                                                                \
    static std::atomic_flag pico_logged_;                             \
    if (!pico_logged_.test_and_set(std::memory_order_relaxed))        \
      ::venture::quest_layer::pico_log::write(text);                  \
  } while (0)
#define VENTURE_QUEST_RECORD_ONCE(text) PICO_LOG_ONCE(text)

// Lock-free, thread-free per-session frame timing summary.
struct FrameStats {
  std::atomic<std::int64_t> last_period_ns{0};
  std::atomic<std::uint64_t> frames{0};
  std::atomic<std::uint64_t> dropped{0};
  std::atomic<std::int64_t> first_end_ns{0};
  std::atomic<std::int64_t> last_end_ns{0};

  static std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  void waited(XrDuration period) {
    if (period > 0) last_period_ns.store(period, std::memory_order_relaxed);
  }

  void ended() {
    const std::int64_t t = now_ns();
    std::int64_t expected = 0;
    first_end_ns.compare_exchange_strong(expected, t, std::memory_order_relaxed);
    const std::int64_t prev = last_end_ns.exchange(t, std::memory_order_relaxed);
    const std::int64_t period = last_period_ns.load(std::memory_order_relaxed);
    if (prev > 0 && period > 0) {
      const auto periods = std::llround(static_cast<double>(t - prev) / static_cast<double>(period));
      if (periods > 1) dropped.fetch_add(static_cast<std::uint64_t>(periods - 1), std::memory_order_relaxed);
    }
    frames.fetch_add(1, std::memory_order_relaxed);
  }

  void finish(std::uint32_t session_id) const {
    const std::uint64_t count = frames.load(std::memory_order_relaxed);
    if (!count) return;
    const std::int64_t start = first_end_ns.load(std::memory_order_relaxed);
    const std::int64_t end = last_end_ns.load(std::memory_order_relaxed);
    const double seconds = end > start ? static_cast<double>(end - start) / 1e9 : 0.0;
    const double fps = seconds > 0.0 ? static_cast<double>(count > 1 ? count - 1 : count) / seconds : 0.0;
    const std::int64_t period = last_period_ns.load(std::memory_order_relaxed);
    char buf[224];
    if (period > 0) {
      std::snprintf(buf, sizeof(buf),
                    "frame timing, session %u ended: %llu frames in %.1f s, %.1f fps average; %llu dropped (display %.1f Hz)",
                    session_id, static_cast<unsigned long long>(count), seconds, fps,
                    static_cast<unsigned long long>(dropped.load(std::memory_order_relaxed)),
                    1e9 / static_cast<double>(period));
    } else {
      std::snprintf(buf, sizeof(buf),
                    "frame timing, session %u ended: %llu frames in %.1f s, %.1f fps average",
                    session_id, static_cast<unsigned long long>(count), seconds, fps);
    }
    pico_log::write(buf);
  }
};

}  // namespace venture::quest_layer
