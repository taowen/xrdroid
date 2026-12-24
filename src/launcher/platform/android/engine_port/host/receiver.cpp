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
  if (env->GetObjectField(receiver, field) || env->ExceptionCheck()) return false;
  auto pending = env->GetObjectField(stub, field);
  if (env->ExceptionCheck() || !prepare_receiver_extras(env, receiver, intent, pending)) return false;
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
      env->SetObjectField(receiver, field, nullptr);
      if (env->ExceptionCheck()) return false;
    }
  }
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

// NC1 0x1a6728 -> 0x1af380 / 0x183e68. The reservation has already
// selected rows for getProcName. Use the Context registration path so
// Android owns the registered dispatcher, filter and caller identity.
service::ReceiverRows host::register_process_receivers(JNIEnv* env, jobject app, int slot, const char* role,
                                                       service::ReceiverRows selected) {
  auto table = publish_receiver_rows(std::move(selected));
  const auto& rows = *table;
  const bool service_worker = !strcmp(role, "svc");
  if (rows.empty() || android_get_device_api_level() < 33) return {};
  auto stub = env->FindClass("com/sanbuff/stub/StubReceiverBase");
  auto ctor = stub ? env->GetMethodID(stub, "<init>", "()V") : nullptr;
  auto install = ctor ? env->GetMethodID(stub, "register",
      "(Landroid/content/Context;Ljava/lang/String;Landroid/content/IntentFilter;"
      "Ljava/lang/String;IZ)V") : nullptr;
  auto filter = install ? env->FindClass("android/content/IntentFilter") : nullptr;
  auto create = filter ? env->GetMethodID(filter, "<init>", "()V") : nullptr;
  auto add = create ? env->GetMethodID(filter, "addAction", "(Ljava/lang/String;)V") : nullptr;
  if (!add) return {};
  service::ReceiverRows registered;
  registered.reserve(rows.size());
  for (const auto& row : rows) {
    if (!row.name[0] || !row.actions[0][0] || !memchr(row.name, 0, sizeof(row.name)) ||
        !memchr(row.permission, 0, sizeof(row.permission))) continue;
    if (env->PushLocalFrame(24) < 0) break;
    auto actions = env->NewObject(filter, create);
    for (const auto& action : row.actions) {
      if (!actions || !action[0] || !memchr(action, 0, sizeof(action))) break;
      auto value = env->NewStringUTF(action);
      if (!value) break;
      env->CallVoidMethod(actions, add, value);
      if (env->ExceptionCheck()) break;
    }
    auto instance = env->ExceptionCheck() ? nullptr : env->NewObject(stub, ctor);
    auto name = instance ? env->NewStringUTF(row.name) : nullptr;
    auto permission = name && row.permission[0] ? env->NewStringUTF(row.permission) : nullptr;
    if (name && !env->ExceptionCheck()) {
      env->CallVoidMethod(instance, install, app, name, actions, permission, slot, jint(service_worker));
      if (!env->ExceptionCheck()) registered.push_back(row);
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      __android_log_print(ANDROID_LOG_WARN, "XrGame", "NC1 registration failed for %s", row.name);
    }
    env->PopLocalFrame(nullptr);
  }
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "nativeExc(1) %s slot=%d receivers=%zu/%zu",
                      role, slot, registered.size(), rows.size());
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
