// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/android/manifest.h"
#include "xr_library.h"
#include "common/platform/android/jni.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace {
venture::xr_library::LaunchTarget entry_point(JNIEnv* env, int fd, jobject resources) {
  struct stat st{};
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0)
    throw std::runtime_error("Invalid APK descriptor");
  const auto size = static_cast<size_t>(st.st_size);
  void* data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (data == MAP_FAILED) throw std::runtime_error("Cannot map APK");
  struct Mapping {
    void* data;
    size_t size;
    ~Mapping() { munmap(data, size); }
  } mapping{data, size};
  if (!resources) throw std::runtime_error("Missing APK resources");
  const auto type = env->GetObjectClass(resources);
  if (!type) throw std::runtime_error("Cannot inspect resources");
  const auto get_bool = env->GetMethodID(type, "getBoolean", "(I)Z");
  if (!get_bool) throw std::runtime_error("Resources.getBoolean unavailable");
  auto enabled = [&](std::uint32_t id) {
    const bool value = env->CallBooleanMethod(resources, get_bool, static_cast<jint>(id));
    if (auto error = venture::android::take_exception(env); !error.empty())
      throw std::runtime_error("Cannot resolve android:enabled: " + error);
    return value;
  };
  const auto manifest = venture::android::read_apk({static_cast<const uint8_t*>(data), size}, enabled);
  return venture::xr_library::resolve_entry(manifest);
}
}  // namespace

extern "C" JNIEXPORT jboolean JNICALL Java_com_xrdroid_venture_XrInspector_inspect(
    JNIEnv* env, jclass, jint fd, jobject resources, jobject result) {
  try {
    const auto entry = entry_point(env, fd, resources);
    if (!result) throw std::runtime_error("Missing inspection result");
    const auto type = env->GetObjectClass(result);
    if (!type) return JNI_FALSE;
    const auto put = env->GetMethodID(type, "putString", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!put) return JNI_FALSE;
    auto write = [&](const char* field, const std::string& text) {
      auto key = env->NewStringUTF(field);
      if (!key) return false;
      auto value = venture::android::java_string(env, text);
      if (!value) return false;
      env->CallVoidMethod(result, put, key, value);
      return !env->ExceptionCheck();
    };
    if (!write("component", entry.name) || !write("implementation", entry.implementation) ||
        !write("matchedCategory", entry.matched_category)) return JNI_FALSE;
    return entry.panel;
  } catch (const std::exception& e) {
    if (!env->ExceptionCheck()) {
      if (auto type = env->FindClass("java/io/IOException"))
        env->ThrowNew(type, (std::string("Inspector: ") + e.what()).c_str());
    }
    return JNI_FALSE;
  }
}
