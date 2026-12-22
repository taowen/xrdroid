#pragma once
#include <jni.h>
#include <openxr/openxr_platform.h>

namespace venture::quest_layer {
class AndroidWindow {
 public:
  AndroidWindow() = default;
  AndroidWindow(const AndroidWindow&) = delete;
  AndroidWindow& operator=(const AndroidWindow&) = delete;
  ~AndroidWindow();
  static XrResult remember(JavaVM* vm, jobject context);
  bool bind(XrInstanceCreateInfoAndroidKHR& info);

 private:
  JavaVM* vm_ = nullptr;
  jobject activity_ = nullptr;
};
}  // namespace venture::quest_layer
