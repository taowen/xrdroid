// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "common/platform/android/jni.h"
#include <stdexcept>

namespace venture::private_app {
#define XR_METHOD(name) Java_com_xrdroid_venture_XrRuntime_##name

inline void fail(JNIEnv* env, const std::exception& e, const char* type = "java/lang/IllegalStateException") {
  if (!env->ExceptionCheck())
    if (auto cls = env->FindClass(type)) env->ThrowNew(cls, e.what());
}

inline jfieldID field(JNIEnv* env, jclass type, const char* name, const char* signature) {
  auto id = env->GetFieldID(type, name, signature);
  if (!id) throw std::runtime_error("Unable to read Framework field");
  return id;
}

inline std::string text(JNIEnv* env, jstring value) {
  if (!value) throw std::runtime_error("Missing runtime field");
  auto out = android::utf8(env, value);
  if (env->ExceptionCheck()) throw std::runtime_error("Cannot read runtime field");
  return out;
}
}
