#include "context.h"
#include "service/framework.h"
#include <android/log.h>
#include <string>
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"

namespace desk {

using namespace host;

namespace {
// ActivityThread finishes ReceiverData only when the receiver still has its
// PendingResult. Transfer the actual object for the duration of onReceive.
// A null field on return means goAsync() handed completion to the guest.
bool deliver_broadcast(JNIEnv* env, jobject stub, jobject receiver, jobject context,
                       jobject intent, const char*& completion) {
  auto type = env->FindClass("android/content/BroadcastReceiver");
  if (!type || !stub || !receiver || !context || !intent ||
      env->IsSameObject(stub, receiver)) return false;
  auto callback = env->GetMethodID(type, "onReceive",
      "(Landroid/content/Context;Landroid/content/Intent;)V");
  if (!callback) return false;
  auto field = env->GetFieldID(type, "mPendingResult",
      "Landroid/content/BroadcastReceiver$PendingResult;");
  if (!field) return false;
  if (env->GetObjectField(receiver, field) || env->ExceptionCheck()) return false;
  auto pending = env->GetObjectField(stub, field);
  if (env->ExceptionCheck()) return false;
  if (pending) {
    env->SetObjectField(receiver, field, pending);
    if (env->ExceptionCheck()) return false;
    env->SetObjectField(stub, field, nullptr);
    if (env->ExceptionCheck()) return false;
  }
  env->CallVoidMethod(receiver, callback, context, intent);
  const bool failed = env->ExceptionCheck();
  if (failed) clear_exception(env, "onReceive");
  if (pending) {
    auto remaining = env->GetObjectField(receiver, field);
    if (env->ExceptionCheck()) return false;
    completion = remaining ? "framework" : "async";
    if (remaining) {
      // Return only this dispatch's result, even on a synchronous exception.
      env->SetObjectField(stub, field, pending);
      if (env->ExceptionCheck()) return false;
      env->SetObjectField(receiver, field, nullptr);
      if (env->ExceptionCheck()) return false;
    }
  }
  return !failed;
}

// Reuse the real ReceiverData, including its original finish token, ordered
// state and sender identity. Only the main looper may transfer ownership.
// No new PendingResult constructor or synthetic AMS completion is needed.
bool queue_receiver(JNIEnv* env, jobject stub, jobject context, jobject intent) {
  auto base = env->FindClass("android/content/BroadcastReceiver");
  auto pending = base ? env->GetFieldID(base, "mPendingResult",
      "Landroid/content/BroadcastReceiver$PendingResult;") : nullptr;
  auto data = pending ? env->GetObjectField(stub, pending) : nullptr;
  if (!data || env->ExceptionCheck()) return false;
  auto type = env->FindClass("android/app/ActivityThread$ReceiverData");
  if (!type || !env->IsInstanceOf(data, type)) return false;
  auto info = env->GetFieldID(type, "info", "Landroid/content/pm/ActivityInfo;");
  auto payload = info ? env->GetFieldID(type, "intent", "Landroid/content/Intent;") : nullptr;
  if (!payload) return false;
  auto original = env->GetObjectField(data, info);
  if (!original || env->ExceptionCheck()) return false;
  auto envelope = env->GetObjectField(data, payload);
  if (!envelope || env->ExceptionCheck()) return false;
  auto activity = env->FindClass("android/content/pm/ActivityInfo");
  auto copy = activity ? env->GetMethodID(activity, "<init>", "(Landroid/content/pm/ActivityInfo;)V") : nullptr;
  auto local = copy ? env->NewObject(activity, copy, original) : nullptr;
  if (!local || env->ExceptionCheck()) return false;
  auto message = env->FindClass("com/sanbuff/stub/StubReceiverBase$DeliveryIntent");
  auto ctor = message ? env->GetMethodID(message, "<init>",
      "(Landroid/content/Context;Landroid/content/Intent;Landroid/content/pm/ActivityInfo;)V") : nullptr;
  auto delivery = ctor ? env->NewObject(message, ctor, context, intent, local) : nullptr;
  if (!delivery || env->ExceptionCheck()) return false;
  env->SetObjectField(data, info, local);
  env->SetObjectField(data, payload, delivery);
  if (service::enqueue_receiver(env, data)) {
    env->SetObjectField(stub, pending, nullptr);
    return true;
  }
  if (env->ExceptionCheck()) clear_exception(env, "queue RECEIVER");
  env->SetObjectField(data, info, original);
  env->SetObjectField(data, payload, envelope);
  return false;
}

bool load_receiver_package(JNIEnv* env, jobject host_context, const char* pkg, const char* apk,
                           const char* native_dir, const char* process, char (&app_class)[256],
                           jobject& app_info, jobject& archive, jobject& loaded_apk) {
  jclass context_cls = env->FindClass("android/content/Context");
  jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
  jclass pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!context_cls || !pm_cls || !pkg_cls || !at_cls) {
    clear_exception(env, "receiver classes");
    return false;
  }
  jobject pm = call_obj(env, host_context, context_cls, "getPackageManager",
                        "()Landroid/content/pm/PackageManager;");
  jobject archive_app = nullptr;
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      // GET_ACTIVITIES|GET_PROVIDERS|GET_RECEIVERS|GET_SERVICES|GET_META_DATA
      archive = env->CallObjectMethod(pm, get_archive, jpath, jint(0x137 | 0x008 | 0x400));
      if (env->ExceptionCheck()) {
        clear_exception(env, "getPackageArchiveInfo");
        archive = nullptr;
      }
      if (jpath)
        env->DeleteLocalRef(jpath);
    } else {
      clear_exception(env, "getPackageArchiveInfo lookup");
    }
  }
  if (archive) {
    archive_app = get_obj_field(env, archive, pkg_cls, "applicationInfo",
                                "Landroid/content/pm/ApplicationInfo;");
  }
  if (!app_class[0] && archive_app) {
    jclass acls = env->GetObjectClass(archive_app);
    if (acls) {
      read_string_field(env, archive_app, acls, "className", app_class,
                        sizeof(app_class));
      env->DeleteLocalRef(acls);
    }
  }
  if (!app_class[0])
    snprintf(app_class, sizeof(app_class), "%s",
             g_app_class[0] ? g_app_class : "android.app.Application");

  app_info = make_application_info(env, host_context, archive_app,
                                           pkg, apk, native_dir, app_class);
  if (!app_info) {
    host_log("receiver: ApplicationInfo failed");
    return false;
  }
  // An uninstalled archive can have a null nativeLibraryDir. Give a cold
  // receiver the same non-null path and process identity as service CREATE.
  auto info_cls = env->GetObjectClass(app_info);
  if (!info_cls || !set_string_field(env, app_info, info_cls, "nativeLibraryDir", native_dir) ||
      !set_string_field(env, app_info, info_cls, "processName", process))
    return false;
  env->DeleteLocalRef(info_cls);
  jmethodID current = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current) {
    clear_exception(env, "currentActivityThread lookup");
    return false;
  }
  jobject at = env->CallStaticObjectMethod(at_cls, current);
  if (env->ExceptionCheck()) {
    clear_exception(env, "currentActivityThread");
    return false;
  }
  jobject compat = nullptr;
  {
    jclass compat_cls =
        env->FindClass("android/content/res/CompatibilityInfo");
    if (compat_cls) {
      jfieldID def = env->GetStaticFieldID(
          compat_cls, "DEFAULT_COMPATIBILITY_INFO",
          "Landroid/content/res/CompatibilityInfo;");
      if (def) {
        compat = env->GetStaticObjectField(compat_cls, def);
        if (env->ExceptionCheck()) {
          clear_exception(env, "DEFAULT_COMPATIBILITY_INFO");
          compat = nullptr;
        }
      }
      env->DeleteLocalRef(compat_cls);
    }
  }
  jmethodID get_pkg = env->GetMethodID(
      at_cls, "getPackageInfoNoCheck",
      "(Landroid/content/pm/ApplicationInfo;Landroid/content/res/CompatibilityInfo;)Landroid/app/LoadedApk;");
  if (get_pkg && at)
    loaded_apk = env->CallObjectMethod(at, get_pkg, app_info, compat);
  if (env->ExceptionCheck()) {
    clear_exception(env, "getPackageInfoNoCheck");
    return false;
  }
  if (!loaded_apk) {
    host_log("receiver: getPackageInfoNoCheck failed");
    return false;
  }
  return true;
}
}  // namespace

// Deliver a broadcast routed through StubReceiverRcvN/SvcN to the target
// receiver class inside the stub receiver process.  The target LoadedApk is
// built from TARGET_PACKAGE/TARGET_APK so the receiver runs against the
// target package resources, class loader and Application like the original
// Sanbuff receiver process.
bool target_host_dispatch_receiver(JNIEnv* env, jobject host_context,
                                   jstring receiver_name, jobject original_intent,
                                   jobject envelope, jobject stub) {
  if (!env || !host_context || !original_intent || !envelope || !stub)
    return false;
  patch_hidden_api_checks();
  engine_exempt_hidden_api(env);
  // 0x17ca9c uses the explicit class first and consults 0x17e794 only
  // when it is missing. Resolve once in this worker's manifest order.
  if (!receiver_name || !env->GetStringLength(receiver_name)) {
    auto action = jni_call_string(env, envelope, "getAction", "()Ljava/lang/String;");
    if (!action || env->ExceptionCheck()) return false;
    auto routes = env->FindClass("com/xrdroid/venture/XrStubRoutes");
    auto lookup = routes ? env->GetStaticMethodID(routes, "receiverForAction",
        "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;") : nullptr;
    if (!lookup) return false;
    receiver_name = static_cast<jstring>(
        env->CallStaticObjectMethod(routes, lookup, host_context, action));
    if (env->ExceptionCheck() || !receiver_name) return false;
  }
  char cls[512] = {};
  if (env->GetStringUTFLength(receiver_name) >= static_cast<jsize>(sizeof(cls)) ||
      !jni_copy_string(env, receiver_name, cls, sizeof(cls)) || !cls[0]) return false;
  char pkg[256] = {};
  char apk[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  intent_get_string_extra(env, envelope, "TARGET_PACKAGE", pkg, sizeof(pkg));
  intent_get_string_extra(env, envelope, "TARGET_APK", apk, sizeof(apk));
  intent_get_string_extra(env, envelope, "TARGET_NATIVE_DIR", native_dir,
                          sizeof(native_dir));
  intent_get_string_extra(env, envelope, "TARGET_APP_CLASS", app_class,
                          sizeof(app_class));
  if (!pkg[0] || !apk[0]) {
    host_log("receiver: missing target package/apk");
    return false;
  }
  if (cls[0] == '.') {
    if (strlen(pkg) + strlen(cls) >= sizeof(cls)) return false;
    receiver_name = env->NewStringUTF((std::string(pkg) + cls).c_str());
    if (!receiver_name || !jni_copy_string(env, receiver_name, cls, sizeof(cls))) return false;
  }
  // The factory and receiver must see the same explicit guest component.
  auto type = env->FindClass("android/content/Intent");
  auto set_class = type ? env->GetMethodID(type, "setClassName",
      "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;") : nullptr;
  auto package = set_class ? env->NewStringUTF(pkg) : nullptr;
  if (!package) return false;
  env->CallObjectMethod(original_intent, set_class, package, receiver_name);
  if (env->ExceptionCheck()) return false;
  if (access(apk, R_OK) != 0) {
    host_log("receiver: apk missing %s", apk);
    return false;
  }
  // Java has already validated the worker identity and configured the
  // session. Reconfiguring from a later broadcast would mutate a live guest.
  jobject loaded_apk = ready_worker_package(env);
  if (env->ExceptionCheck()) return false;

  char process[256] = {};
  intent_get_string_extra(env, envelope, "TARGET_GUEST_PROCESS", process, sizeof(process));
  if (!process[0]) snprintf(process, sizeof(process), "%s", pkg);
  jobject app_info = nullptr;
  jobject archive = nullptr;
  if (loaded_apk) {
    // Rebuilding from the archive resets processName to the package and
    // loses worker-specific data paths. Use the active LoadedApk's metadata.
    auto type = env->GetObjectClass(loaded_apk);
    if (!type) return false;
    app_info = call_obj(env, loaded_apk, type, "getApplicationInfo",
                        "()Landroid/content/pm/ApplicationInfo;");
    if (!app_info || env->ExceptionCheck()) return false;
    auto info_type = env->GetObjectClass(app_info);
    char actual_pkg[256], actual_process[256], actual_apk[1024];
    if (!info_type ||
        !read_string_field(env, app_info, info_type, "packageName", actual_pkg, sizeof(actual_pkg)) ||
        !read_string_field(env, app_info, info_type, "processName", actual_process, sizeof(actual_process)) ||
        !read_string_field(env, app_info, info_type, "sourceDir", actual_apk, sizeof(actual_apk)) ||
        strcmp(actual_pkg, pkg) || strcmp(actual_process, process) || strcmp(actual_apk, apk)) {
      host_log("receiver: worker metadata mismatch for %s", cls);
      return false;
    }
  } else if (!load_receiver_package(env, host_context, pkg, apk, native_dir, process,
                                    app_class, app_info, archive, loaded_apk)) {
    return false;
  }
  jclass loaded_cls = env->GetObjectClass(loaded_apk);
  jobject loader = call_obj(env, loaded_apk, loaded_cls, "getClassLoader",
                            "()Ljava/lang/ClassLoader;");
  jobject resources = call_obj(env, loaded_apk, loaded_cls, "getResources",
                               "()Landroid/content/res/Resources;");
  if (!loader || !resources) {
    host_log("receiver: loader/resources missing");
    return false;
  }
  jobject target_ctx = create_target_context(env, host_context, resources,
                                             loader, app_info, pkg);
  if (!target_ctx) {
    host_log("receiver: TargetContext failed");
    return false;
  }
  if (!prepare_target_application(env, loaded_apk, target_ctx, loader, app_class, archive, envelope))
    return false;
  bool queued = queue_receiver(env, stub, target_ctx, original_intent);
  if (env->ExceptionCheck()) clear_exception(env, "receiver enqueue");
  __android_log_print(queued ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "XrGame",
                      "Framework RECEIVER queued=%d class=%s", int(queued), cls);
  return queued;
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubReceiverBase_deliverGuest(JNIEnv* env, jclass, jobject stub,
    jobject target_ctx, jobject loader, jstring name, jobject original_intent) {
  char cls[512] = {};
  if (!jni_copy_string(env, name, cls, sizeof(cls))) return;
  auto loaded_apk = ready_worker_package(env);
  if (!loaded_apk || env->ExceptionCheck()) return;
  jobject receiver = instantiate_component(env, loaded_apk, loader, cls, original_intent, true);
  if (!receiver) {
    host_log("receiver: instantiate failed %s", cls);
    return;
  }
  const char* completion = "none";
  bool ok = deliver_broadcast(env, stub, receiver, target_ctx, original_intent, completion);
  if (env->ExceptionCheck()) clear_exception(env, "receiver result transfer");
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Receiver callback delivered=%d completion=%s class=%s",
                      int(ok), completion, cls);
}

}  // namespace desk

// Preserve the system result and the caller's original Intent. A final
// receiver may itself call goAsync(), in which case it owns completion.
extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrStubContext_deliverOrderedResult(
    JNIEnv* env, jobject context, jobject bridge, jobject target, jobject source) {
  const char* completion = "none";
  bool delivered = desk::deliver_broadcast(env, bridge, target, context, source, completion);
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Receiver result delivered=%d completion=%s",
                      int(delivered), completion);
}

// Only a fresh, private holder receives this reference. Reattaching it to
// the original stub could race ActivityThread's finish check after goAsync.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubReceiverBase_attachResult(JNIEnv* env, jclass, jobject holder,
                                                    jobject result) {
  if (!holder || !result) return JNI_FALSE;
  auto type = env->FindClass("android/content/BroadcastReceiver");
  if (!type) return JNI_FALSE;
  auto field = env->GetFieldID(type, "mPendingResult",
      "Landroid/content/BroadcastReceiver$PendingResult;");
  if (!field || env->GetObjectField(holder, field) || env->ExceptionCheck()) return JNI_FALSE;
  env->SetObjectField(holder, field, result);
  return env->ExceptionCheck() ? JNI_FALSE : JNI_TRUE;
}
