// SPDX-License-Identifier: GPL-3.0-or-later
//
// Entry layer for the full Sanbuff 1.6 native engine port in
// engine_port/ (the readable reconstruction of libnative.so).  The restored
// engine keeps its original symbol layout: VApp.nativeExc and friends live in
// engine_port/vapp_jni.cpp, the seccomp-BPF engine in seccomp_guard.cpp, the
// framework cache and its consumers in framework_cache.cpp / target_host.cpp /
// device_profile.cpp.  This adapter only:
//   * provides the process globals that jni_onload.cpp used to define;
//   * runs the safe initialization stages once per private process;
//   * exposes the ported JNI entry points under com.xrdroid.venture.XrEngine.
// PLT-shield mode is deliberately not started (seccomp-BPF only).
#include "engine_internal.h"
#include "vapp_native.h"

#include "xr_art.h"
#include "xr_guest_dirs.h"

#include "common/log.h"
#include "common/platform/android/jni.h"

#include <jni.h>
#include <mutex>
#include <string>

// Globals normally defined by the excluded jni_onload.cpp / vhost_jni.cpp.
namespace desk {
JavaVM* g_vm = nullptr;  // 0x356ee8
int g_role = 1;          // 0x35768c: host role for the hosted private process
}  // namespace desk

namespace desk {
// Initialization stages from jni_onload.cpp (0x7ca50).
void init_runtime();
void init_runtime_second();
void init_engine_tables();
void bind_env(JavaVM* vm);
void init_property_bridge(JNIEnv* env);
void init_host_features();
int stub_registry_ready();
int alloc_stub_slot();
void set_stub_registry_enabled(bool enabled);
void select_stub_slot(int slot);
void enter_host_attach(JNIEnv* env);
int init_art_bridge(JNIEnv* env);
void framework_cache_init(JNIEnv* env);
const char* framework_cache_status();
unsigned long long framework_cache_lookup_count();
int init_seccomp_arm_with_diag(char* out, size_t size);
void configure_quota(int statfs_data_mb, int statfs_system_mb, int memory_mb);
bool configure_guest_paths(const char* package, const char* data,
                           const char* device_data, const char* external_files,
                           const char* external_cache, const char* obb);
bool engine_configure_target(const char* package, const char* apk,
                             const char* lib_dir, const char* app_class,
                             const char* guest_data_dir,
                             const char* host_package,
                             const char* host_data_dir,
                             const char* profile);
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
    JavaVM* vm = nullptr;
    if (!env || env->GetJavaVM(&vm) != JNI_OK || !vm)
      throw std::runtime_error("JavaVM unavailable");
    g_vm = vm;
    init_runtime();
    init_runtime_second();
    init_engine_tables();
    bind_env(vm);
    init_property_bridge(env);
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
extern "C" JNIEXPORT jstring JNICALL
Java_com_xrdroid_venture_XrRuntime_initEngineNative(JNIEnv* env, jclass) {
  desk::ensure_engine_initialized(env);
  return venture::android::java_string(env, desk::engine_init_status());
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_configureEngineTarget(
    JNIEnv* env, jclass, jstring package, jstring apk, jstring lib_dir,
    jstring app_class, jstring guest_data, jstring host_package,
    jstring host_data, jstring profile) {
  try {
    const auto pkg = venture::android::utf8(env, package);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid target package");
    const auto apk_path = venture::android::utf8(env, apk);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid target apk");
    const auto libraries = venture::android::utf8(env, lib_dir);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid library directory");
    const auto app = venture::android::utf8(env, app_class);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid application class");
    const auto data = venture::android::utf8(env, guest_data);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid guest data directory");
    const auto host_pkg = venture::android::utf8(env, host_package);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid host package");
    const auto host_data_dir = venture::android::utf8(env, host_data);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid host data directory");
    const auto profile_id = venture::android::utf8(env, profile);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid device profile");
    return desk::engine_configure_target(pkg.c_str(), apk_path.c_str(),
                                         libraries.c_str(), app.c_str(),
                                         data.c_str(), host_pkg.c_str(),
                                         host_data_dir.c_str(),
                                         profile_id.c_str())
               ? JNI_TRUE
               : JNI_FALSE;
  } catch (const std::exception& e) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, (std::string("Engine target: ") + e.what()).c_str());
    return JNI_FALSE;
  }
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_stubLaunchOk(JNIEnv*, jclass) {
  return desk::target_host_last_launch_ok() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrRuntime_exemptHiddenApi(JNIEnv* env, jclass) {
  desk::engine_exempt_hidden_api(env);
  if (env->ExceptionCheck()) env->ExceptionClear();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_dispatchStubReceiver(
    JNIEnv* env, jclass, jobject context, jstring receiver, jobject original,
    jobject envelope) {
  return desk::target_host_dispatch_receiver(env, context, receiver, original,
                                             envelope)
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

extern "C" JNIEXPORT jboolean JNICALL Java_com_xrdroid_venture_XrRuntime_restrictProcess(
    JNIEnv* env, jclass) {
  try {
    char diag[256] = {};
    const int rc = desk::init_seccomp_arm_with_diag(diag, sizeof(diag));
    if (rc >= 0) {
      if (diag[0])
        venture::log::info("xrdroid", "seccomp port {}", diag);
      // init_seccomp_arm() returns 0 when the filter was already installed
      // and the number of installed layers on first success.
      return rc > 0 ? JNI_TRUE : JNI_FALSE;
    }
    std::string message = "Private process: seccomp arm FAIL";
    if (diag[0]) message += std::string(": ") + diag;
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, message.c_str());
    return JNI_FALSE;
  } catch (const std::exception& e) {
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, (std::string("Private process: ") + e.what()).c_str());
    return JNI_FALSE;
  }
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_xrdroid_venture_XrRuntime_prepareFrameworkCacheNative(JNIEnv* env, jclass) {
  std::string status;
  try {
    if (!desk::ensure_engine_initialized(env)) {
      status = desk::engine_init_status();
    } else {
      desk::framework_cache_init(env);
      if (env->ExceptionCheck()) env->ExceptionClear();
      status = desk::framework_cache_status();
    }
  } catch (const std::exception& e) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    status = std::string("failed: ") + e.what();
  }
  if (status.rfind("ok", 0) == 0)
    venture::log::info("xrdroid", "Framework cache {}", status);
  else
    venture::log::warn("xrdroid", "Framework cache {}", status);
  return venture::android::java_string(env, status);
}

extern "C" JNIEXPORT jint JNICALL Java_com_xrdroid_venture_XrRuntime_frameworkCacheLookups(
    JNIEnv*, jclass) {
  return static_cast<jint>(desk::framework_cache_lookup_count());
}

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrRuntime_configureQuota(
    JNIEnv*, jclass, jint statfs_data_mb, jint statfs_system_mb, jint memory_mb) {
  desk::configure_quota(static_cast<int>(statfs_data_mb),
                        static_cast<int>(statfs_system_mb),
                        static_cast<int>(memory_mb));
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_xrdroid_venture_XrRuntime_prepareArtNative(JNIEnv* env, jclass, jstring libraries) {
  std::string status;
  try {
    const auto directory = venture::android::utf8(env, libraries);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      status = "failed: invalid library directory";
    } else {
      status = venture::xr_art::prepare_runtime(directory);
    }
  } catch (const std::exception& e) {
    status = std::string("failed: ") + e.what();
  }
  if (status.rfind("ok", 0) == 0)
    venture::log::info("xrdroid", "ART rebind {}", status);
  else
    venture::log::warn("xrdroid", "ART rebind {}", status);
  return venture::android::java_string(env, status);
}

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrComponentFactory_configureGuest(
    JNIEnv* env, jclass, jstring package, jstring data, jstring device_data,
    jstring external_files, jstring external_cache, jstring obb) {
  using venture::xr_guest_dirs::Layout;
  try {
    Layout layout;
    layout.package = venture::android::utf8(env, package);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid package name");
    const auto data_dir = venture::android::utf8(env, data);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid data directory");
    const auto device_dir = venture::android::utf8(env, device_data);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid device data directory");
    const auto external_files_dir = venture::android::utf8(env, external_files);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid external files directory");
    const auto external_cache_dir = venture::android::utf8(env, external_cache);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid external cache directory");
    const auto obb_dir = venture::android::utf8(env, obb);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid obb directory");

    layout.data_root = data_dir;
    layout.device_root = device_dir;
    layout.external_files_root = external_files_dir;
    layout.external_cache_root = external_cache_dir;
    layout.obb_root = obb_dir;
    venture::xr_guest_dirs::prepare(layout);
    // 0x17e238: the guest path mapping must be complete before seccomp-BPF
    // filters are armed and before any guest code runs.
    desk::configure_guest_paths(layout.package.c_str(), layout.data_root.c_str(),
                                layout.device_root.c_str(),
                                layout.external_files_root.c_str(),
                                layout.external_cache_root.c_str(),
                                layout.obb_root.c_str());
  } catch (const std::exception& e) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, (std::string("Guest layout: ") + e.what()).c_str());
  }
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_registerActivity(JNIEnv* env, jclass,
                                                    jobject activity,
                                                    jint hint) {
  return static_cast<jint>(
      desk::engine_stub_register_activity(env, activity, static_cast<int>(hint)));
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_activityIndex(JNIEnv* env, jclass,
                                                 jobject activity) {
  return static_cast<jint>(desk::engine_stub_activity_index(env, activity));
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_unregisterActivity(JNIEnv* env, jclass,
                                                      jobject activity) {
  return static_cast<jint>(desk::engine_stub_unregister_activity(env, activity));
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_setCurrentActivity(JNIEnv* env, jclass,
                                                      jobject activity) {
  return static_cast<jint>(desk::engine_stub_set_current_activity(env, activity));
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrRuntime_setPendingRootSlot(JNIEnv*, jclass, jint slot) {
  desk::engine_stub_set_pending_root_slot(static_cast<int>(slot));
}

extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_xrdroid_venture_XrRuntime_registeredActivities(JNIEnv* env, jclass) {
  return desk::engine_stub_registered_activities(env);
}
