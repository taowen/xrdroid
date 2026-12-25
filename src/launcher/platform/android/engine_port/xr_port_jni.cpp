// SPDX-License-Identifier: GPL-3.0-or-later
//
// JNI adapters for the Android runtime. engine_hooks.cpp owns library
// loading and process initialization.
#include "engine_internal.h"
#include "receiver_worker.h"

#include "xr_guest_dirs.h"

#include "common/log.h"
#include "common/platform/android/jni.h"

#include <jni.h>
#include <string>

// ---------------------------------------------------------------------------
// XRDroid JNI entry points backed by the engine port modules.
// ---------------------------------------------------------------------------
extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_configureEngineTarget(
    JNIEnv* env, jclass, jstring package, jstring apk, jstring lib_dir,
    jstring app_class, jstring guest_data, jstring host_package,
    jstring host_data, jstring profile, jstring device_data, jstring external_files,
    jstring external_cache, jstring obb) {
  try {
    auto value = [env](jstring text) {
      auto result = venture::android::utf8(env, text);
      if (env->ExceptionCheck()) throw std::runtime_error("invalid target argument");
      return result;
    };
    desk::GuestTarget target{
        {value(package), value(guest_data), value(device_data), value(external_files),
         value(external_cache), value(obb)},
        value(apk), value(lib_dir), value(app_class), value(host_package), value(host_data),
        value(profile)};
    // Host attach did the first cache pass. Retry incomplete entries
    // while the process still has its host ClassLoader.
    desk::framework_cache_init(env);
    if (env->ExceptionCheck()) return JNI_FALSE;
    venture::log::info("xrdroid", "Framework cache {}", desk::framework_cache_status());
    if (!desk::configure_guest_target(std::move(target))) return JNI_FALSE;
    // 0x297b0c: once the target paths are published, apply the device
    // profile (properties, Build, DisplayMetrics, hooks) before launch.
    desk::target_profile_apply(env, nullptr);
    return JNI_TRUE;
  } catch (const std::exception& e) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, (std::string("Engine target: ") + e.what()).c_str());
    return JNI_FALSE;
  }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_dispatchActivity(
    JNIEnv* env, jclass, jobject stub) {
  return desk::engine_dispatch_activity(env, stub);
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrRuntime_claimReceiver(
    JNIEnv* env, jclass, jobject stub) {
  auto type = env->FindClass("com/sanbuff/stub/StubReceiverBase");
  return desk::claim_receiver(env, type, stub);
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrRuntime_exemptHiddenApi(JNIEnv* env, jclass) {
  desk::engine_exempt_hidden_api(env);
  if (env->ExceptionCheck()) env->ExceptionClear();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_dispatchStubReceiver(
    JNIEnv* env, jclass, jobject context, jstring receiver, jobject original,
    jobject envelope, jobject stub) {
  return desk::target_host_dispatch_receiver(env, context, receiver, original,
                                             envelope, stub)
             ? JNI_TRUE
             : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_setProcessCmdline(JNIEnv* env, jclass,
                                                     jstring name) {
  if (!name)
    return JNI_FALSE;
  const auto value = venture::android::utf8(env, name);
  if (env->ExceptionCheck())
    return JNI_FALSE;
  return desk::engine_set_process_cmdline(value.c_str()) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL Java_com_xrdroid_venture_XrRuntime_stubProcessSlot(
    JNIEnv*, jclass) {
  return desk::parse_stub_pid_from_cmdline();
}

extern "C" JNIEXPORT jint JNICALL Java_com_xrdroid_venture_XrRuntime_virtualUid(
    JNIEnv*, jclass) {
  const int uid = desk::current_virtual_uid();
  return static_cast<jint>(uid >= 0 ? uid : desk::real_uid());
}

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrRuntime_configureQuota(
    JNIEnv*, jclass, jint statfs_data_mb, jint statfs_system_mb, jint memory_mb) {
  desk::configure_quota(static_cast<int>(statfs_data_mb),
                        static_cast<int>(statfs_system_mb),
                        static_cast<int>(memory_mb));
}
