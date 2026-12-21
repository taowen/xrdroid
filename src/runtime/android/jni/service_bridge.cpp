// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/dispatcher.h"
#include "bridge.h"

namespace venture::private_app {

extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(servicesClosing)(JNIEnv*, jclass) {
  return runtime().services.closing();
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(reserveStart)(JNIEnv*, jclass) {
  return runtime().services.reserve_start();
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(completeService)(JNIEnv*, jclass) {
  return runtime().services.complete();
}
extern "C" JNIEXPORT jint JNICALL XR_METHOD(pendingServices)(JNIEnv*, jclass) {
  return runtime().services.pending();
}

extern "C" JNIEXPORT jlong JNICALL XR_METHOD(beginBind)(JNIEnv* env, jclass, jlong existing) {
  try { return runtime().services.begin_bind(existing); }
  catch (const std::exception& e) {
    if (auto type = env->FindClass("java/lang/IllegalStateException")) env->ThrowNew(type, e.what());
    return 0;
  }
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(bindingActive)(JNIEnv*, jclass, jlong id) {
  return runtime().services.active(id);
}
extern "C" JNIEXPORT jint JNICALL XR_METHOD(finishBind)(JNIEnv*, jclass, jlong id, jboolean returned) {
  return static_cast<jint>(runtime().services.finish_bind(id, returned));
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(releaseBinding)(JNIEnv*, jclass, jlong id, jboolean count) {
  return runtime().services.release(id, count);
}
extern "C" JNIEXPORT void JNICALL XR_METHOD(bindingCollected)(JNIEnv*, jclass, jlong id) {
  runtime().services.collected(id);
}
}
