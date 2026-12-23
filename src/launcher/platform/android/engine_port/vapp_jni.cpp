// JNI entry layer of libnative.so (com.sanbuff.virtual.VApp).
// Reconstructed from the AArch64 disassembly / Ghidra decompilation of
// lib/arm64-v8a/libnative.so. Original virtual addresses are given per function.

#include "engine_internal.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

namespace desk {
bool ensure_engine_initialized(JNIEnv* env);
std::string engine_init_status();
VAppState g_vapp{};

namespace {

// DEX VApp constants. Both libraries export nativeExc, but libvhost's
// switch only implements initialization and the shared query operations.
enum NativeOperation : jint {
  NC_APP_INIT = 1,
  NC_STUB_ACTIVITY_RESULT = 13,
  NC_STUB_LIFECYCLE = 14,
  NC_RENDERER_INIT = 15,
  NC_RENDERER_BIND = 16,
  NC_PROFILE_SUMMARY = 17,
  NC_PROFILE_WEBJS = 18,
  NC_PROFILE_WEBSUMMARY = 19,
  NC_STUB_PERMISSION_RESULT = 20,
  NC_PROP = 21,
  NC_STUB_SVC_ARGS = 22,
  NC_CHROMIUM_LOCATE = 23,
};

bool supports_operation(jint code) {
  switch (code) {
    case NC_APP_INIT:
    case NC_PROFILE_SUMMARY:
    case NC_PROFILE_WEBJS:
    case NC_PROFILE_WEBSUMMARY:
    case NC_PROP:
    case NC_CHROMIUM_LOCATE:
      return true;
    case NC_STUB_ACTIVITY_RESULT:
    case NC_STUB_LIFECYCLE:
    case NC_RENDERER_INIT:
    case NC_RENDERER_BIND:
    case NC_STUB_PERMISSION_RESULT:
    case NC_STUB_SVC_ARGS:
      return strcmp(stub_role_from_cmdline(), "host") != 0;
    default:
      return false;
  }
}

// 0x14f474 - mkdir(dir, 0770) ignoring EEXIST.
int make_dir_0770(const char* dir) {
  if (mkdir(dir, 0770) == 0 || errno == EEXIST)
    return 0;
  return -1;
}

// 0x14f62c - remove every entry inside cap/ (unlink, then rmdir on failure).
int clear_capture_dir(const char* cap_dir) {
  DIR* d = opendir(cap_dir);
  if (!d)
    return 0;
  char path[512];
  for (dirent* e; (e = readdir(d)) != nullptr;) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
      continue;
    int n = snprintf(path, sizeof(path), "%s/%s", cap_dir, e->d_name);
    if (n > 0 && n < static_cast<int>(sizeof(path)) && unlink(path) != 0)
      rmdir(path);
  }
  return closedir(d);
}

// 0x14f78c - delete stale "cap_stream.bin.*" files under the private base dir.
int purge_capture_streams(const char* base_dir) {
  DIR* d = opendir(base_dir);
  if (!d)
    return 0;
  char path[512];
  for (dirent* e; (e = readdir(d)) != nullptr;) {
    if (strncmp(e->d_name, "cap_stream.bin.", 0xf) != 0)
      continue;
    int n = snprintf(path, sizeof(path), "%s/%s", base_dir, e->d_name);
    if (n > 0 && n < static_cast<int>(sizeof(path)))
      unlink(path);
  }
  return closedir(d);
}

}  // namespace

// 0x14f314 - called with the UTF-8 path passed to nativePrepareDirs().
// Creates <base>/cap and <base>/out, then (only in the trusted host main
// process) clears stale capture state left in the private directory.
bool prepare_private_dirs(const char* base) {
  if (!base || !*base)
    return false;
  char cap[512];
  char out[512];
  snprintf(cap, sizeof(cap), "%s/cap", base);
  snprintf(out, sizeof(out), "%s/out", base);
  make_dir_0770(cap);
  make_dir_0770(out);

  const bool is_main = is_host_process() != 0;
  if (is_main) {
    clear_capture_dir(cap);
    purge_capture_streams(base);
    engine_release_capture_mappings();  // 0xcc970: munmap shared capture buffers
  }
  return is_main;
}

void throw_engine_unavailable(JNIEnv* env) {
  if (!env || env->ExceptionCheck())
    return;
  std::string message = "Native engine unavailable: " + engine_init_status();
  if (jclass type = env->FindClass("java/lang/IllegalStateException"))
    env->ThrowNew(type, message.c_str());
}

}  // namespace desk

// --- exported JNI functions ---------------------------------------------------

extern "C" {

// 0x14f268 (172 bytes)
JNIEXPORT jboolean JNICALL
Java_com_sanbuff_virtual_VApp_nativePrepareDirs(JNIEnv* env, jclass, jstring dir) {
  if (!env || !dir)
    return JNI_FALSE;
  if (!desk::ensure_engine_initialized(env)) {
    desk::throw_engine_unavailable(env);
    return JNI_FALSE;
  }
  const char* utf = env->GetStringUTFChars(dir, nullptr);
  if (!utf)
    return JNI_FALSE;
  jboolean ok = desk::prepare_private_dirs(utf) ? JNI_TRUE : JNI_FALSE;
  env->ReleaseStringUTFChars(dir, utf);
  return ok;
}

// 0x1a4658 (680 bytes)
JNIEXPORT jint JNICALL
Java_com_sanbuff_virtual_VApp_nativeAllocateActIdx(JNIEnv* env, jclass,
                                                   jstring group,
                                                   jstring component) {
  if (!env || !group)
    return 0;
  const char* g = env->GetStringUTFChars(group, nullptr);
  if (!g) return 0;
  const char* c = component ? env->GetStringUTFChars(component, nullptr) : nullptr;
  jint idx = component && !c ? 0 : desk::allocate_activity_index(env, g, c);
  if (g)
    env->ReleaseStringUTFChars(group, g);
  if (c)
    env->ReleaseStringUTFChars(component, c);
  return idx;
}

// 0x198d9c (36 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeStubDisplay(JNIEnv*, jclass, jint display) {
  desk::g_vapp.stub_display = display;
}

// 0x198dcc (28 bytes)
JNIEXPORT jint JNICALL
Java_com_sanbuff_virtual_VApp_nativeFloatDialogMode(JNIEnv*, jclass) {
  return desk::g_vapp.float_dialog_mode;
}

// 0x198de8 (36 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeSetFloatDialogMode(JNIEnv*, jclass, jint mode) {
  desk::g_vapp.float_dialog_mode = mode;
}

// 0x198e18 (36 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeSetFloatTopOffset(JNIEnv*, jclass, jint top) {
  desk::g_vapp.float_top_offset = top;
}

// 0x198e54 (52 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeSetFloatWindowMetrics(JNIEnv*, jclass,
                                                          jint width,
                                                          jint height) {
  desk::g_vapp.float_width = width;
  desk::g_vapp.float_height = height;
}

// 0x198d6c (36 bytes) -> 0x198d24
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeStubReentry(JNIEnv* env, jclass) {
  if (!desk::ensure_engine_initialized(env)) {
    desk::throw_engine_unavailable(env);
    return;
  }
  // 0x197fa4 / 0x198838: reading the launch Intent arms the engine
  // (g_engine_armed = 1) when TARGET_PACKAGE / TARGET_APK are present.
  desk::g_vapp.reentry_active = 0;
  if (!desk::engine_prepare_stub_reentry(env))
    return;
  desk::g_vapp.reentry_flag = 0;    // 0x16ca994
  desk::g_vapp.reentry_active = 1;  // 0x16ca998
  desk::engine_stub_reentry();      // 0x17dadc
}

// 0x7d0c0 (4100 bytes) - dispatch for the VApp.NC_* codes.
JNIEXPORT jobject JNICALL
Java_com_sanbuff_virtual_VApp_nativeExc(JNIEnv* env, jclass, jint code,
                                        jobject a, jobject b, jobject c) {
  if (!desk::supports_operation(code)) return nullptr;
  if (!desk::ensure_engine_initialized(env)) {
    desk::throw_engine_unavailable(env);
    return nullptr;
  }
  switch (code) {
    case desk::NC_APP_INIT: {
      return desk::engine_app_init(env, a);
    }
    case desk::NC_STUB_ACTIVITY_RESULT: {
      int request_code = desk::unbox_int(env, a);
      int result_code = desk::unbox_int(env, b);
      int flags = -1;
      desk::engine_stub_activity_result(env, request_code, result_code, c,
                                        &flags);
      return nullptr;
    }
    case desk::NC_STUB_LIFECYCLE: {
      int which = desk::unbox_int(env, a);
      int index = desk::engine_stub_lifecycle_index();
      if (index < 1)
        return nullptr;
      jobject activity = desk::engine_stub_find_activity(env, index);
      env->ExceptionClear();
      if (!activity)
        return nullptr;
      if (which == 2)
        desk::engine_stub_lifecycle_two(env, activity);
      else if (which == 1)
        desk::engine_stub_lifecycle_one(env, activity);
      env->DeleteLocalRef(activity);
      return nullptr;
    }
    case desk::NC_RENDERER_INIT: {
      const char* package =
          b ? env->GetStringUTFChars(static_cast<jstring>(b), nullptr) : nullptr;
      const char* service =
          c ? env->GetStringUTFChars(static_cast<jstring>(c), nullptr) : nullptr;
      desk::engine_renderer_init(
          env, a, package, service,
          "com.google.android.webview:sandboxed_process0:org.chromium.content.app.SandboxedProcessService0:0");
      if (package)
        env->ReleaseStringUTFChars(static_cast<jstring>(b), package);
      if (service)
        env->ReleaseStringUTFChars(static_cast<jstring>(c), service);
      env->ExceptionClear();
      return nullptr;
    }
    case desk::NC_RENDERER_BIND: {
      return desk::engine_renderer_bind(env, a, b);
    }
    case desk::NC_PROFILE_SUMMARY: {
      const char* key =
          a ? env->GetStringUTFChars(static_cast<jstring>(a), nullptr) : nullptr;
      char buf[1024] = {};
      int rc = desk::engine_profile_summary(key, buf, sizeof(buf));
      if (key)
        env->ReleaseStringUTFChars(static_cast<jstring>(a), key);
      env->ExceptionClear();
      return rc == 0 ? env->NewStringUTF(buf) : nullptr;
    }
    case desk::NC_PROFILE_WEBJS: {
      const char* key =
          a ? env->GetStringUTFChars(static_cast<jstring>(a), nullptr) : nullptr;
      void* buf = malloc(0x4000);
      int rc = -1;
      if (buf)
        rc = desk::engine_profile_webjs(key, static_cast<char*>(buf), 0x4000);
      if (key)
        env->ReleaseStringUTFChars(static_cast<jstring>(a), key);
      env->ExceptionClear();
      jobject result = nullptr;
      if (rc > 0)
        result = env->NewStringUTF(static_cast<const char*>(buf));
      free(buf);
      return result;
    }
    case desk::NC_PROFILE_WEBSUMMARY: {
      const char* key =
          a ? env->GetStringUTFChars(static_cast<jstring>(a), nullptr) : nullptr;
      char buf[1024] = {};
      int rc = desk::engine_profile_websummary(key, buf, sizeof(buf));
      if (key)
        env->ReleaseStringUTFChars(static_cast<jstring>(a), key);
      env->ExceptionClear();
      return rc == 0 ? env->NewStringUTF(buf) : nullptr;
    }
    case desk::NC_STUB_PERMISSION_RESULT: {
      int request_code = desk::unbox_int(env, a);
      desk::engine_stub_permission_result(env, request_code, b, c);
      return nullptr;
    }
    case desk::NC_PROP: {
      if (!a)
        return nullptr;
      const char* name =
          env->GetStringUTFChars(static_cast<jstring>(a), nullptr);
      if (!name) {
        env->ExceptionClear();
        return nullptr;
      }
      jobject result = nullptr;
      if (strncmp(name, "debug.vdesk.", 12) == 0) {
        if (!b) {
          char value[93] = {};
          int len = __system_property_get(name, value);
          result = env->NewStringUTF(len < 1 ? "" : value);
        } else {
          const char* value =
              env->GetStringUTFChars(static_cast<jstring>(b), nullptr);
          int rc = -1;
          if (value)
            rc = __system_property_set(name, value);
          if (value)
            env->ReleaseStringUTFChars(static_cast<jstring>(b), value);
          char message[64];
          if (rc == 0)
            snprintf(message, sizeof(message), "ok");
          else
            snprintf(message, sizeof(message), "ERR set(%d)", rc);
          result = env->NewStringUTF(message);
        }
      } else {
        result = env->NewStringUTF("ERR 只允许 debug.vdesk.*");
      }
      env->ReleaseStringUTFChars(static_cast<jstring>(a), name);
      env->ExceptionClear();
      return result;
    }
    case desk::NC_STUB_SVC_ARGS: {
      int arg = desk::unbox_int(env, c);
      if (env->ExceptionCheck()) return nullptr;
      desk::engine_stub_svc_args(env, b, arg);
      if (env->ExceptionCheck())
        return nullptr;
      // Original 0x16 case returns Integer.valueOf(2) after dispatching,
      // regardless of whether the service record was accepted.
      if (!desk::g_svc_args_method)
        return nullptr;
      return env->CallStaticObjectMethod(desk::g_svc_args_class,
                                         desk::g_svc_args_method, jint(2));
    }
    case desk::NC_CHROMIUM_LOCATE: {
      const char* container =
          a ? env->GetStringUTFChars(static_cast<jstring>(a), nullptr) : nullptr;
      const char* entry =
          b ? env->GetStringUTFChars(static_cast<jstring>(b), nullptr) : nullptr;
      char error[256] = {};
      uint64_t addresses[6] = {};
      int rc = 0;
      if (container) {
        if (!entry || !*entry)
          rc = desk::engine_locate_symbols(container, addresses, error,
                                           sizeof(error));
        else
          rc = desk::engine_locate_symbols_from_apk(container, entry, addresses,
                                                    error, sizeof(error));
      }
      char* payload = static_cast<char*>(malloc(0x200));
      if (payload) {
        if (rc == 0) {
          const char* message = error[0] ? error : "locate failed";
          snprintf(payload, 0x200, "{\"error\":\"%s\"}", message);
        } else {
          snprintf(payload, 0x200,
                   "{\"SSL_write\":\"0x%llx\",\"SSL_read\":\"0x%llx\","
                   "\"SSL_peek\":\"0x%llx\",\"ssl_read_impl\":\"0x%llx\","
                   "\"write_app_data\":\"0x%llx\",\"open_app_data\":\"0x%llx\"}",
                   static_cast<unsigned long long>(addresses[0]),
                   static_cast<unsigned long long>(addresses[1]),
                   static_cast<unsigned long long>(addresses[2]),
                   static_cast<unsigned long long>(addresses[3]),
                   static_cast<unsigned long long>(addresses[4]),
                   static_cast<unsigned long long>(addresses[5]));
        }
      }
      if (container)
        env->ReleaseStringUTFChars(static_cast<jstring>(a), container);
      if (entry)
        env->ReleaseStringUTFChars(static_cast<jstring>(b), entry);
      env->ExceptionClear();
      jobject result = nullptr;
      if (payload) {
        result = env->NewStringUTF(payload);
        free(payload);
      }
      return result;
    }
    default:
      return nullptr;
  }
}

}  // extern "C"
