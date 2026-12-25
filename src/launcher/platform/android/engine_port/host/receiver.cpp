#include "binder_identity.h"
#include "context.h"
#include "receiver.h"
#include "receiver_worker.h"
#include <android/api-level.h>
#include "framework/application_thread.h"
#include "../service/framework.h"
#include <android/log.h>
#include <string>
#include <utility>
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"

namespace desk {

using namespace host;

namespace {
// ReceiverDispatcher selected the bridge class loader. Restore the actual
// receiver's loader before either lazy parcel can be read or handed to goAsync.
bool prepare_receiver_extras(JNIEnv* env, jobject receiver, jobject intent, jobject pending) {
  auto klass = env->FindClass("java/lang/Class");
  auto get_loader = klass ? env->GetMethodID(klass, "getClassLoader", "()Ljava/lang/ClassLoader;") : nullptr;
  if (!get_loader) return false;
  jvalue loader[1]{};
  loader[0].l = env->CallObjectMethod(env->GetObjectClass(receiver), get_loader);
  if (env->ExceptionCheck()) return false;
  constexpr auto signature = "(Ljava/lang/ClassLoader;)V";
  if (!call_void(env, intent, env->GetObjectClass(intent), "setExtrasClassLoader", signature, loader))
    return false;
  if (!pending) return true;
  auto field = env->GetFieldID(env->GetObjectClass(pending), "mResultExtras", "Landroid/os/Bundle;");
  if (!field) return false;
  auto extras = env->GetObjectField(pending, field);
  if (env->ExceptionCheck()) return false;
  return !extras || call_void(env, extras, env->GetObjectClass(extras), "setClassLoader", signature, loader);
}

// ActivityThread finishes ReceiverData only when the receiver still has its
// PendingResult. Transfer the actual object for the duration of onReceive.
// A null field on return means goAsync() handed completion to the guest.
bool deliver_broadcast(JNIEnv* env, jobject stub, jobject receiver, jobject context,
                       jobject intent, const char*& completion, bool propagate = false,
                       jobject continuation = nullptr) {
  auto type = env->FindClass("android/content/BroadcastReceiver");
  if (!type || !stub || !receiver || !context || !intent ||
      env->IsSameObject(stub, receiver)) return false;
  auto callback = env->GetMethodID(type, "onReceive",
      "(Landroid/content/Context;Landroid/content/Intent;)V");
  if (!callback) return false;
  auto field = env->GetFieldID(type, "mPendingResult",
      "Landroid/content/BroadcastReceiver$PendingResult;");
  if (!field) return false;
  // Ordered result chains may re-enter the same result receiver from inside
  // its previous onReceive (each step sends the next broadcast). Preserve the
  // outer PendingResult and restore it after the nested call.
  auto previous = env->GetObjectField(receiver, field);
  if (env->ExceptionCheck()) return false;
  auto pending = env->GetObjectField(stub, field);
  if (env->ExceptionCheck() || !prepare_receiver_extras(env, receiver, intent, pending)) {
    if (previous) env->DeleteLocalRef(previous);
    return false;
  }
  if (pending) {
    // An ordered registered receiver can transfer this result to another
    // thread via goAsync(). Bind the continuation before invoking guest code.
    if (continuation) {
      auto attach = env->GetMethodID(env->GetObjectClass(continuation), "attach", "(Ljava/lang/Object;)V");
      if (!attach) return false;
      env->CallVoidMethod(continuation, attach, pending);
      if (env->ExceptionCheck()) return false;
    }
    env->SetObjectField(receiver, field, pending);
    if (env->ExceptionCheck()) return false;
    env->SetObjectField(stub, field, nullptr);
    if (env->ExceptionCheck()) return false;
  }
  env->CallVoidMethod(receiver, callback, context, intent);
  const bool failed = env->ExceptionCheck();
  auto error = failed && propagate ? env->ExceptionOccurred() : nullptr;
  if (error) env->ExceptionClear();
  else if (failed) clear_exception(env, "onReceive");
  if (pending) {
    auto remaining = env->GetObjectField(receiver, field);
    if (env->ExceptionCheck()) return false;
    completion = remaining ? "framework" : "async";
    if (remaining) {
      // Return only this dispatch's result, even on a synchronous exception.
      env->SetObjectField(stub, field, pending);
      if (env->ExceptionCheck()) return false;
      env->SetObjectField(receiver, field, previous);
      if (env->ExceptionCheck()) return false;
    }
  }
  if (previous) env->DeleteLocalRef(previous);
  if (error) env->Throw(error);
  return !failed;
}

// 0x1948e0 -> 0x193f80. Only Framework objects reach this callback.
// Android creates ReceiverData and posts handleReceiver to its main looper.
bool enqueue_receiver(JNIEnv* env, jobject thread, jobject pending, jobject intent, jobject activity) {
  auto at = env->GetObjectClass(thread);
  if (!at) return false;
  auto type = env->FindClass("android/content/BroadcastReceiver$PendingResult");
  if (!type) return false;
  auto code = env->GetFieldID(type, "mResultCode", "I");
  auto data = code ? env->GetFieldID(type, "mResultData", "Ljava/lang/String;") : nullptr;
  auto extras = data ? env->GetFieldID(type, "mResultExtras", "Landroid/os/Bundle;") : nullptr;
  auto ordered = extras ? env->GetFieldID(type, "mOrderedHint", "Z") : nullptr;
  auto user = ordered ? env->GetFieldID(type, "mSendingUser", "I") : nullptr;
  if (!user) return false;
  framework::ScheduleArgs args{};
  framework::ReceiverArgs result{};
  args.intent = intent;
  args.activity_info = activity;
  args.bundle = env->GetObjectField(pending, extras);
  args.flag = env->GetBooleanField(pending, ordered);
  args.ints[0] = env->GetIntField(pending, code);
  args.ints[1] = env->GetIntField(pending, user);
  args.ints[3] = -1;
  args.int_count = 4;
  result.data = env->GetObjectField(pending, data);
  if (env->ExceptionCheck()) return false;
  auto assume = env->GetFieldID(type, "mAssumeDeliveredHint", "Z");
  if (!assume) {
    env->ExceptionClear();  // older scheduleReceiver has no sender metadata
  } else {
    auto uid = env->GetFieldID(type, "mSentFromUid", "I");
    auto sender = uid ? env->GetFieldID(type, "mSentFromPackage", "Ljava/lang/String;") : nullptr;
    if (!sender) return false;
    result.assume_delivered = env->GetBooleanField(pending, assume);
    args.ints[3] = env->GetIntField(pending, uid);
    result.sender = env->GetObjectField(pending, sender);
  }
  auto compat_type = env->FindClass("android/content/res/CompatibilityInfo");
  auto def = compat_type ? env->GetStaticFieldID(compat_type, "DEFAULT_COMPATIBILITY_INFO",
      "Landroid/content/res/CompatibilityInfo;") : nullptr;
  auto compat = def ? env->GetStaticObjectField(compat_type, def) : nullptr;
  if (!compat || env->ExceptionCheck()) return false;
  // Bind every private Intent copy to the validated receiver, including
  // continuations resumed from goAsync. Never mutate the sender's filter.
  auto info = env->GetObjectClass(activity);
  auto package = get_obj_field(env, activity, info, "packageName", "Ljava/lang/String;");
  auto name = get_obj_field(env, activity, info, "name", "Ljava/lang/String;");
  if (!package || !name) return false;
  auto component = env->FindClass("android/content/ComponentName");
  auto ctor = component ? env->GetMethodID(component, "<init>",
      "(Ljava/lang/String;Ljava/lang/String;)V") : nullptr;
  auto target = ctor ? env->NewObject(component, ctor, package, name) : nullptr;
  if (!target) return false;
  auto intent_type = env->FindClass("android/content/Intent");
  auto set = intent_type ? env->GetMethodID(intent_type, "setComponent",
      "(Landroid/content/ComponentName;)Landroid/content/Intent;") : nullptr;
  if (!set) return false;
  env->CallObjectMethod(intent, set, target);
  if (env->ExceptionCheck()) return false;
  auto status = framework::schedule(env, thread, at, "scheduleReceiver", args, compat, &result);
  if (status == framework::ScheduleResult::queued) return true;
  if (status == framework::ScheduleResult::threw) return false;
  // 0x2969bc RECEIVER code: direct ReceiverData + ActivityThread$H message
  // when scheduleReceiver is unavailable on this release.
  if (env->PushLocalFrame(32) != JNI_OK) return false;
  jclass rd_cls = env->FindClass("android/app/ActivityThread$ReceiverData");
  jmethodID rd_ctor = rd_cls ? env->GetMethodID(rd_cls, "<init>", "()V") : nullptr;
  jobject rd = rd_ctor ? env->NewObject(rd_cls, rd_ctor) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); rd = nullptr; }
  bool ready = rd != nullptr;
  auto set_obj = [&](const char* name, const char* sig, jobject value) {
    if (!ready || !value) return;
    jfieldID field = env->GetFieldID(rd_cls, name, sig);
    if (!field || env->ExceptionCheck()) { env->ExceptionClear(); return; }
    env->SetObjectField(rd, field, value);
    if (env->ExceptionCheck()) { env->ExceptionClear(); ready = false; }
  };
  auto set_int = [&](const char* name, jint value) {
    if (!ready) return;
    jfieldID field = env->GetFieldID(rd_cls, name, "I");
    if (!field || env->ExceptionCheck()) { env->ExceptionClear(); return; }
    env->SetIntField(rd, field, value);
    if (env->ExceptionCheck()) { env->ExceptionClear(); ready = false; }
  };
  auto set_bool = [&](const char* name, jboolean value) {
    if (!ready) return;
    jfieldID field = env->GetFieldID(rd_cls, name, "Z");
    if (!field || env->ExceptionCheck()) { env->ExceptionClear(); return; }
    env->SetBooleanField(rd, field, value);
    if (env->ExceptionCheck()) { env->ExceptionClear(); ready = false; }
  };
  if (ready) {
    set_obj("intent", "Landroid/content/Intent;", intent);
    set_obj("info", "Landroid/content/pm/ActivityInfo;", activity);
    set_obj("compatInfo", "Landroid/content/res/CompatibilityInfo;", compat);
    set_int("resultCode", args.ints[0]);
    set_obj("resultData", "Ljava/lang/String;", result.data);
    set_obj("resultExtras", "Landroid/os/Bundle;", args.bundle);
    set_bool("ordered", args.flag ? JNI_TRUE : JNI_FALSE);
    set_int("user", args.ints[1]);
    set_int("sendingUid", args.ints[3]);
    set_obj("sentFromPackage", "Ljava/lang/String;", result.sender);
  }
  const auto messages = service::resolve_service_message_context(env);
  bool queued = ready &&
      service::send_activity_thread_message(env, thread, at, messages.receiver, rd);
  if (env->ExceptionCheck()) { env->ExceptionClear(); queued = false; }
  env->PopLocalFrame(nullptr);
  return queued;
}

// Keep guest class loading and the initial Handler observer installation
// on the owning thread. No caller-local reference may reach XRReceiver.
// ELF 0x190308 clears the JNI exception after each optional package
// lookup. A missing manager or failed query still has an Application path.
jobject lookup_receiver_application(JNIEnv* env, jobject owner, jobject app_info) {
  auto context = env->FindClass("android/content/Context");
  if (!context) return nullptr;
  auto manager = call_obj(env, owner, context, "getPackageManager",
                          "()Landroid/content/pm/PackageManager;");
  if (manager) {
    auto type = env->GetObjectClass(app_info);
    if (!type) return nullptr;
    jvalue args[2]{};
    args[0].l = get_obj_field(env, app_info, type, "packageName", "Ljava/lang/String;");
    auto pm = env->FindClass("android/content/pm/PackageManager");
    if (!pm) return nullptr;
    if (args[0].l) {
      auto selected = call_obj(env, manager, pm, "getApplicationInfo",
                               "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;", args);
      if (selected) return selected;
    }
  }
  return call_obj(env, owner, context, "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
}

// ELF 0x190308 builds a fresh ActivityInfo. The process identity stays on
// the LoadedApk, while the receiver descriptor uses the package as process.
jobject receiver_info(JNIEnv* env, jclass runtime, jobject owner, jobject app_info, jstring name) {
  if (!name) return nullptr;
  auto selected = lookup_receiver_application(env, owner, app_info);
  if (!selected || env->ExceptionCheck()) return nullptr;
  auto copy = env->GetStaticMethodID(runtime, "copyReceiverApplication",
      "(Landroid/content/pm/ApplicationInfo;Landroid/content/pm/ApplicationInfo;)"
      "Landroid/content/pm/ApplicationInfo;");
  if (!copy) return nullptr;
  auto delivery = env->CallStaticObjectMethod(runtime, copy, selected, app_info);
  if (env->ExceptionCheck() || !delivery || env->IsSameObject(delivery, app_info)) return nullptr;
  auto app_type = env->GetObjectClass(delivery);
  auto flags = app_type ? env->GetFieldID(app_type, "flags", "I") : nullptr;
  if (!flags) return nullptr;
  jint value = env->GetIntField(delivery, flags);
  if (env->ExceptionCheck()) return nullptr;
  env->SetIntField(delivery, flags, value | 0x20000000);
  if (env->ExceptionCheck()) return nullptr;
  auto package = get_obj_field(env, delivery, app_type, "packageName", "Ljava/lang/String;");
  if (!package) return nullptr;
  auto type = env->FindClass("android/content/pm/ActivityInfo");
  auto ctor = type ? env->GetMethodID(type, "<init>", "()V") : nullptr;
  auto info = ctor ? env->NewObject(type, ctor) : nullptr;
  constexpr auto string_sig = "Ljava/lang/String;";
  if (!info || !set_int_field(env, info, type, "flags", 0x200) ||
      !set_obj_field(env, info, type, "packageName", string_sig, package) ||
      !set_obj_field(env, info, type, "processName", string_sig, package) ||
      !set_obj_field(env, info, type, "name", string_sig, name) ||
      !set_obj_field(env, info, type, "applicationInfo", "Landroid/content/pm/ApplicationInfo;", delivery))
    return nullptr;
  return info;
}

bool schedule_receiver(JNIEnv* env, jobject pending, jobject app, jobject app_info,
                       jstring name, jobject intent, jobjectArray remaining, jstring abort_key) {
  auto at = env->FindClass("android/app/ActivityThread");
  auto current = at ? env->GetStaticMethodID(at, "currentActivityThread",
      "()Landroid/app/ActivityThread;") : nullptr;
  auto thread = current ? env->CallStaticObjectMethod(at, current) : nullptr;
  if (!thread || env->ExceptionCheck()) return false;
  auto type = env->FindClass("android/content/BroadcastReceiver$PendingResult");
  auto ordered = type ? env->GetFieldID(type, "mOrderedHint", "Z") : nullptr;
  if (!ordered) return false;
  bool chain = (remaining || abort_key) && env->GetBooleanField(pending, ordered);
  if (env->ExceptionCheck()) return false;
  auto runtime = env->FindClass("com/xrdroid/venture/XrStubRuntime");
  auto prepare = runtime ? env->GetStaticMethodID(runtime, "prepareReceiverInfo",
      "(Ljava/lang/Object;Landroid/app/Application;"
      "Landroid/content/pm/ApplicationInfo;Landroid/content/pm/ActivityInfo;"
      "Landroid/content/Intent;[Ljava/lang/String;Ljava/lang/String;)Z") : nullptr;
  auto cancel = prepare ? env->GetStaticMethodID(runtime, "cancelReceiverInfo",
      "(Landroid/content/pm/ActivityInfo;)V") : nullptr;
  if (!cancel) return false;
  auto owner = ready_worker_application(env, app_info);
  if (!owner || (app && !env->IsSameObject(app, owner))) {
    host_log("receiver: stale worker application");
    return false;
  }
  auto activity = receiver_info(env, runtime, owner, app_info, name);
  // PackageManager can re-enter guest code before we publish the delivery.
  if (!activity || env->ExceptionCheck() || !ready_worker_application(env, app_info)) return false;
  auto prepared = env->CallStaticBooleanMethod(runtime, prepare, thread, owner, app_info, activity,
                                                intent, chain ? remaining : nullptr,
                                                chain ? abort_key : nullptr);
  if (env->ExceptionCheck() || !prepared) return false;
  auto at_ref = env->NewGlobalRef(thread);
  auto pending_ref = at_ref ? env->NewGlobalRef(pending) : nullptr;
  auto intent_ref = pending_ref ? env->NewGlobalRef(intent) : nullptr;
  auto info_ref = intent_ref ? env->NewGlobalRef(activity) : nullptr;
  bool queued = false;
  if (info_ref) {
    run_receiver_job(env, [&](JNIEnv* worker) {
      queued = enqueue_receiver(worker, at_ref, pending_ref, intent_ref, info_ref);
    });
  }
  env->DeleteGlobalRef(info_ref);
  env->DeleteGlobalRef(intent_ref);
  env->DeleteGlobalRef(pending_ref);
  env->DeleteGlobalRef(at_ref);
  if (!queued) {
    // No ReceiverData will consume this registration. Preserve a scheduler
    // exception for the original caller while dropping the exact row.
    auto failure = env->ExceptionOccurred();
    if (failure) env->ExceptionClear();
    env->CallStaticVoidMethod(runtime, cancel, activity);
    if (failure) {
      if (env->ExceptionCheck()) env->ExceptionClear();
      env->Throw(failure);
      env->DeleteLocalRef(failure);
    }
  }
  return queued;
}

bool load_receiver_package(JNIEnv* env, jobject host_context, const char* pkg, const char* apk,
                           const char* native_dir, const char* process, char (&app_class)[256],
                           jobject& app_info, jobject& archive) {
  jclass context_cls = env->FindClass("android/content/Context");
  jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
  jclass pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  if (!context_cls || !pm_cls || !pkg_cls) {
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

  app_info = make_application_info(env, archive_app, pkg, apk, native_dir, app_class);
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
  return true;
}
}  // namespace

// NC1 0x1a6728 -> 0x1af380 with 0x183e68 fallback.
//
// 0x2af380 registers every matching receiver row through
// LoadedApk.getReceiverDispatcher + an IActivityManager.registerReceiver
// binder transaction whose parcel starts with the caller IApplicationThread,
// the string "com.vdesk", the IIntentReceiver binder, the IntentFilter typed
// object, a null permission and zero userId/flags (0x2b0488). On this device
// the Framework interface proxy emits that exact AIDL transaction; the call
// is resolved dynamically so the device's own registerReceiver signature is
// used. 0x283e68 is only attempted when 0x2af380 returned -1 (cache missing).
namespace {

// 0x2ac8fc: ServiceManager.getService("activity") -> IActivityManager proxy.
bool activity_manager_interface(JNIEnv* env, jobject* out) {
  *out = nullptr;
  if (!env) return false;
  auto sm = env->FindClass("android/os/ServiceManager");
  auto get_service = sm
      ? env->GetStaticMethodID(sm, "getService", "(Ljava/lang/String;)Landroid/os/IBinder;")
      : nullptr;
  jobject binder = nullptr;
  if (get_service) {
    auto name = env->NewStringUTF("activity");
    if (name) {
      binder = env->CallStaticObjectMethod(sm, get_service, name);
      env->DeleteLocalRef(name);
    }
  }
  if (env->ExceptionCheck()) { env->ExceptionClear(); binder = nullptr; }
  if (sm) env->DeleteLocalRef(sm);
  if (!binder) return false;
  auto stub = env->FindClass("android/app/IActivityManager$Stub");
  auto as_interface = stub
      ? env->GetStaticMethodID(stub, "asInterface",
                               "(Landroid/os/IBinder;)Landroid/app/IActivityManager;")
      : nullptr;
  jobject manager =
      as_interface ? env->CallStaticObjectMethod(stub, as_interface, binder) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); manager = nullptr; }
  if (stub) env->DeleteLocalRef(stub);
  env->DeleteLocalRef(binder);
  *out = manager;
  return manager != nullptr;
}

// 0x2b0488 parcel contents: IApplicationThread caller, "com.vdesk",
// IIntentReceiver receiver, IntentFilter filter, null permission, userId 0,
// flags 0. Match the runtime IActivityManager.registerReceiver overload and
// invoke it; extra trailing parameters (featureId string, flags, etc.) are
// filled with null / 0 / false.
bool transact_register_receiver(JNIEnv* env, jobject manager, jobject app_thread,
                                jobject receiver_binder, jobject filter) {
  if (!env || !manager || !app_thread || !receiver_binder || !filter) return false;
  auto cls = env->GetObjectClass(manager);
  auto class_cls = env->FindClass("java/lang/Class");
  auto method_cls = env->FindClass("java/lang/reflect/Method");
  auto object_cls = env->FindClass("java/lang/Object");
  if (!cls || !class_cls || !method_cls || !object_cls) {
    clear_exception(env, "registerReceiver reflection");
    return false;
  }
  auto get_methods = env->GetMethodID(cls, "getMethods", "()[Ljava/lang/reflect/Method;");
  auto get_name = env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
  auto get_params = env->GetMethodID(method_cls, "getParameterTypes", "()[Ljava/lang/Class;");
  auto invoke = env->GetMethodID(method_cls, "invoke",
      "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
  auto class_name = env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
  if (env->ExceptionCheck()) env->ExceptionClear();
  auto methods = (get_methods && get_name && get_params && invoke && class_name)
      ? static_cast<jobjectArray>(env->CallObjectMethod(manager, get_methods)) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); methods = nullptr; }
  bool called = false;
  const jsize method_count = methods ? env->GetArrayLength(methods) : 0;
  for (jsize m = 0; m < method_count && !called; ++m) {
    auto method = env->GetObjectArrayElement(methods, m);
    if (!method) { if (env->ExceptionCheck()) env->ExceptionClear(); continue; }
    auto name = static_cast<jstring>(env->CallObjectMethod(method, get_name));
    bool match = false;
    if (name && !env->ExceptionCheck()) {
      const char* text = env->GetStringUTFChars(name, nullptr);
      match = text && strcmp(text, "registerReceiver") == 0;
      if (text) env->ReleaseStringUTFChars(name, text);
    }
    if (name) env->DeleteLocalRef(name);
    if (env->ExceptionCheck()) { env->ExceptionClear(); env->DeleteLocalRef(method); continue; }
    if (!match) { env->DeleteLocalRef(method); continue; }
    auto params = static_cast<jobjectArray>(env->CallObjectMethod(method, get_params));
    if (env->ExceptionCheck()) { env->ExceptionClear(); params = nullptr; }
    const jsize argc = params ? env->GetArrayLength(params) : 0;
    auto args = (argc >= 6 && argc <= 16)
        ? env->NewObjectArray(argc, object_cls, nullptr) : nullptr;
    bool ok = args != nullptr;
    int threads = 0, receivers = 0, filters = 0, strings = 0;
    for (jsize i = 0; ok && i < argc; ++i) {
      auto param = env->GetObjectArrayElement(params, i);
      auto type = param
          ? static_cast<jstring>(env->CallObjectMethod(param, class_name)) : nullptr;
      char type_name[128] = {};
      if (type && !env->ExceptionCheck()) {
        const char* text = env->GetStringUTFChars(type, nullptr);
        if (text) {
          snprintf(type_name, sizeof(type_name), "%s", text);
          env->ReleaseStringUTFChars(type, text);
        }
      }
      if (env->ExceptionCheck()) { env->ExceptionClear(); ok = false; }
      if (type) env->DeleteLocalRef(type);
      if (param) env->DeleteLocalRef(param);
      if (!ok) break;
      jobject value = nullptr;
      bool temporary = false;
      if (!strcmp(type_name, "android.app.IApplicationThread")) {
        value = app_thread;
        ++threads;
      } else if (!strcmp(type_name, "android.content.IIntentReceiver")) {
        value = receiver_binder;
        ++receivers;
      } else if (!strcmp(type_name, "android.content.IntentFilter")) {
        value = filter;
        ++filters;
      } else if (!strcmp(type_name, "java.lang.String")) {
        // callingPackage = "com.vdesk"; permission and callingFeatureId null.
        if (strings++ == 0) {
          value = env->NewStringUTF("com.vdesk");
          temporary = true;
        }
      } else if (!strcmp(type_name, "int")) {
        value = box_int(env, 0);
        temporary = true;
      } else if (!strcmp(type_name, "boolean")) {
        value = box_bool(env, JNI_FALSE);
        temporary = true;
      } else if (!strcmp(type_name, "long")) {
        value = box_long(env, 0);
        temporary = true;
      } else {
        ok = false;
      }
      if (ok && value) env->SetObjectArrayElement(args, i, value);
      if (temporary && value) env->DeleteLocalRef(value);
    }
    if (ok && threads == 1 && receivers == 1 && filters == 1 && strings >= 1) {
      env->CallObjectMethod(method, invoke, manager, args);
      if (env->ExceptionCheck()) env->ExceptionClear();
      else called = true;
    }
    if (args) env->DeleteLocalRef(args);
    if (params) env->DeleteLocalRef(params);
    env->DeleteLocalRef(method);
  }
  if (methods) env->DeleteLocalRef(methods);
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(class_cls);
  env->DeleteLocalRef(method_cls);
  env->DeleteLocalRef(object_cls);
  return called;
}

// 0x2af380. Returns the number of rows registered, 0 when no row matched, or
// -1 when the cached members (0x2b00b4: getReceiverDispatcher,
// getApplicationThread, mInstrumentation, mPackageInfo) or the main Handler
// (0x2b0220) or the activity service (0x2ac8fc) are unavailable.
int register_receivers_activity_manager(JNIEnv* env, jobject app, const char* process,
                                        const service::ReceiverRows& rows,
                                        service::ReceiverRows& registered) {
  if (!env || !app || !process || !*process) return -1;
  if (rows.empty()) return 0;
  auto get_receiver = framework_get_method(env, "android/app/LoadedApk",
      "getReceiverDispatcher",
      "(Landroid/content/BroadcastReceiver;Landroid/content/Context;Landroid/os/Handler;"
      "Landroid/app/Instrumentation;Z)Landroid/content/IIntentReceiver;", false);
  auto at_cls = env->FindClass("android/app/ActivityThread");
  auto m_instrumentation = framework_get_field(env, "android/app/ActivityThread",
      "mInstrumentation", "Landroid/app/Instrumentation;", false);
  auto m_package_info = framework_get_field(env, "android/app/ContextImpl",
      "mPackageInfo", "Landroid/app/LoadedApk;", false);
  if (!get_receiver || !at_cls || !m_instrumentation || !m_package_info) {
    clear_exception(env, "receiver registration caches");
    if (at_cls) env->DeleteLocalRef(at_cls);
    return -1;
  }
  auto looper_cls = env->FindClass("android/os/Looper");
  auto handler_cls = env->FindClass("android/os/Handler");
  auto get_main_looper = looper_cls
      ? env->GetStaticMethodID(looper_cls, "getMainLooper", "()Landroid/os/Looper;")
      : nullptr;
  auto handler_ctor = handler_cls
      ? env->GetMethodID(handler_cls, "<init>", "(Landroid/os/Looper;)V") : nullptr;
  auto main_looper = get_main_looper
      ? env->CallStaticObjectMethod(looper_cls, get_main_looper) : nullptr;
  auto handler = (main_looper && handler_ctor)
      ? env->NewObject(handler_cls, handler_ctor, main_looper) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); handler = nullptr; }
  if (main_looper) env->DeleteLocalRef(main_looper);
  if (looper_cls) env->DeleteLocalRef(looper_cls);
  if (handler_cls) env->DeleteLocalRef(handler_cls);

  jobject manager = nullptr;
  bool ready = handler && activity_manager_interface(env, &manager);

  auto filter_cls = env->FindClass("android/content/IntentFilter");
  auto receiver_cls = env->FindClass("com/sanbuff/stub/StubReceiverBase");
  auto filter_ctor = filter_cls ? env->GetMethodID(filter_cls, "<init>", "()V") : nullptr;
  auto add_action = filter_cls
      ? env->GetMethodID(filter_cls, "addAction", "(Ljava/lang/String;)V") : nullptr;
  auto receiver_ctor = receiver_cls
      ? env->GetMethodID(receiver_cls, "<init>", "()V") : nullptr;
  ready = ready && filter_ctor && add_action && receiver_ctor;

  auto current = env->GetStaticMethodID(at_cls, "currentActivityThread",
                                        "()Landroid/app/ActivityThread;");
  auto thread = (ready && current)
      ? env->CallStaticObjectMethod(at_cls, current) : nullptr;
  auto app_thread = thread ? framework::application_thread(env, thread, at_cls) : nullptr;
  auto instrumentation = (thread && app_thread && m_instrumentation)
      ? env->GetObjectField(thread, m_instrumentation) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); instrumentation = nullptr; }
  ready = ready && app_thread && instrumentation;

  // ContextWrapper.getBaseContext() hops (at most 8), then
  // ContextImpl.mPackageInfo holds the LoadedApk.
  auto wrapper_cls = env->FindClass("android/content/ContextWrapper");
  auto get_base = wrapper_cls
      ? env->GetMethodID(wrapper_cls, "getBaseContext", "()Landroid/content/Context;")
      : nullptr;
  jobject base_context = ready ? env->NewLocalRef(app) : nullptr;
  for (int depth = 0; ready && base_context && wrapper_cls && get_base && depth < 8 &&
                      env->IsInstanceOf(base_context, wrapper_cls) == JNI_TRUE; ++depth) {
    auto parent = env->CallObjectMethod(base_context, get_base);
    if (env->ExceptionCheck()) { env->ExceptionClear(); parent = nullptr; }
    if (!parent) break;
    env->DeleteLocalRef(base_context);
    base_context = parent;
  }
  auto package_info = (ready && base_context)
      ? env->GetObjectField(base_context, m_package_info) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); package_info = nullptr; }
  ready = ready && package_info;

  int count = 0;
  if (ready) {
    for (const auto& row : rows) {
      if (!row.name[0] || !row.actions[0][0] ||
          !memchr(row.name, 0, sizeof(row.name))) continue;
      if (env->PushLocalFrame(64) < 0) break;
      auto filter = env->NewObject(filter_cls, filter_ctor);
      bool actions_ok = filter != nullptr;
      for (const auto& action : row.actions) {
        if (!action[0] || !memchr(action, 0, sizeof(action))) break;
        auto jaction = env->NewStringUTF(action);
        if (!jaction) { actions_ok = false; break; }
        env->CallVoidMethod(filter, add_action, jaction);
        env->DeleteLocalRef(jaction);
        if (env->ExceptionCheck()) { actions_ok = false; break; }
      }
      auto receiver = actions_ok ? env->NewObject(receiver_cls, receiver_ctor) : nullptr;
      jobject iintent = nullptr;
      if (receiver) {
        jvalue call[5]{};
        call[0].l = receiver;
        call[1].l = app;
        call[2].l = handler;
        call[3].l = instrumentation;
        call[4].z = JNI_TRUE;
        iintent = env->CallObjectMethodA(package_info, get_receiver, call);
        if (env->ExceptionCheck()) { env->ExceptionClear(); iintent = nullptr; }
      }
      if (iintent && transact_register_receiver(env, manager, app_thread, iintent, filter)) {
        ++count;
        registered.push_back(row);
      } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
      }
      env->PopLocalFrame(nullptr);
    }
  }
  if (manager) env->DeleteLocalRef(manager);
  if (package_info) env->DeleteLocalRef(package_info);
  if (base_context) env->DeleteLocalRef(base_context);
  if (wrapper_cls) env->DeleteLocalRef(wrapper_cls);
  if (instrumentation) env->DeleteLocalRef(instrumentation);
  if (app_thread) env->DeleteLocalRef(app_thread);
  if (thread) env->DeleteLocalRef(thread);
  if (receiver_cls) env->DeleteLocalRef(receiver_cls);
  if (filter_cls) env->DeleteLocalRef(filter_cls);
  if (handler) env->DeleteLocalRef(handler);
  env->DeleteLocalRef(at_cls);
  if (env->ExceptionCheck()) env->ExceptionClear();
  return ready ? count : -1;
}

// 0x283e68 fallback: only used when 0x2af380 returns -1. A process name is
// registered at most once (four-entry table); each matching row creates an
// IntentFilter with the row actions and a StubReceiverBase, then calls the
// two-argument Context.registerReceiver(receiver, filter).
int register_receivers_fallback(JNIEnv* env, jobject app, const char* process,
                                const service::ReceiverRows& rows,
                                service::ReceiverRows& registered) {
  static char fallback_processes[4][256] = {};
  static int fallback_count = 0;
  if (!env || !app || !process || !*process) return 0;
  for (int i = 0; i < fallback_count; ++i)
    if (strcmp(fallback_processes[i], process) == 0) return 0;
  auto filter_cls = env->FindClass("android/content/IntentFilter");
  auto receiver_cls = env->FindClass("com/sanbuff/stub/StubReceiverBase");
  auto filter_ctor = filter_cls ? env->GetMethodID(filter_cls, "<init>", "()V") : nullptr;
  auto add_action = filter_cls
      ? env->GetMethodID(filter_cls, "addAction", "(Ljava/lang/String;)V") : nullptr;
  auto receiver_ctor = receiver_cls
      ? env->GetMethodID(receiver_cls, "<init>", "()V") : nullptr;
  auto register_receiver = framework_get_method(env, "android/content/Context",
      "registerReceiver",
      "(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;",
      false);
  if (!filter_ctor || !add_action || !receiver_ctor || !register_receiver) {
    clear_exception(env, "receiver fallback caches");
    if (receiver_cls) env->DeleteLocalRef(receiver_cls);
    if (filter_cls) env->DeleteLocalRef(filter_cls);
    return 0;
  }
  int count = 0;
  for (const auto& row : rows) {
    if (!row.name[0] || !row.actions[0][0] ||
        !memchr(row.name, 0, sizeof(row.name))) continue;
    if (env->PushLocalFrame(32) < 0) break;
    auto filter = env->NewObject(filter_cls, filter_ctor);
    bool actions_ok = filter != nullptr;
    for (const auto& action : row.actions) {
      if (!action[0] || !memchr(action, 0, sizeof(action))) break;
      auto jaction = env->NewStringUTF(action);
      if (!jaction) { actions_ok = false; break; }
      env->CallVoidMethod(filter, add_action, jaction);
      env->DeleteLocalRef(jaction);
      if (env->ExceptionCheck()) { actions_ok = false; break; }
    }
    auto receiver = actions_ok ? env->NewObject(receiver_cls, receiver_ctor) : nullptr;
    if (receiver) {
      env->CallObjectMethod(app, register_receiver, receiver, filter);
      if (!env->ExceptionCheck()) {
        ++count;
        registered.push_back(row);
      } else {
        env->ExceptionClear();
      }
    }
    env->PopLocalFrame(nullptr);
  }
  if (count > 0 && fallback_count < 4) {
    snprintf(fallback_processes[fallback_count], sizeof(fallback_processes[0]), "%s", process);
    ++fallback_count;
  }
  env->DeleteLocalRef(receiver_cls);
  env->DeleteLocalRef(filter_cls);
  return count;
}

}  // namespace

service::ReceiverRows host::register_process_receivers(JNIEnv* env, jobject app, int slot,
                                                       const char* role,
                                                       service::ReceiverRows selected) {
  auto table = publish_receiver_rows(std::move(selected));
  const auto& rows = *table;
  if (rows.empty() || !env || !app || !role) return {};
  engine_exempt_hidden_api(env);
  // 0x2a6728 passes the slot's getProcName() buffer (0x2952b4) to both paths.
  const char* process = g_slot_process[0] ? g_slot_process : role;
  service::ReceiverRows registered;
  registered.reserve(rows.size());
  int count = register_receivers_activity_manager(env, app, process, rows, registered);
  const bool fallback_used = count < 0;
  if (fallback_used) {
    registered.clear();
    count = register_receivers_fallback(env, app, process, rows, registered);
  }
  __android_log_print(ANDROID_LOG_INFO, "XrGame",
                      "nativeExc(1) %s slot=%d receivers=%d/%zu process=%s path=%s",
                      role, slot, count, rows.size(), process,
                      fallback_used ? "registerReceiver" : "activity_manager");
  return registered;
}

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
    receiver_name = host::receiver_for_action(env, action);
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
  jobject app = nullptr;
  if (loaded_apk) {
    app_info = worker_application_info(env, loaded_apk, pkg, apk, process);
    if (!app_info) {
      host_log("receiver: worker metadata mismatch for %s", cls);
      return false;
    }
  } else {
    jobject archive = nullptr;
    if (!load_receiver_package(env, host_context, pkg, apk, native_dir, process,
                               app_class, app_info, archive)) {
      return false;
    }
    ColdPackage cold(env);
    loaded_apk = cold.load(app_info);
    if (!loaded_apk) return false;
    jclass loaded_cls = env->GetObjectClass(loaded_apk);
    jobject loader = call_obj(env, loaded_apk, loaded_cls, "getClassLoader",
                              "()Ljava/lang/ClassLoader;");
    jobject resources = call_obj(env, loaded_apk, loaded_cls, "getResources",
                                 "()Landroid/content/res/Resources;");
    if (!loader || !resources) {
      host_log("receiver: loader/resources missing");
      return false;
    }
    // The stub's ReceiverRestrictedContext is valid only for onReceive.
    // Retaining it under the guest Application would also restrict providers
    // and later service bindings after the broadcast has finished.
    auto context_type = env->FindClass("android/content/Context");
    auto host_app = context_type ? call_obj(env, host_context, context_type,
        "getApplicationContext", "()Landroid/content/Context;") : nullptr;
    if (!host_app || env->ExceptionCheck()) return false;
    jobject target_ctx = create_target_context(env, host_app, resources,
                                               loader, app_info, pkg);
    if (!target_ctx) {
      host_log("receiver: TargetContext failed");
      return false;
    }
    app = prepare_target_application(env, loaded_apk, target_ctx, loader, app_class, archive, cold.entry(), envelope);
    if (!app) return false;
    cold.commit();
  }
  auto base = env->FindClass("android/content/BroadcastReceiver");
  auto field = base ? env->GetFieldID(base, "mPendingResult",
      "Landroid/content/BroadcastReceiver$PendingResult;") : nullptr;
  auto pending = field ? env->GetObjectField(stub, field) : nullptr;
  if (!pending || env->ExceptionCheck()) return false;
  auto get_tail = env->GetMethodID(env->GetObjectClass(envelope), "getStringArrayExtra",
                                   "(Ljava/lang/String;)[Ljava/lang/String;");
  if (!get_tail) return false;
  auto remaining = static_cast<jobjectArray>(env->CallObjectMethod(
      envelope, get_tail, env->NewStringUTF("XR_ORDERED_RECEIVERS")));
  if (env->ExceptionCheck()) return false;
  auto get_key = env->GetMethodID(env->GetObjectClass(envelope), "getStringExtra",
                                  "(Ljava/lang/String;)Ljava/lang/String;");
  if (!get_key) return false;
  auto key = static_cast<jstring>(env->CallObjectMethod(
      envelope, get_key, env->NewStringUTF("XR_ORDERED_ABORT")));
  if (env->ExceptionCheck()) return false;
  bool queued = schedule_receiver(env, pending, app, app_info, receiver_name,
                                  original_intent, remaining, key);
  if (queued) env->SetObjectField(stub, field, nullptr);
  if (env->ExceptionCheck()) clear_exception(env, "scheduleReceiver");
  __android_log_print(queued ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "XrGame",
                      "Framework scheduleReceiver accepted=%d class=%s", int(queued), cls);
  return queued;
}

}  // namespace desk

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrStubRuntime_scheduleNextReceiver(
    JNIEnv* env, jclass, jobject pending, jobject app, jobject info, jstring name,
    jobject intent, jobjectArray remaining, jstring abort_key) {
  return app && desk::schedule_receiver(env, pending, app, info, name, intent, remaining, abort_key);
}

static jobject receiver_dispatcher(JNIEnv* env, jobject context, jobject receiver,
                                   jobject handler, jobject instr) {
  using namespace desk::host;
  if (!context || !receiver || !handler || env->ExceptionCheck()) return nullptr;
  auto ctx = env->FindClass("android/content/Context");
  auto app = ctx ? call_obj(env, context, ctx, "getApplicationContext", "()Landroid/content/Context;") : nullptr;
  auto app_type = app ? env->FindClass("android/app/Application") : nullptr;
  if (!app_type || !env->IsInstanceOf(app, app_type)) return nullptr;
  auto loaded = get_obj_field(env, app, app_type, "mLoadedApk", "Landroid/app/LoadedApk;");
  if (!loaded) return nullptr;
  jvalue args[5]{};
  args[0].l = receiver;
  args[1].l = context;
  args[2].l = handler;
  args[3].l = instr;
  args[4].z = JNI_FALSE;
  auto apk = env->GetObjectClass(loaded);
  return apk ? call_obj(env, loaded, apk, "getReceiverDispatcher",
      "(Landroid/content/BroadcastReceiver;Landroid/content/Context;Landroid/os/Handler;"
      "Landroid/app/Instrumentation;Z)Landroid/content/IIntentReceiver;", args) : nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrRuntime_relayDispatcher(
    JNIEnv* env, jclass, jobject context, jobject receiver, jobject handler) {
  return receiver_dispatcher(env, context, receiver, handler, nullptr);
}

// Keep the registered Binder, LoadedApk map key, Handler and forgotten
// state intact. Only the callback of this guest dispatcher decodes the route.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_scopeReceiver(
    JNIEnv* env, jclass, jobject endpoint, jstring guest, jstring scope, jstring host, jobject owner) {
  using namespace desk::host;
  auto inner = env->FindClass("android/app/LoadedApk$ReceiverDispatcher$InnerReceiver");
  if (!inner || !env->IsInstanceOf(endpoint, inner)) return JNI_FALSE;
  auto ref = get_obj_field(env, endpoint, inner, "mDispatcher", "Ljava/lang/ref/WeakReference;");
  if (!ref) return JNI_FALSE;
  auto dispatcher = call_obj(env, ref, env->GetObjectClass(ref), "get", "()Ljava/lang/Object;");
  if (!dispatcher) return JNI_FALSE;
  auto type = env->GetObjectClass(dispatcher);
  auto registered = env->GetFieldID(type, "mRegistered", "Z");
  if (!registered || !env->GetBooleanField(dispatcher, registered)) return JNI_FALSE;
  auto field = env->GetFieldID(type, "mReceiver", "Landroid/content/BroadcastReceiver;");
  auto target = field ? env->GetObjectField(dispatcher, field) : nullptr;
  if (!target) return JNI_FALSE;
  auto reply = env->FindClass("com/xrdroid/venture/XrActivityManager$RegisteredReply");
  if (!reply) return JNI_FALSE;
  if (env->IsInstanceOf(target, reply)) return JNI_TRUE;
  auto ctor = env->GetMethodID(reply, "<init>",
      "(Landroid/content/BroadcastReceiver;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
      "Landroid/content/Context;)V");
  auto bridge = ctor ? env->NewObject(reply, ctor, target, guest, scope, host, owner) : nullptr;
  if (!bridge) return JNI_FALSE;
  env->SetObjectField(dispatcher, field, bridge);
  return !env->ExceptionCheck();
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrRuntime_receiveRegistered(
    JNIEnv* env, jclass, jobject context, jobject bridge, jobject target, jobject source,
    jobject continuation) {
  const char* completion = "none";
  desk::deliver_broadcast(env, bridge, target, context, source, completion, true, continuation);
}

// ContextImpl creates an unregistered ReceiverDispatcher for the final
// callback. Keep its Context, Handler and Instrumentation, without changing
// the original dispatcher or any registered receiver.
extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrRuntime_orderedDispatcher(
    JNIEnv* env, jclass, jobject endpoint, jobject original) {
  using namespace desk::host;
  auto inner = env->FindClass("android/app/LoadedApk$ReceiverDispatcher$InnerReceiver");
  if (!inner || !env->IsInstanceOf(endpoint, inner)) return nullptr;
  auto dispatcher = get_obj_field(env, endpoint, inner, "mStrongRef",
      "Landroid/app/LoadedApk$ReceiverDispatcher;");
  if (!dispatcher) return nullptr;
  auto type = env->GetObjectClass(dispatcher);
  if (!type) return nullptr;
  auto target = get_obj_field(env, dispatcher, type, "mReceiver", "Landroid/content/BroadcastReceiver;");
  auto context = get_obj_field(env, dispatcher, type, "mContext", "Landroid/content/Context;");
  auto handler = get_obj_field(env, dispatcher, type, "mActivityThread", "Landroid/os/Handler;");
  auto instr = get_obj_field(env, dispatcher, type, "mInstrumentation", "Landroid/app/Instrumentation;");
  if (!target || !context || !handler || env->ExceptionCheck()) return nullptr;
  auto reply = env->FindClass("com/xrdroid/venture/XrActivityManager$OrderedReply");
  auto ctor = reply ? env->GetMethodID(reply, "<init>",
      "(Landroid/content/BroadcastReceiver;Landroid/content/Intent;)V") : nullptr;
  auto bridge = ctor ? env->NewObject(reply, ctor, target, original) : nullptr;
  return receiver_dispatcher(env, context, bridge, handler, instr);
}

// Preserve the system result and the caller's original Intent. A final
// receiver may itself call goAsync(), in which case it owns completion.
extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrStubContext_deliverOrderedResult(
    JNIEnv* env, jclass, jobject context, jobject bridge, jobject target, jobject source) {
  const char* completion = "none";
  bool delivered = desk::deliver_broadcast(env, bridge, target, context, source, completion);
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Receiver result delivered=%d completion=%s",
                      int(delivered), completion);
}

// A process Binder alone cannot identify a delivery. On API 36 sendFinished
// owns this exact PendingResult monitor while it calls IActivityManager.
// A null token is the pre-publication check, before Framework calls finish.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_receiverFinishMatches(
    JNIEnv* env, jclass, jobject stub, jobject token) {
  using namespace desk::host;
  if (!stub || android_get_device_api_level() != 36) return JNI_FALSE;
  auto receiver = env->FindClass("android/content/BroadcastReceiver");
  auto pending = receiver ? get_obj_field(env, stub, receiver, "mPendingResult",
      "Landroid/content/BroadcastReceiver$PendingResult;") : nullptr;
  if (!pending) return JNI_FALSE;
  auto type = env->GetObjectClass(pending);
  auto kind = env->GetFieldID(type, "mType", "I");
  auto assumed = kind ? env->GetFieldID(type, "mAssumeDeliveredHint", "Z") : nullptr;
  auto finished = assumed ? env->GetFieldID(type, "mFinished", "Z") : nullptr;
  if (!finished) {
    clear_exception(env, "receiver finish metadata");
    return JNI_FALSE;
  }
  if (env->GetIntField(pending, kind) != 0 || env->GetBooleanField(pending, assumed))
    return JNI_FALSE;
  auto system = get_obj_field(env, pending, type, "mToken", "Landroid/os/IBinder;");
  if (!system) return JNI_FALSE;
  if (!token) return !env->GetBooleanField(pending, finished);
  if (!desk::same_binder(env, system, token)) return JNI_FALSE;
  auto thread = env->FindClass("java/lang/Thread");
  auto holds = thread ? env->GetStaticMethodID(thread, "holdsLock", "(Ljava/lang/Object;)Z") : nullptr;
  if (!holds || !env->CallStaticBooleanMethod(thread, holds, pending)) return JNI_FALSE;
  return env->GetBooleanField(pending, finished);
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
