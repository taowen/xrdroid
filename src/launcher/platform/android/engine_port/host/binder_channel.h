// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>

namespace desk::host {
enum class BinderAction { Forward = 0, Reply = 1, Rewrite = 2 };
struct BinderDecision {
  BinderAction action = BinderAction::Forward;
  jobject replacement = nullptr;
  jint code = 0;  // zero keeps the incoming transaction number
};

struct BinderChannel {
  jfieldID system;
  jmethodID as_binder, transact, position, seek, recycle_method;
  bool init(JNIEnv*, jclass type, jclass parcel);
  bool forward(JNIEnv*, jobject self, jint code, jobject data, jobject reply, jint flags);
  void recycle(JNIEnv*, jobject parcel);
  bool complete(JNIEnv*, jobject self, jint code, jobject data, jobject reply,
                jint flags, jint start, BinderDecision decision);
};
}  // namespace desk::host
