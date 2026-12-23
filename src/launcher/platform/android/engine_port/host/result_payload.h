// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>
#include <string>

namespace desk::host {

// The local Framework path preserves identity. For reconstructed Intents
// retain the full URI as secondary evidence, never a truncated prefix.
inline std::string result_uri(JNIEnv* env, jobject data) {
  if (!data) return {};
  auto type = env->FindClass("android/content/Intent");
  auto encode = type && env->IsInstanceOf(data, type)
      ? env->GetMethodID(type, "toUri", "(I)Ljava/lang/String;") : nullptr;
  if (type) env->DeleteLocalRef(type);
  auto uri = encode ? static_cast<jstring>(env->CallObjectMethod(data, encode, jint(1))) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return {};
  }
  if (!uri) return {};
  std::string key;
  if (const char* text = env->GetStringUTFChars(uri, nullptr)) {
    key.assign(text);
    env->ReleaseStringUTFChars(uri, text);
  }
  env->DeleteLocalRef(uri);
  return key;
}

// A cancellation without data must never consume another page's payload.
// Both-null is an exact match. Failed URI conversion permits identity only.
inline int result_rank(JNIEnv* env, jobject data, const std::string& key,
                       jobject saved, const char* saved_key) {
  if (env->IsSameObject(data, saved)) return 2;
  if (!data || !saved || key.empty() || !saved_key) return -1;
  return key == saved_key ? 1 : -1;
}

}  // namespace desk::host
