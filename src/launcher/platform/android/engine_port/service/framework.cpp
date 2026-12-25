#include "../host/context.h"
#include "binder_identity.h"
#include "framework.h"
#include "../framework/application_thread.h"
#include "registry.h"
#include "common/log.h"
#include <mutex>

namespace desk::service {

jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig);

jfieldID activity_thread_services_field(JNIEnv* env, jclass at_cls) {
  jfieldID fid = framework_get_field(env, "android/app/ActivityThread",
                                     "mServices", "Landroid/util/ArrayMap;",
                                     false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!fid)
    fid = env->GetFieldID(at_cls, "mServices", "Landroid/util/ArrayMap;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  return fid;
}

namespace {
bool matches_string(JNIEnv* env, jobject obj, jfieldID field, const char* expected) {
  auto value = static_cast<jstring>(env->GetObjectField(obj, field));
  if (!value) return false;
  const char* chars = env->GetStringUTFChars(value, nullptr);
  bool equal = chars && !strcmp(chars, expected);
  if (chars) env->ReleaseStringUTFChars(value, chars);
  env->DeleteLocalRef(value);
  return equal;
}

bool matches_field(JNIEnv* env, jobject object, const char* field, const char* expected) {
  auto cls = env->GetObjectClass(object);
  if (!cls) return false;
  auto id = find_field(env, cls, field, "Ljava/lang/String;");
  env->DeleteLocalRef(cls);
  return id && matches_string(env, object, id, expected);
}
}  // namespace

// Called on the main looper after the ARGS message. Map access may run
// Java code, so the caller must revalidate the ticket after this returns.
FrameworkPublication inspect_service_publication(JNIEnv* env, jobject at, jclass at_cls,
                                                 jobject token, const char* name) {
  using State = FrameworkPublication;
  if (!token || !at || !at_cls) return State::unknown;
  auto services_field = activity_thread_services_field(env, at_cls);
  if (!services_field) return State::unknown;
  auto services = env->GetObjectField(at, services_field);
  if (env->ExceptionCheck() || !services) return State::unknown;
  auto map = env->FindClass("java/util/Map");
  if (!map) return State::unknown;
  auto get = env->GetMethodID(map, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
  if (!get) return State::unknown;
  auto instance = env->CallObjectMethod(services, get, token);
  if (env->ExceptionCheck()) return State::unknown;

  // Older releases do not retain CreateServiceData. If the map exists,
  // a partial registration is not sufficient evidence to recreate a service.
  auto data_field = find_field(env, at_cls, "mServicesData", "Landroid/util/ArrayMap;");
  if (data_field) {
    auto data = env->GetObjectField(at, data_field);
    if (env->ExceptionCheck() || !data) return State::unknown;
    auto record = env->CallObjectMethod(data, get, token);
    if (env->ExceptionCheck()) return State::unknown;
    if (bool(record) != bool(instance)) return State::inconsistent;
    if (record) {
      auto type = env->GetObjectClass(record);
      if (!type) return State::unknown;
      auto field = find_field(env, type, "token", "Landroid/os/IBinder;");
      if (!field) return State::unknown;
      auto key = env->GetObjectField(record, field);
      if (env->ExceptionCheck()) return State::unknown;
      if (!desk::same_binder(env, key, token)) return State::inconsistent;
      auto info = find_field(env, type, "info", "Landroid/content/pm/ServiceInfo;");
      if (!info) return State::unknown;
      auto metadata = env->GetObjectField(record, info);
      if (env->ExceptionCheck()) return State::unknown;
      if (!metadata || !matches_field(env, metadata, "name", name) ||
          !matches_field(env, metadata, "packageName", g_target_package))
        return State::inconsistent;
      auto si = env->GetObjectClass(metadata);
      if (!si) return State::unknown;
      auto ai = find_field(env, si, "applicationInfo", "Landroid/content/pm/ApplicationInfo;");
      if (!ai) return State::inconsistent;
      char virtual_apk[320] = {};
      snprintf(virtual_apk, sizeof(virtual_apk), "/data/app/%s-1/base.apk", g_target_package);
      auto app = env->GetObjectField(metadata, ai);
      if (!app || !matches_field(env, app, "packageName", g_target_package) ||
          (!matches_field(env, app, "sourceDir", g_target_apk) &&
           !matches_field(env, app, "sourceDir", virtual_apk)))
        return State::inconsistent;
    }
  }
  if (!instance) return State::absent;
  auto service = env->FindClass("android/app/Service");
  if (!service) return State::unknown;
  if (!env->IsInstanceOf(instance, service)) return State::inconsistent;
  auto field = find_field(env, service, "mToken", "Landroid/os/IBinder;");
  if (!field) return State::unknown;
  auto attached = env->GetObjectField(instance, field);
  if (env->ExceptionCheck()) return State::unknown;
  return desk::same_binder(env, attached, token) ? State::published : State::inconsistent;
}

jobject find_service_registration(JNIEnv* env, jobject at, jclass at_cls, jobject envelope) {
  const auto field = activity_thread_services_field(env, at_cls);
  if (!field) return nullptr;
  jobject services = env->GetObjectField(at, field);
  if (!services || env->ExceptionCheck()) return nullptr;
  jclass stub = env->FindClass("com/sanbuff/stub/StubService");
  if (!stub) return nullptr;
  jmethodID find = env->GetStaticMethodID(
      stub, "findRegistration", "(Ljava/util/Map;Landroid/content/Intent;)Landroid/os/IBinder;");
  if (!find) return nullptr;
  return env->CallStaticObjectMethod(stub, find, services, envelope);
}

void set_object_field_fw(JNIEnv* env, jclass cls, jobject obj,
                         const char* cls_name, const char* name,
                         const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!fid)
    fid = find_field(env, cls, name, sig);
  if (fid) {
    env->SetObjectField(obj, fid, value);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
}

jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig) {
  if (!env || !cls || !name)
    return nullptr;
  jclass cur = static_cast<jclass>(env->NewLocalRef(cls));
  while (cur) {
    jfieldID fid = env->GetFieldID(cur, name, sig);
    if (fid) {
      env->DeleteLocalRef(cur);
      return fid;
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    jclass super = env->GetSuperclass(cur);
    env->DeleteLocalRef(cur);
    cur = super;
  }
  return nullptr;
}

namespace {
// Service selection and worker initialization must see the same APK snapshot.
jobject read_archive(JNIEnv* env, jobject host_app) {
  if (!host_app || !g_target_apk[0] || !g_target_package[0]) return nullptr;
  auto pm = jni_call_object(env, host_app, "getPackageManager",
                            "()Landroid/content/pm/PackageManager;");
  if (!pm || env->ExceptionCheck()) return nullptr;
  auto pm_cls = env->GetObjectClass(pm);
  if (!pm_cls) return nullptr;
  auto archive = env->GetMethodID(pm_cls, "getPackageArchiveInfo",
                                  "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
  if (!archive) return nullptr;
  auto path = env->NewStringUTF(g_target_apk);
  if (!path) return nullptr;
  constexpr jint get_receivers = 2, get_services = 4, get_providers = 8, get_meta_data = 128;
  return env->CallObjectMethod(pm, archive, path,
                               get_services | get_meta_data | get_providers | get_receivers);
}

jobject archive_service(JNIEnv* env, jobject pkg, const char* name, Admission& route) {
  if (!name || !*name || !pkg) return nullptr;
  auto pkg_cls = env->GetObjectClass(pkg);
  if (!pkg_cls) return nullptr;
  auto package = find_field(env, pkg_cls, "packageName", "Ljava/lang/String;");
  if (!package || !matches_string(env, pkg, package, g_target_package)) return nullptr;
  auto services = find_field(env, pkg_cls, "services", "[Landroid/content/pm/ServiceInfo;");
  auto application = find_field(env, pkg_cls, "applicationInfo", "Landroid/content/pm/ApplicationInfo;");
  if (!services || !application) return nullptr;
  auto list = static_cast<jobjectArray>(env->GetObjectField(pkg, services));
  if (!list) return nullptr;
  auto app = env->GetObjectField(pkg, application);
  if (!app) return nullptr;
  auto ai_cls = env->FindClass("android/content/pm/ApplicationInfo");
  if (!ai_cls) return nullptr;
  auto si_cls = env->FindClass("android/content/pm/ServiceInfo");
  if (!si_cls) return nullptr;
  auto enabled = find_field(env, ai_cls, "enabled", "Z");
  auto app_package = find_field(env, ai_cls, "packageName", "Ljava/lang/String;");
  if (!enabled || !env->GetBooleanField(app, enabled) || !app_package ||
      !matches_string(env, app, app_package, g_target_package)) return nullptr;
  auto component = find_field(env, si_cls, "name", "Ljava/lang/String;");
  auto owner = find_field(env, si_cls, "packageName", "Ljava/lang/String;");
  auto active = find_field(env, si_cls, "enabled", "Z");
  auto info = find_field(env, si_cls, "applicationInfo", "Landroid/content/pm/ApplicationInfo;");
  if (!component || !owner || !active || !info) return nullptr;
  const auto count = env->GetArrayLength(list);
  for (jsize i = 0; i < count; ++i) {
    auto item = env->GetObjectArrayElement(list, i);
    if (env->ExceptionCheck()) return nullptr;
    if (!item) continue;
    if (!matches_string(env, item, component, name)) {
      env->DeleteLocalRef(item);
      if (env->ExceptionCheck()) return nullptr;
      continue;
    }
    if (!env->GetBooleanField(item, active) ||
        !matches_string(env, item, owner, g_target_package)) return nullptr;
    // libnative 0x1970b0 compares ServiceInfo.processName to the target
    // package and checks FLAG_ISOLATED_PROCESS, before creating a channel.
    auto process_field = find_field(env, si_cls, "processName", "Ljava/lang/String;");
    auto flags_field = find_field(env, si_cls, "flags", "I");
    if (!process_field || !flags_field) return nullptr;
    auto process = static_cast<jstring>(env->GetObjectField(item, process_field));
    if (env->ExceptionCheck()) return nullptr;
    const bool other_process = process && env->GetStringLength(process) > 0 &&
                               !matches_string(env, item, process_field, g_target_package);
    if (env->ExceptionCheck()) return nullptr;
    const jint flags = env->GetIntField(item, flags_field);
    if (env->ExceptionCheck()) return nullptr;
    route = other_process || (flags & 2) ? Admission::remote : Admission::direct;
    auto copy_service = env->GetMethodID(si_cls, "<init>", "(Landroid/content/pm/ServiceInfo;)V");
    if (!copy_service) return nullptr;
    auto result = env->NewObject(si_cls, copy_service, item);
    if (env->ExceptionCheck() || !result) return nullptr;
    // Use the Activity/Provider builder on first creation. A ready worker
    // already owns its ApplicationInfo, including any post-attach changes.
    auto loaded = host::ready_worker_package(env);
    if (env->ExceptionCheck()) return nullptr;
    auto app_info = loaded
        ? host::worker_application_info(env, loaded, g_target_package, g_target_apk)
        : host::make_application_info(env, app, g_target_package, g_target_apk,
                                      g_target_lib, g_app_class);
    if (env->ExceptionCheck() || !app_info) return nullptr;
    env->SetObjectField(result, info, app_info);
    return result;
  }
  return nullptr;
}
}  // namespace

jobject read_service_archive(JNIEnv* env, jobject host_app) {
  if (env->PushLocalFrame(8) < 0) return nullptr;
  auto archive = read_archive(env, host_app);
  return env->PopLocalFrame(env->ExceptionCheck() ? nullptr : archive);
}

jobject make_target_service_info(JNIEnv* env, jobject archive,
                                 const char* name, Admission& route) {
  if (env->PushLocalFrame(32) < 0) return nullptr;
  auto result = archive_service(env, archive, name, route);
  if (env->ExceptionCheck()) result = nullptr;
  return env->PopLocalFrame(result);
}

jobject activity_thread_mh(JNIEnv* env, jobject at, jclass at_cls) {
  if (!env || !at || !at_cls)
    return nullptr;
  jfieldID fid = framework_get_field(env, "android/app/ActivityThread", "mH",
                                     "Landroid/app/ActivityThread$H;", false);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (!fid)
    fid = find_field(env, at_cls, "mH", "Landroid/app/ActivityThread$H;");
  if (!fid)
    return nullptr;
  jobject mh = env->GetObjectField(at, fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    mh = nullptr;
  }
  return mh;
}

// 002979c4: resolve ActivityThread$H message constants by field name.
int h_message_what(JNIEnv* env, jobject mh, const char* name, int fallback) {
  if (!env || !mh || !name)
    return fallback;
  jclass h_cls = env->GetObjectClass(mh);
  if (!h_cls) {
    env->ExceptionClear();
    return fallback;
  }
  int value = fallback;
  jfieldID static_fid = env->GetStaticFieldID(h_cls, name, "I");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    static_fid = nullptr;
  }
  if (static_fid) {
    jint read = env->GetStaticIntField(h_cls, static_fid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      read = fallback;
    }
    value = read;
  } else {
    jfieldID fid = env->GetFieldID(h_cls, name, "I");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      fid = nullptr;
    }
    if (fid) {
      jint read = env->GetIntField(mh, fid);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        read = fallback;
      }
      value = read;
    }
  }
  env->DeleteLocalRef(h_cls);
  return value < 0 ? fallback : value;
}

// 0x2979c4 + 0x2969bc: resolve CREATE_SERVICE / SERVICE_ARGS / STOP_SERVICE /
// RECEIVER once per process and pass the whole context into the dispatch path.
ServiceMessageContext resolve_service_message_context(JNIEnv* env) {
  static std::mutex lock;
  static bool ready = false;
  static ServiceMessageContext cached;
  std::lock_guard<std::mutex> guard(lock);
  if (ready) return cached;
  ServiceMessageContext messages;
  if (env) {
    jclass at_cls = env->FindClass("android/app/ActivityThread");
    jmethodID current = at_cls ? env->GetStaticMethodID(
        at_cls, "currentActivityThread", "()Landroid/app/ActivityThread;") : nullptr;
    jobject at = (current && !env->ExceptionCheck())
                     ? env->CallStaticObjectMethod(at_cls, current) : nullptr;
    if (env->ExceptionCheck()) { env->ExceptionClear(); at = nullptr; }
    jobject handler = at ? activity_thread_mh(env, at, at_cls) : nullptr;
    if (handler) {
      messages.create_service = h_message_what(env, handler, "CREATE_SERVICE", 0x72);
      messages.service_args = h_message_what(env, handler, "SERVICE_ARGS", 0x73);
      messages.stop_service = h_message_what(env, handler, "STOP_SERVICE", 0x74);
      messages.receiver = h_message_what(env, handler, "RECEIVER", 0x71);
    }
    if (handler) env->DeleteLocalRef(handler);
    if (at) env->DeleteLocalRef(at);
    if (at_cls) env->DeleteLocalRef(at_cls);
  }
  cached = messages;
  ready = true;
  return cached;
}

// 0x27ace4: obtain a Message from the ActivityThread handler, then deliver it
// with Message.sendToTarget() (param_4 == 0) or, when param_4 != 0 and the
// method exists, Handler.sendMessageAtFrontOfQueue(message).
bool send_activity_thread_message(JNIEnv* env, jobject at, jclass at_cls,
                                  int what, jobject payload, bool front) {
  if (!env || !at || !at_cls || !payload)
    return false;
  jobject mh = activity_thread_mh(env, at, at_cls);
  if (!mh)
    return false;
  jclass h_cls = env->GetObjectClass(mh);
  jmethodID obtain = h_cls
                         ? env->GetMethodID(
                               h_cls, "obtainMessage",
                               "(ILjava/lang/Object;)Landroid/os/Message;")
                         : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    obtain = nullptr;
  }
  jobject msg = obtain ? env->CallObjectMethod(mh, obtain, jint(what), payload)
                       : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    msg = nullptr;
  }
  bool sent = false;
  if (msg) {
    bool front_handled = false;
    if (front) {
      jmethodID at_front = env->GetMethodID(h_cls, "sendMessageAtFrontOfQueue",
                                            "(Landroid/os/Message;)Z");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        at_front = nullptr;
      }
      if (at_front) {
        front_handled = true;
        env->CallBooleanMethod(mh, at_front, msg);
        sent = !env->ExceptionCheck();
        if (!sent) env->ExceptionClear();
      }
    }
    if (!front_handled) {
      jclass msg_cls = env->GetObjectClass(msg);
      jmethodID target = msg_cls
                             ? env->GetMethodID(msg_cls, "sendToTarget", "()V")
                             : nullptr;
      if (target) {
        env->CallVoidMethod(msg, target);
        sent = !env->ExceptionCheck();
        if (!sent) env->ExceptionClear();
      } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
      }
      if (msg_cls) env->DeleteLocalRef(msg_cls);
    }
    env->DeleteLocalRef(msg);
  }
  if (h_cls)
    env->DeleteLocalRef(h_cls);
  env->DeleteLocalRef(mh);
  return sent;
}

bool set_object_field_compat(JNIEnv* env, jclass cls, jobject obj,
                             const char* cls_name, const char* name,
                             const char* sig, jobject value) {
  if (!env || !obj || !value)
    return false;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (!fid)
    fid = find_field(env, cls, name, sig);
  if (fid) {
    env->SetObjectField(obj, fid, value);
    if (!env->ExceptionCheck()) return true;
    env->ExceptionClear();
  }
  return false;
}

// 0027b564: build ServiceArgsData(token, args, startId, flags) and post it
// through ActivityThread$H using the SERVICE_ARGS message.
jobject make_service_args_data(JNIEnv* env, jobject token, jobject intent,
                               int start_id) {
  jclass cls = env->FindClass("android/app/ActivityThread$ServiceArgsData");
  if (!cls) {
    env->ExceptionClear();
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
  jobject data = ctor ? env->NewObject(cls, ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    data = nullptr;
  }
  if (data) {
    constexpr const char* type = "android/app/ActivityThread$ServiceArgsData";
    auto sid = find_field(env, cls, "startId", "I");
    auto flags = find_field(env, cls, "flags", "I");
    bool valid = sid && flags &&
        set_object_field_compat(env, cls, data, type, "token", "Landroid/os/IBinder;", token) &&
        (set_object_field_compat(env, cls, data, type, "args", "Landroid/content/Intent;", intent) ||
         set_object_field_compat(env, cls, data, type, "intent", "Landroid/content/Intent;", intent));
    if (valid) {
      env->SetIntField(data, sid, start_id);
      env->SetIntField(data, flags, 0);
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      valid = false;
    }
    if (!valid) {
      env->DeleteLocalRef(data);
      data = nullptr;
    }
  }
  env->DeleteLocalRef(cls);
  return data;
}

bool enqueue_service_args(JNIEnv* env, jobject at, jclass at_cls,
                          jobject token, jobject intent, int start_id,
                          const ServiceMessageContext& messages) {
  jobject data = make_service_args_data(env, token, intent, start_id);
  if (!data)
    return false;
  bool sent = send_activity_thread_message(env, at, at_cls, messages.service_args, data);
  env->DeleteLocalRef(data);
  return sent;
}

bool enqueue_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                          jobject binder, const ServiceMessageContext& messages) {
  if (!env || !at || !at_cls || !binder)
    return false;
  // STOP_SERVICE carries the created service token directly.
  return send_activity_thread_message(env, at, at_cls, messages.stop_service, binder);
}

// 0x27b364: eight-slot name -> Binder table. 0x27b2f0/0x27afac/0x255bd0
// release the previous global ref before storing the replacement.
namespace {
constexpr int kServiceBinderSlots = 8;
constexpr size_t kServiceBinderNameSize = 0x100;
struct ServiceBinderTable {
  char names[kServiceBinderSlots][kServiceBinderNameSize];
  jobject binders[kServiceBinderSlots];
  std::mutex mutex;
};
ServiceBinderTable g_service_binders;
}  // namespace

void remember_service_binder(JNIEnv* env, const char* name, jobject binder) {
  if (!env || !name || !*name || !binder) return;
  std::lock_guard<std::mutex> guard(g_service_binders.mutex);
  int slot = -1;
  for (int i = 0; i < kServiceBinderSlots; ++i) {
    if (g_service_binders.binders[i] &&
        strcmp(g_service_binders.names[i], name) == 0) {
      // 0x255bd0: release the previous global ref for this name.
      env->DeleteGlobalRef(g_service_binders.binders[i]);
      g_service_binders.binders[i] = nullptr;
      if (env->ExceptionCheck()) env->ExceptionClear();
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    for (int i = 0; i < kServiceBinderSlots; ++i) {
      if (!g_service_binders.binders[i]) {
        slot = i;
        break;
      }
    }
  }
  if (slot < 0) return;
  // 0x23ca4c: NewGlobalRef the replacement under the service class name.
  jobject ref = env->NewGlobalRef(binder);
  if (env->ExceptionCheck()) env->ExceptionClear();
  g_service_binders.binders[slot] = ref;
  if (ref) {
    snprintf(g_service_binders.names[slot], sizeof(g_service_binders.names[slot]),
             "%s", name);
  } else {
    g_service_binders.names[slot][0] = '\0';
  }
}

// 0x17ace4 direct branch: CreateServiceData message with the resolved
// CREATE_SERVICE code, used when scheduleCreateService is unavailable.
static bool send_create_service_message(JNIEnv* env, jobject at, jclass at_cls,
                                        jobject token, jobject service_info,
                                        jobject compat, int what, bool front) {
  jclass cls = env->FindClass("android/app/ActivityThread$CreateServiceData");
  if (!cls) {
    env->ExceptionClear();
    return false;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
  jobject data = ctor ? env->NewObject(cls, ctor) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); data = nullptr; }
  bool ready = data != nullptr;
  if (ready) {
    auto set = [&](const char* name, const char* sig, jobject value) {
      if (!ready || !value) return;
      jfieldID field = find_field(env, cls, name, sig);
      if (!field) return;
      env->SetObjectField(data, field, value);
      if (env->ExceptionCheck()) { env->ExceptionClear(); ready = false; }
    };
    set("token", "Landroid/os/IBinder;", token);
    set("info", "Landroid/content/pm/ServiceInfo;", service_info);
    set("compatInfo", "Landroid/content/res/CompatibilityInfo;", compat);
  }
  bool sent = ready &&
              send_activity_thread_message(env, at, at_cls, what, data, front);
  if (data) env->DeleteLocalRef(data);
  env->DeleteLocalRef(cls);
  return sent;
}

// 0x27afe4: mode 0 passes the call to ActivityThread.scheduleCreateService
// (0x293f80). A non-zero mode creates the ActivityThread$CreateServiceData
// (token/info/compatInfo) and posts it with 0x27ace4 front-of-queue delivery.
// The direct CreateServiceData branch is also retained when the device has no
// scheduleCreateService method.
bool schedule_create_service(JNIEnv* env, jobject at, jclass at_cls,
                             jobject token, jobject service_info,
                             jobject compat, const ServiceMessageContext& messages,
                             int mode) {
  if (!env || !at || !at_cls || !token || !service_info) return false;
  if (mode == 0) {
    framework::ScheduleArgs args{};
    args.token = token;
    args.service_info = service_info;
    const auto status = framework::schedule(env, at, at_cls, "scheduleCreateService",
                                            args, compat);
    if (env->ExceptionCheck()) return false;
    if (status == framework::ScheduleResult::queued) return true;
    if (status == framework::ScheduleResult::threw) return false;
  }
  return send_create_service_message(env, at, at_cls, token, service_info, compat,
                                     messages.create_service, true);
}

bool schedule_binding(JNIEnv* env, jobject at, jclass type, jobject token,
                      jobject intent, BindingOp op) {
  framework::ScheduleArgs args{};
  args.token = token;
  args.intent = intent;
  args.flag = op == BindingOp::rebind;
  auto name = op == BindingOp::unbind ? "scheduleUnbindService" : "scheduleBindService";
  return framework::schedule(env, at, type, name, args) == framework::ScheduleResult::queued;
}
}  // namespace desk::service
