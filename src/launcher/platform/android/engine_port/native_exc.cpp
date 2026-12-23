// SPDX-License-Identifier: GPL-3.0-or-later
// Sanbuff 1.6 ARM64 nativeExc: libnative 0x7d0c0, libvhost 0x2e858.
// Each process loads one engine. See tools/android/audit_native_exc.py.
#include "engine_internal.h"
#ifndef XRDROID_VHOST
#include "service/dispatch_internal.h"
#endif

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/system_properties.h>

namespace desk {
namespace {

// nativeExc has an Object signature. Reject an incompatible payload before
// taking the request or invoking a strongly typed guest callback.
bool nullable_arg(JNIEnv* env, jobject value, const char* name) {
  if (!value) return true;
  jclass type = env->FindClass(name);
  if (!type) return false;
  bool valid = env->IsInstanceOf(value, type);
  env->DeleteLocalRef(type);
  return valid;
}

bool string_args(JNIEnv* env, jobject first, jobject second = nullptr) {
  return nullable_arg(env, first, "java/lang/String") &&
         nullable_arg(env, second, "java/lang/String");
}

jobject dispatch_app_init(JNIEnv* env, jobject a, jobject, jobject) {
  return engine_app_init(env, a);
}

#ifndef XRDROID_VHOST
// 0x7e0c4 resolves Integer.intValue, not a method on an arbitrary argument.
// Keep the null default. Reject wrong types before consuming a request or
// starting a service, since invoking an Integer method on them is invalid JNI.
bool integer_arg(JNIEnv* env, jobject arg, jint& value) {
  value = 0;
  if (!arg) return true;
  auto type = env->FindClass("java/lang/Integer");
  if (!type) return false;
  auto mid = env->IsInstanceOf(arg, type) ? env->GetMethodID(type, "intValue", "()I") : nullptr;
  env->DeleteLocalRef(type);
  if (!mid) return false;
  value = env->CallIntMethod(arg, mid);
  return !env->ExceptionCheck();
}

jobject dispatch_stub_activity_result(JNIEnv* env, jobject a, jobject b, jobject c) {
  jint request, result;
  if (integer_arg(env, a, request) && integer_arg(env, b, result) &&
      nullable_arg(env, c, "android/content/Intent"))
    engine_stub_activity_result(env, request, result, c);
  return nullptr;
}

jobject dispatch_stub_lifecycle(JNIEnv* env, jobject a, jobject, jobject) {
  jint event;
  if (!integer_arg(env, a, event) || (event != 1 && event != 2)) return nullptr;
  int index = engine_stub_lifecycle_index();
  if (index < 1) return nullptr;
  auto activity = engine_stub_find_activity(env, index);
  if (!activity) return nullptr;
  // 0x7e038 -> 0x191c54 (pause), 0x7e064 -> 0x19151c (resume).
  if (event == 2) target_host_on_pause(env, activity);
  else target_host_on_resume(env, activity);
  env->DeleteLocalRef(activity);
  return nullptr;
}

jobject dispatch_renderer_init(JNIEnv* env, jobject a, jobject b, jobject c) {
  if (!string_args(env, b, c)) return nullptr;
  const char* package =
      b ? env->GetStringUTFChars(static_cast<jstring>(b), nullptr) : nullptr;
  const char* service =
      c ? env->GetStringUTFChars(static_cast<jstring>(c), nullptr) : nullptr;
  engine_renderer_init(
      env, a, package, service,
      "com.google.android.webview:sandboxed_process0:org.chromium.content.app.SandboxedProcessService0:0");
  if (package)
    env->ReleaseStringUTFChars(static_cast<jstring>(b), package);
  if (service)
    env->ReleaseStringUTFChars(static_cast<jstring>(c), service);
  env->ExceptionClear();
  return nullptr;
}

jobject dispatch_renderer_bind(JNIEnv* env, jobject a, jobject b, jobject) {
  return engine_renderer_bind(env, a, b);
}

#endif
jobject profile_text(JNIEnv* env, jobject id, int (*query)(const char*, char*, size_t)) {
  if (!string_args(env, id)) return nullptr;
  auto name = static_cast<jstring>(id);
  const char* key = name ? env->GetStringUTFChars(name, nullptr) : nullptr;
  if (name && !key) return nullptr;
  char buf[1024] = {};
  int rc = query(key, buf, sizeof(buf));
  if (key) env->ReleaseStringUTFChars(name, key);
  return rc == 0 ? env->NewStringUTF(buf) : nullptr;
}

jobject dispatch_profile_summary(JNIEnv* env, jobject a, jobject, jobject) {
  return profile_text(env, a, engine_profile_summary);
}

jobject dispatch_profile_webjs(JNIEnv* env, jobject a, jobject, jobject) {
  if (!string_args(env, a)) return nullptr;
  const char* key =
      a ? env->GetStringUTFChars(static_cast<jstring>(a), nullptr) : nullptr;
  void* buf = malloc(0x4000);
  int rc = -1;
  if (buf)
    rc = engine_profile_webjs(key, static_cast<char*>(buf), 0x4000);
  if (key)
    env->ReleaseStringUTFChars(static_cast<jstring>(a), key);
  env->ExceptionClear();
  jobject result = nullptr;
  if (rc > 0)
    result = env->NewStringUTF(static_cast<const char*>(buf));
  free(buf);
  return result;
}

jobject dispatch_profile_websummary(JNIEnv* env, jobject a, jobject, jobject) {
  return profile_text(env, a, engine_profile_websummary);
}

#ifndef XRDROID_VHOST
jobject dispatch_stub_permission_result(JNIEnv* env, jobject a, jobject b, jobject c) {
  jint request;
  if (integer_arg(env, a, request) && nullable_arg(env, b, "[Ljava/lang/String;") &&
      nullable_arg(env, c, "[I"))
    engine_stub_permission_result(env, request, b, c);
  return nullptr;
}

#endif
jobject dispatch_prop(JNIEnv* env, jobject a, jobject b, jobject) {
  if (!string_args(env, a, b)) return nullptr;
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

#ifndef XRDROID_VHOST
jobject dispatch_stub_svc_args(JNIEnv* env, jobject, jobject b, jobject c) {
  // 0x7d410 passes only the Intent and startId. Android owns the stub.
  jint start_id;
  if (!integer_arg(env, c, start_id) || !nullable_arg(env, b, "android/content/Intent"))
    return nullptr;
  submit_service(env, b, start_id, nullptr);
  if (env->ExceptionCheck() || !g_svc_args_method) return nullptr;
  return env->CallStaticObjectMethod(g_svc_args_class, g_svc_args_method, jint(2));
}

#endif
jobject dispatch_chromium_locate(JNIEnv* env, jobject a, jobject b, jobject) {
  if (!string_args(env, a, b)) return nullptr;
  const char* container =
      a ? env->GetStringUTFChars(static_cast<jstring>(a), nullptr) : nullptr;
  const char* entry =
      b ? env->GetStringUTFChars(static_cast<jstring>(b), nullptr) : nullptr;
  char error[256] = {};
  uint64_t addresses[6] = {};
  int rc = 0;
  if (container) {
    if (!entry || !*entry)
      rc = engine_locate_symbols(container, addresses, error,
                                       sizeof(error));
    else
      rc = engine_locate_symbols_from_apk(container, entry, addresses,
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

enum class Scope { shared, stub };
struct Operation {
  jint code;
  Scope scope;
  jobject (*invoke)(JNIEnv*, jobject, jobject, jobject);
};

constexpr Operation operations[] = {
    {1, Scope::shared, dispatch_app_init},
#ifndef XRDROID_VHOST
    {13, Scope::stub, dispatch_stub_activity_result},
    {14, Scope::stub, dispatch_stub_lifecycle},
    {15, Scope::stub, dispatch_renderer_init},
    {16, Scope::stub, dispatch_renderer_bind},
#endif
    {17, Scope::shared, dispatch_profile_summary},
    {18, Scope::shared, dispatch_profile_webjs},
    {19, Scope::shared, dispatch_profile_websummary},
#ifndef XRDROID_VHOST
    {20, Scope::stub, dispatch_stub_permission_result},
#endif
    {21, Scope::shared, dispatch_prop},
#ifndef XRDROID_VHOST
    {22, Scope::stub, dispatch_stub_svc_args},
#endif
    {23, Scope::shared, dispatch_chromium_locate},
};

// Each engine compiles its own sparse command index. Missing slots have
// the same null result as the reference default branch.
constexpr auto command_index = [] {
  std::array<const Operation*, 24> slots{};
  for (const auto& op : operations) {
    if (op.code <= 0 || op.code >= static_cast<jint>(slots.size()) || slots[op.code])
      return std::array<const Operation*, 24>{};
    slots[op.code] = &op;
  }
  return slots;
}();
static_assert(command_index[1] && command_index[23], "Invalid or duplicate nativeExc command");
#ifdef XRDROID_VHOST
static_assert(!command_index[13] && !command_index[20] && !command_index[22]);
#else
static_assert(command_index[13] && command_index[20] && command_index[22]);
#endif

}  // namespace
}  // namespace desk

extern "C" JNIEXPORT jobject JNICALL
Java_com_sanbuff_virtual_VApp_nativeExc(JNIEnv* env, jclass, jint code,
                                        jobject a, jobject b, jobject c) {
  if (code < 0 || static_cast<size_t>(code) >= desk::command_index.size()) return nullptr;
  const auto* op = desk::command_index[code];
  if (!op || (op->scope == desk::Scope::stub && !strcmp(desk::stub_role_from_cmdline(), "host")))
    return nullptr;
  if (!desk::ensure_engine_initialized(env)) {
    desk::throw_engine_unavailable(env);
    return nullptr;
  }
  return op->invoke(env, a, b, c);
}
