// SPDX-License-Identifier: GPL-3.0-or-later
// Sanbuff 1.6 ARM64 nativeExc: libnative 0x7d0c0, libvhost 0x2e858.
// Each process loads one engine. See tools/android/audit_native_exc.py.
//
// Each case mirrors the original switch exactly:
//   1  -> 0x2a6728 / (vhost 0x1b7a10)
//   13 -> 0x25892c  activity result
//   14 -> 0x291c54 / 0x29151c  lifecycle transaction
//   15 -> 0x2bccf4  WebView renderer init
//   16 -> 0x2bbff4  WebView renderer bind
//   17 -> 0x1946b8  profile summary
//   18 -> 0x194e18  WebView fingerprint script
//   19 -> 0x1949a4  WebView profile summary
//   20 -> 0x28adb0 + 0x258c30  onRequestPermissionsResult
//   21 -> debug.vdesk.* property get/set
//   22 -> 0x2981c8 + Integer.valueOf(2)  stub service args
//   23 -> 0x1d4314 / 0x1d458c  Chromium/boringssl symbol locate
#include "engine_internal.h"
#ifndef XRDROID_VHOST
#include "service/dispatch_internal.h"
#include "service/process_slots.h"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/system_properties.h>

namespace desk {
namespace {

// 0x7e0c4: Integer.intValue through java.lang.Integer.  Null yields 0.
// Reject an unrelated object before invoking the Integer method ID on it.
#ifndef XRDROID_VHOST
bool integer_arg(JNIEnv* env, jobject arg, jint& value) {
  value = 0;
  if (!arg) return true;
  jclass type = env->FindClass("java/lang/Integer");
  if (!type) {
    env->ExceptionClear();
    return false;
  }
  if (env->IsInstanceOf(arg, type) != JNI_TRUE) {
    env->DeleteLocalRef(type);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return false;
  }
  jmethodID mid = env->GetMethodID(type, "intValue", "()I");
  bool valid = mid && !env->ExceptionCheck();
  if (valid) {
    value = env->CallIntMethod(arg, mid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      valid = false;
    }
  } else {
    env->ExceptionClear();
  }
  env->DeleteLocalRef(type);
  return valid;
}
#endif

// 0x7d0c0 string argument: GetStringUTFChars for a non-null String, null
// otherwise. Reject other object types before JNI decodes the handle.
const char* utf_chars(JNIEnv* env, jobject obj) {
  if (!env || !obj) return nullptr;
  jclass string_cls = env->FindClass("java/lang/String");
  if (!string_cls) {
    env->ExceptionClear();
    return nullptr;
  }
  const bool is_string = env->IsInstanceOf(obj, string_cls) == JNI_TRUE;
  env->DeleteLocalRef(string_cls);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  if (!is_string) return nullptr;
  const char* text = env->GetStringUTFChars(static_cast<jstring>(obj), nullptr);
  if (!text) {
    env->ExceptionClear();
    return nullptr;
  }
  return text;
}

void release_utf(JNIEnv* env, jobject obj, const char* text) {
  if (obj && text)
    env->ReleaseStringUTFChars(static_cast<jstring>(obj), text);
}

jobject dispatch_app_init(JNIEnv* env, jobject a, jobject, jobject) {
#ifdef XRDROID_VHOST
  // libvhost 0x1b7a10 never publishes a target package: it only prepares the
  // host data directory and the pool socket, then returns null.
  return engine_vhost_app_init(env, a);
#else
  return engine_app_init(env, a);
#endif
}

}  // namespace

#ifndef XRDROID_VHOST
namespace {

bool instance_arg(JNIEnv* env, jobject arg, const char* name) {
  if (!arg) return true;
  jclass type = env->FindClass(name);
  if (!type) { env->ExceptionClear(); return false; }
  const bool ok = env->IsInstanceOf(arg, type) == JNI_TRUE;
  env->DeleteLocalRef(type);
  if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
  return ok;
}

// 0x7d0c0 case 13.  Both Integer arguments go through 0x7e0c4; the third
// argument is forwarded untouched.
jobject dispatch_stub_activity_result(JNIEnv* env, jobject a, jobject b, jobject c) {
  jint request, result;
  if (!integer_arg(env, a, request) || !integer_arg(env, b, result))
    return nullptr;
  if (!instance_arg(env, c, "android/content/Intent")) return nullptr;
  engine_stub_activity_result(env, request, result, c);
  return nullptr;
}

// 0x7d0c0 case 14.  event = integer_arg(a); slot = 0x28ad70 (current slot);
// slot < 1 returns null; activity = 0x258c30(env, slot); ExceptionClear;
// event 2 runs 0x291c54 and event 1 runs 0x29151c; DeleteLocalRef(activity).
jobject dispatch_stub_lifecycle(JNIEnv* env, jobject a, jobject, jobject) {
  jint event;
  if (!integer_arg(env, a, event)) return nullptr;
  const int slot = engine_current_stub_slot();
  if (slot < 1) return nullptr;
  jobject activity = engine_stub_find_activity(env, slot);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (!activity) return nullptr;
  if (event == 2 || event == 1)
    schedule_host_lifecycle(env, event);
  env->DeleteLocalRef(activity);
  return nullptr;
}

// 0x7d0c0 case 15 -> 0x2bccf4(env, a, package, profile, process).  Both
// strings are optional: a null package fails inside 0x2bccf4, a null profile
// selects the "<data>/virtual" root.
jobject dispatch_renderer_init(JNIEnv* env, jobject a, jobject b, jobject c) {
  const char* package = utf_chars(env, b);
  const char* profile = utf_chars(env, c);
  engine_renderer_init(
      env, a, package, profile,
      "com.google.android.webview:sandboxed_process0:org.chromium.content.app.SandboxedProcessService0:0");
  release_utf(env, b, package);
  release_utf(env, c, profile);
  env->ExceptionClear();
  return nullptr;
}

// 0x7d0c0 case 16 -> 0x2bbff4(env, a, b).
jobject dispatch_renderer_bind(JNIEnv* env, jobject a, jobject b, jobject) {
  return engine_renderer_bind(env, a, b);
}

}  // namespace
#endif

namespace {

jobject profile_text(JNIEnv* env, jobject id, int (*query)(const char*, char*, size_t)) {
  const char* key = utf_chars(env, id);
  char buf[1024] = {};
  int rc = key ? query(key, buf, sizeof(buf)) : -1;
  release_utf(env, id, key);
  env->ExceptionClear();
  return rc == 0 ? env->NewStringUTF(buf) : nullptr;
}

// 0x7d0c0 case 17 / 19.  The original passes a 0x400 output buffer (the
// summary/websummary writers enforce their own minimum sizes).
jobject dispatch_profile_summary(JNIEnv* env, jobject a, jobject, jobject) {
  return profile_text(env, a, engine_profile_summary);
}

jobject dispatch_profile_webjs(JNIEnv* env, jobject a, jobject, jobject) {
  const char* key = utf_chars(env, a);
  char* buf = static_cast<char*>(malloc(0x4000));
  int rc = -1;
  if (buf)
    rc = engine_profile_webjs(key, buf, 0x4000);
  release_utf(env, a, key);
  env->ExceptionClear();
  jobject result = nullptr;
  if (rc > 0)
    result = env->NewStringUTF(buf);
  free(buf);
  return result;
}

jobject dispatch_profile_websummary(JNIEnv* env, jobject a, jobject, jobject) {
  return profile_text(env, a, engine_profile_websummary);
}

}  // namespace

#ifndef XRDROID_VHOST
namespace {

// 0x7d0c0 case 20.  request = integer_arg(a); slot = 0x28adb0(request);
// slot > 0 -> activity = 0x258c30(env, slot); GetObjectClass; GetMethodID
// "onRequestPermissionsResult" "(I[Ljava/lang/String;[I)V";
// CallVoidMethod(activity, mid, request, b, c).
jobject dispatch_stub_permission_result(JNIEnv* env, jobject a, jobject b, jobject c) {
  jint request;
  if (!integer_arg(env, a, request)) return nullptr;
  if (!instance_arg(env, b, "[Ljava/lang/String;") || !instance_arg(env, c, "[I"))
    return nullptr;
  engine_stub_permission_result(env, request, b, c);
  return nullptr;
}

}  // namespace
#endif

namespace {

// 0x7d0c0 case 21.  Only debug.vdesk.* is visible; null value reads, non-null
// writes and returns "ok" or "ERR set(%d)".
jobject dispatch_prop(JNIEnv* env, jobject a, jobject b, jobject) {
  if (!a) return nullptr;
  const char* name = utf_chars(env, a);
  if (!name) {
    env->ExceptionClear();
    return nullptr;
  }
  jobject result = nullptr;
  if (strncmp(name, "debug.vdesk.", 12) == 0) {
    if (!b) {
      char value[0x5d] = {};
      int len = __system_property_get(name, value);
      result = env->NewStringUTF(len < 1 ? "" : value);
    } else {
      const char* value = utf_chars(env, b);
      int rc = -1;
      if (value)
        rc = __system_property_set(name, value);
      release_utf(env, b, value);
      char message[0x40];
      if (rc == 0)
        snprintf(message, sizeof(message), "ok");
      else
        snprintf(message, sizeof(message), "ERR set(%d)", rc);
      result = env->NewStringUTF(message);
    }
  } else {
    result = env->NewStringUTF("ERR 只允许 debug.vdesk.*");
  }
  release_utf(env, a, name);
  env->ExceptionClear();
  return result;
}

}  // namespace

#ifndef XRDROID_VHOST
namespace {

// 0x7d0c0 case 22.  startId = integer_arg(c); 0x2981c8(env, b, startId);
// when the host attach cached Integer.valueOf(int) (0x357b48 / 0x3585d8),
// return Integer.valueOf(2).
jobject dispatch_stub_svc_args(JNIEnv* env, jobject, jobject b, jobject c) {
  jint start_id;
  if (!integer_arg(env, c, start_id)) return nullptr;
  // nativeExc takes Object payloads. Only a null or Intent envelope can carry
  // TARGET_SERVICE_CLASS; invoking Intent accessors on another type must not
  // accept the call.
  if (b) {
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (!intent_cls) {
      env->ExceptionClear();
      return nullptr;
    }
    const bool is_intent = env->IsInstanceOf(b, intent_cls) == JNI_TRUE;
    env->DeleteLocalRef(intent_cls);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return nullptr;
    }
    if (!is_intent) return nullptr;
  }
  // 0x2969bc: resolve the four ActivityThread$H message codes and pass the
  // context into 0x2981c8 -> 0x26c00c service dispatch.
  const auto messages = service::resolve_service_message_context(env);
  submit_service(env, b, start_id, nullptr, nullptr, nullptr, &messages);
  // 0x2983d0(slot): arm the per-slot stop/exit monitor after dispatch.
  const int slot = engine_native_slot();
  if (slot > 0) service::start_stop_monitor(env);
  if (!g_svc_args_method) return nullptr;
  return env->CallStaticObjectMethod(g_svc_args_class, g_svc_args_method, jint(2));
}

}  // namespace
#endif

namespace {

// 0x7d0c0 case 23.  container = a; entry = b.  An empty entry calls
// 0x1d4314(container, out, err, 0x100); a non-empty entry calls
// 0x1d458c(container, entry, out, err, 0x100).  Output is a fixed 0x200 JSON
// object.
jobject dispatch_chromium_locate(JNIEnv* env, jobject a, jobject b, jobject) {
  const char* container = utf_chars(env, a);
  if (!container) return nullptr;
  const char* entry = utf_chars(env, b);
  char error[256] = {};
  uint64_t addresses[6] = {};
  int rc = 0;
  if (!entry || !*entry)
    rc = engine_locate_symbols(container, addresses, error, sizeof(error));
  else
    rc = engine_locate_symbols_from_apk(container, entry, addresses, error,
                                        sizeof(error));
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
  release_utf(env, a, container);
  release_utf(env, b, entry);
  env->ExceptionClear();
  jobject result = nullptr;
  if (payload) {
    result = env->NewStringUTF(payload);
    free(payload);
  }
  return result;
}

}  // namespace
}  // namespace desk

extern "C" JNIEXPORT jobject JNICALL
Java_com_sanbuff_virtual_VApp_nativeExc(JNIEnv* env, jclass, jint code,
                                        jobject a, jobject b, jobject c) {
  using namespace desk;
  switch (code) {
    case 1: return dispatch_app_init(env, a, b, c);
#ifndef XRDROID_VHOST
    case 13: return dispatch_stub_activity_result(env, a, b, c);
    case 14: return dispatch_stub_lifecycle(env, a, b, c);
    case 15: return dispatch_renderer_init(env, a, b, c);
    case 16: return dispatch_renderer_bind(env, a, b, c);
    case 20: return dispatch_stub_permission_result(env, a, b, c);
    case 22: return dispatch_stub_svc_args(env, a, b, c);
#endif
    case 17: return dispatch_profile_summary(env, a, b, c);
    case 18: return dispatch_profile_webjs(env, a, b, c);
    case 19: return dispatch_profile_websummary(env, a, b, c);
    case 21: return dispatch_prop(env, a, b, c);
    case 23: return dispatch_chromium_locate(env, a, b, c);
    default: return nullptr;
  }
}
