// SPDX-License-Identifier: GPL-3.0-or-later
//
// JNI adapters for the Android runtime. engine_hooks.cpp owns library
// loading. VApp native entries complete initialization before guest use.
#include "engine_internal.h"
#include "vapp_native.h"
#include "pending_stub.h"

#include "xr_guest_dirs.h"

#include "common/log.h"
#include "common/platform/android/jni.h"

#include <jni.h>
#include <mutex>
#include <string>

namespace desk {
void init_host_features();
int stub_registry_ready();
int alloc_stub_slot();
void set_stub_registry_enabled(bool enabled);
void select_stub_slot(int slot);
void enter_host_attach(JNIEnv* env);
void configure_quota(int statfs_data_mb, int statfs_system_mb, int memory_mb);
}  // namespace desk

namespace desk {

namespace {
std::mutex g_engine_init_mutex;
bool g_engine_initialized = false;
std::string g_engine_init_status = "uninitialized";
}  // namespace

// Lazy initialization triggered by the original JNI entries (nativeExc) so
// the exported names stay aligned with the recovered libnative surface.
// A failed attempt leaves the engine uninitialized so a later call can retry;
// the failure is never cached as success.
bool ensure_engine_initialized(JNIEnv* env) {
  std::lock_guard lock(g_engine_init_mutex);
  if (g_engine_initialized)
    return true;
  try {
    if (!env || !g_vm)
      throw std::runtime_error("Engine JNI_OnLoad did not publish the VM");
    init_runtime();
    if (stub_registry_ready() == 0) {
      const int slot = alloc_stub_slot();
      set_stub_registry_enabled(stub_registry_ready() == 0);
      if (slot >= 0) select_stub_slot(slot);
    } else {
      set_stub_registry_enabled(false);
    }
    init_host_features();
    // Registers VApp.nativeAgentCapture on the mirrored Java class.
    (void)init_art_bridge(env);
    if (env->ExceptionCheck()) env->ExceptionClear();
    // Host attach runs the original framework cache initialization
    // (0x17c9fc -> 0x1816dc / 0x182460) and crash-log hook.
    enter_host_attach(env);
    if (env->ExceptionCheck()) env->ExceptionClear();
    g_engine_init_status = "ok engine=seccomp-bpf port=full";
    g_engine_initialized = true;
  } catch (const std::exception& e) {
    if (env && env->ExceptionCheck()) env->ExceptionClear();
    g_engine_init_status = std::string("failed: ") + e.what();
    g_engine_initialized = false;
  }
  if (g_engine_initialized)
    venture::log::info("xrdroid", "Native engine port {}", g_engine_init_status);
  else
    venture::log::warn("xrdroid", "Native engine port {}", g_engine_init_status);
  return g_engine_initialized;
}

std::string engine_init_status() {
  std::lock_guard lock(g_engine_init_mutex);
  return g_engine_init_status;
}

}  // namespace desk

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
    if (!desk::ensure_engine_initialized(env)) {
      desk::throw_engine_unavailable(env);
      return JNI_FALSE;
    }
    desk::framework_cache_init(env);
    if (env->ExceptionCheck()) return JNI_FALSE;
    venture::log::info("xrdroid", "Framework cache {}", desk::framework_cache_status());
    return desk::configure_guest_target(std::move(target)) ? JNI_TRUE : JNI_FALSE;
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
  auto type = env->FindClass("com/sanbuff/stub/StubActivity");
  jobject intent = desk::claim_stub(env, type, stub, false, desk::g_vapp);
  if (!intent || !desk::engine_register_stub(env, stub)) return JNI_FALSE;
  if (desk::target_host_launch(env, stub, intent))
    return desk::engine_select_stub(env, stub);
  desk::engine_unregister_stub(env, stub);
  return JNI_FALSE;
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

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrRuntime_configureQuota(
    JNIEnv*, jclass, jint statfs_data_mb, jint statfs_system_mb, jint memory_mb) {
  desk::configure_quota(static_cast<int>(statfs_data_mb),
                        static_cast<int>(statfs_system_mb),
                        static_cast<int>(memory_mb));
}
