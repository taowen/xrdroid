// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>
#include <cstring>

namespace desk::host {

struct ScheduleMethod {
  jmethodID id = nullptr;
  bool returns_void = false;
};

// Resolve alternatives only before the first call. An exception can follow
// a successful enqueue, so trying another descriptor risks double delivery.
template<class Resolve>
bool schedule_once(JNIEnv* env, jobject tx, jclass type, jmethodID cached_void, Resolve resolve) {
  ScheduleMethod method{cached_void, true};
  if (!method.id) {
    constexpr const char* descriptors[] = {
        "()V", "()Landroid/os/RemoteException;",
        "()Landroid/app/servertransaction/ClientTransaction;",
        "()Landroid/os/IBinder;", "()Ljava/lang/Object;"};
    for (auto desc : descriptors) {
      auto id = env->GetMethodID(type, "schedule", desc);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        continue;
      }
      if (id) {
        method = {id, desc[2] == 'V'};
        break;
      }
    }
    if (!method.id) method = resolve();
  }
  if (!method.id) return false;
  jobject result = nullptr;
  if (method.returns_void) env->CallVoidMethod(tx, method.id);
  else result = env->CallObjectMethod(tx, method.id);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  if (!result) return true;
  // PICO API 36 returns the caught RemoteException as the result.
  jclass error = env->FindClass("java/lang/Throwable");
  bool accepted = error && !env->IsInstanceOf(result, error);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (error) env->DeleteLocalRef(error);
  env->DeleteLocalRef(result);
  return accepted;
}

}  // namespace desk::host
