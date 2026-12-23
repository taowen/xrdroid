// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <memory>

namespace desk {

// The NDK guarantees per-process identity for AIBinder pointers while
// strong references overlap. Never keep a bare address after decStrong.
struct ReleaseBinder {
  void operator()(AIBinder* value) const { AIBinder_decStrong(value); }
};
using BinderRef = std::unique_ptr<AIBinder, ReleaseBinder>;

inline BinderRef pin_binder(JNIEnv* env, jobject token) {
  if (!token || env->ExceptionCheck()) return {};
  return BinderRef(AIBinder_fromJavaBinder(env, token));
}

inline bool same_binder(JNIEnv* env, jobject left, jobject right) {
  if (!left || !right) return false;
  auto a = pin_binder(env, left);
  return a && a.get() == pin_binder(env, right).get();
}

}  // namespace desk
