// SPDX-License-Identifier: GPL-3.0-or-later
// Native endpoint framework and generic (interface, transaction) hook
// dispatcher, aligned with libnative:
//   0x2deb70  build endpoint table entries (AIBinder class/new + remote bind)
//   0x2e1358  replace a framework Singleton mInstance with Stub.asInterface
//   0x2e1658  install IActivityManager / IActivityTaskManager endpoints
//   0x2e0c3c  IActivityClientController (ActivityClient singleton)
//   0x2cb31c  Huawei HwActivityTaskManager
//   0x2cb740  IPackageManager (publish_package_manager)
//   0x2d1fd0  IWindowSession (WindowManagerGlobal.sWindowSession)
//   0x2e174c  mark the hook install groups complete
//   0x2da63c / 0x2dacb8 / 0x1c5428 IAM transaction hooks.
#include "binding_endpoint.h"
#include "binder_identity.h"
#include "context.h"

#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/binder_parcel_jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <vector>

namespace desk::host {
namespace {

struct EndpointSpec {
  const char* tag;
  const char* descriptor;
  const char* service1;
  const char* service2;
  bool iam_hooks;
};

// Table entries built by 0x2deb70 / created lazily by the install functions.
const EndpointSpec kSpecs[] = {
    {"activity", "android.app.IActivityManager", "activity", nullptr, true},
    {"activity_task", "android.app.IActivityTaskManager", "activity_task", "activity", false},
    {"activity_client", "android.app.IActivityClientController", nullptr, nullptr, false},
    {"window_session", "android.view.IWindowSession", nullptr, nullptr, false},
    {"hw_atm", "com.huawei.android.app.IHwActivityTaskManager", nullptr, nullptr, false},
};
constexpr size_t kSpecCount = sizeof(kSpecs) / sizeof(kSpecs[0]);

struct Endpoint {
  const char* tag = nullptr;
  const char* descriptor = nullptr;
  const char* service1 = nullptr;
  const char* service2 = nullptr;
  bool iam_hooks = false;
  JavaVM* vm = nullptr;
  jclass parcel_cls = nullptr;
  jclass manager_cls = nullptr;
  jmethodID obtain = nullptr;
  jmethodID seek = nullptr;
  jmethodID recycle = nullptr;
  jmethodID as_binder = nullptr;
  jmethodID transact = nullptr;
  jmethodID dispatch = nullptr;
  // IAM policy state: original interface proxy (unbindService), worker context
  // and guest package. Only the activity endpoint uses these.
  jobject system = nullptr;
  jobject worker = nullptr;
  std::string host;
  std::string guest;
  // Real framework service binder the endpoint forwards unhandled transactions to.
  jobject remote_java = nullptr;
  BinderRef remote;
  AIBinder_Class* klass = nullptr;
  AIBinder* local = nullptr;
  AParcel* (*from_java)(JNIEnv*, jobject) = nullptr;
  int32_t (*get_size)(const AParcel*) = nullptr;
  binder_status_t (*append)(const AParcel*, AParcel*, int32_t, int32_t) = nullptr;
  void* (*platform_parcel)(void*) = nullptr;
};

struct Hook {
  const char* name;
  jint code = -1;
  bool binding = false;
  jstring op = nullptr;
};

Endpoint g_endpoints[kSpecCount];
bool g_endpoint_ready[kSpecCount] = {};
std::vector<Hook> g_hooks;
std::mutex g_init_lock;
bool g_groups_installed = false;
std::string g_installed_guest;
bool g_activity_client_installed = false;
bool g_window_session_installed = false;

struct Thread {
  JNIEnv* env = nullptr;
  JavaVM* vm = nullptr;
  bool attached = false;
  explicit Thread(JavaVM* java_vm) : vm(java_vm) {
    if (!vm) return;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED)
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
  }
  ~Thread() {
    if (attached && vm) vm->DetachCurrentThread();
  }
};

jclass find_class(JNIEnv* env, const char* name) {
  if (!env || !name) return nullptr;
  if (env->ExceptionCheck()) env->ExceptionClear();
  jclass cls = env->FindClass(name);
  if (!cls || env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return cls;
}

jmethodID as_binder_method(JNIEnv* env) {
  static jmethodID id = nullptr;
  if (id) return id;
  jclass iface = find_class(env, "android/os/IInterface");
  if (!iface) return nullptr;
  id = env->GetMethodID(iface, "asBinder", "()Landroid/os/IBinder;");
  env->DeleteLocalRef(iface);
  if (!id || env->ExceptionCheck()) {
    env->ExceptionClear();
    id = nullptr;
  }
  return id;
}

jobject binder_of_interface(JNIEnv* env, jobject iface) {
  if (!env || !iface) return nullptr;
  jclass ibinder_cls = find_class(env, "android/os/IBinder");
  if (ibinder_cls) {
    const bool is_binder = env->IsInstanceOf(iface, ibinder_cls) == JNI_TRUE;
    env->DeleteLocalRef(ibinder_cls);
    if (is_binder) return env->NewLocalRef(iface);
  }
  jmethodID as_binder = as_binder_method(env);
  if (!as_binder) return nullptr;
  jobject binder = env->CallObjectMethod(iface, as_binder);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    binder = nullptr;
  }
  return binder;
}

jint transaction_code(JNIEnv* env, jclass stub, const char* name) {
  std::string field = std::string("TRANSACTION_") + name;
  auto id = env->GetStaticFieldID(stub, field.c_str(), "I");
  if (!id) {
    env->ExceptionClear();
    return -1;
  }
  return env->GetStaticIntField(stub, id);
}

bool init_parcel_api(JNIEnv* env, Endpoint* st) {
  if (st->vm) return true;
  if (env->GetJavaVM(&st->vm) != JNI_OK) return false;
  st->from_java = reinterpret_cast<decltype(st->from_java)>(
      dlsym(RTLD_DEFAULT, "AParcel_fromJavaParcel"));
  st->get_size = reinterpret_cast<decltype(st->get_size)>(
      dlsym(RTLD_DEFAULT, "AParcel_getDataSize"));
  st->append = reinterpret_cast<decltype(st->append)>(
      dlsym(RTLD_DEFAULT, "AParcel_appendFrom"));
  st->platform_parcel = reinterpret_cast<decltype(st->platform_parcel)>(
      dlsym(RTLD_DEFAULT, "_Z26AParcel_viewPlatformParcelP7AParcel"));
  if (!st->from_java || !st->get_size || !st->append) return false;
  jclass parcel = find_class(env, "android/os/Parcel");
  jclass manager = find_class(env, "com/xrdroid/venture/XrActivityManager");
  jclass iface = find_class(env, "android/os/IInterface");
  jclass binder = find_class(env, "android/os/IBinder");
  if (!parcel || !manager || !iface || !binder) {
    if (parcel) env->DeleteLocalRef(parcel);
    if (manager) env->DeleteLocalRef(manager);
    if (iface) env->DeleteLocalRef(iface);
    if (binder) env->DeleteLocalRef(binder);
    return false;
  }
  st->parcel_cls = static_cast<jclass>(env->NewGlobalRef(parcel));
  st->manager_cls = static_cast<jclass>(env->NewGlobalRef(manager));
  st->obtain = env->GetStaticMethodID(parcel, "obtain", "()Landroid/os/Parcel;");
  st->seek = env->GetMethodID(parcel, "setDataPosition", "(I)V");
  st->recycle = env->GetMethodID(parcel, "recycle", "()V");
  st->as_binder = env->GetMethodID(iface, "asBinder", "()Landroid/os/IBinder;");
  st->transact = env->GetMethodID(binder, "transact",
      "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z");
  st->dispatch = env->GetStaticMethodID(manager, "dispatchParcel",
      "(Ljava/lang/String;Landroid/os/Parcel;Landroid/os/Parcel;)Z");
  env->DeleteLocalRef(parcel);
  env->DeleteLocalRef(manager);
  env->DeleteLocalRef(iface);
  env->DeleteLocalRef(binder);
  return st->obtain && st->seek && st->recycle && st->as_binder && st->transact && st->dispatch;
}

void register_hook(JNIEnv* env, jclass stub, const char* name, bool binding) {
  jint code = transaction_code(env, stub, name);
  if (code <= 0 && name == std::string("bindIsolatedService"))
    code = transaction_code(env, stub, "bindServiceInstance");
  if (code <= 0) return;
  for (const auto& existing : g_hooks)
    if (existing.code == code) return;
  // The hook table outlives this JNI call. A local string reference here
  // becomes stale after the frame returns and is recycled by later calls,
  // which makes dispatchParcel see a corrupted operation name.
  jstring local = env->NewStringUTF(name);
  Hook hook{name, code, binding, nullptr};
  if (local) hook.op = static_cast<jstring>(env->NewGlobalRef(local));
  if (local) env->DeleteLocalRef(local);
  if (!hook.op) { env->ExceptionClear(); return; }
  g_hooks.push_back(hook);
}

bool init_hooks(JNIEnv* env) {
  if (!g_hooks.empty()) return true;
  jclass stub = find_class(env, "android/app/IActivityManager$Stub");
  if (!stub) return false;
  // 0x24c730 bind group plus the 0x1c5428 IActivityManager group.
  register_hook(env, stub, "bindService", true);
  register_hook(env, stub, "bindIsolatedService", true);
  register_hook(env, stub, "bindServiceInstance", true);
  register_hook(env, stub, "unbindService", true);
  for (const char* name : {"unregisterReceiver", "registerReceiver", "registerReceiverWithFeature",
                           "startService", "stopService", "stopServiceToken",
                           "serviceDoneExecuting", "setServiceForeground", "getForegroundServiceType",
                           "publishService", "finishReceiver", "publishContentProviders",
                           "unbindFinished", "broadcastIntent", "broadcastIntentWithFeature",
                           "getContentProvider", "getIntentSender", "getIntentSenderWithFeature"}) {
    register_hook(env, stub, name, false);
  }
  env->DeleteLocalRef(stub);
  return !g_hooks.empty();
}

Endpoint* get_endpoint(JNIEnv* env, const char* tag) {
  if (!env || !tag) return nullptr;
  for (size_t i = 0; i < kSpecCount; i++) {
    if (strcmp(kSpecs[i].tag, tag) != 0) continue;
    Endpoint* st = &g_endpoints[i];
    if (!g_endpoint_ready[i]) {
      st->tag = kSpecs[i].tag;
      st->descriptor = kSpecs[i].descriptor;
      st->service1 = kSpecs[i].service1;
      st->service2 = kSpecs[i].service2;
      st->iam_hooks = kSpecs[i].iam_hooks;
      if (!init_parcel_api(env, st)) return nullptr;
      if (st->iam_hooks && (!init_binding_hooks(env) || !init_hooks(env))) return nullptr;
      g_endpoint_ready[i] = true;
    }
    return st;
  }
  return nullptr;
}

jobject obtain_parcel(JNIEnv* env, Endpoint* st) {
  return env->CallStaticObjectMethod(st->parcel_cls, st->obtain);
}

void recycle_parcel(JNIEnv* env, Endpoint* st, jobject parcel) {
  if (!parcel) return;
  auto pending = env->ExceptionOccurred();
  if (pending) env->ExceptionClear();
  env->CallVoidMethod(parcel, st->recycle);
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (pending) {
    env->Throw(pending);
    env->DeleteLocalRef(pending);
  }
}

bool copy_to_java(JNIEnv* env, Endpoint* st, jobject jp, const AParcel* in) {
  const int32_t size = st->get_size(in);
  if (size > 0) {
    AParcel* ap = st->from_java(env, jp);
    if (!ap) return false;
    const binder_status_t status = st->append(in, ap, 0, size);
    AParcel_delete(ap);
    if (status != STATUS_OK) return false;
  }
  env->CallVoidMethod(jp, st->seek, 0);
  return !env->ExceptionCheck();
}

bool copy_from_java(JNIEnv* env, Endpoint* st, jobject jp, AParcel* out) {
  AParcel* ap = st->from_java(env, jp);
  if (!ap) return false;
  const int32_t size = st->get_size(ap);
  // Empty parcels (e.g. oneway replies) have no data buffer; AParcel_appendFrom
  // dereferences the source data pointer and faults when length is zero.
  if (size <= 0) {
    AParcel_delete(ap);
    return true;
  }
  const binder_status_t status = st->append(ap, out, 0, size);
  AParcel_delete(ap);
  return status == STATUS_OK;
}

bool transact_java(JNIEnv* env, Endpoint* st, jint code, jobject in, jobject out, jint flags) {
  if (!st->remote_java) return false;
  bool ok = env->CallBooleanMethod(st->remote_java, st->transact, code, in, out, flags);
  return ok && !env->ExceptionCheck();
}

bool call_bridge(JNIEnv* env, Endpoint* st, const Hook& hook, jobject in, jobject out) {
  const bool ok = env->CallStaticBooleanMethod(st->manager_cls, st->dispatch,
                                               hook.op, in, out);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return false;
  }
  return ok;
}

binder_status_t on_transact(AIBinder* binder, transaction_code_t code,
                            const AParcel* in, AParcel* out) {
  auto* st = static_cast<Endpoint*>(AIBinder_getUserData(binder));
  if (!st || !st->vm) return STATUS_UNKNOWN_TRANSACTION;
  Thread thread(st->vm);
  auto env = thread.env;
  if (!env || !in) return STATUS_BAD_VALUE;
  // Oneway transactions carry an out parcel wrapper with no backing Parcel.
  // Appending a reply to it dereferences null inside Parcel::appendFrom.
  const bool has_reply = out && (!st->platform_parcel || st->platform_parcel(out) != nullptr);
  const jint reply_flags = has_reply ? 0 : 1;  // IBinder.FLAG_ONEWAY

  const Hook* hook = nullptr;
  if (st->iam_hooks) {
    for (const auto& candidate : g_hooks)
      if (candidate.code == static_cast<jint>(code)) { hook = &candidate; break; }
  }
  const bool active = hook && !st->guest.empty();

  if (env->PushLocalFrame(32) != JNI_OK) return STATUS_NO_MEMORY;
  jobject jin = obtain_parcel(env, st);
  jobject jout = obtain_parcel(env, st);
  binder_status_t result = STATUS_FAILED_TRANSACTION;
  if (jin && jout && copy_to_java(env, st, jin, in)) {
    IamOutcome outcome;
    if (!active) {
      outcome = {IamAction::ForwardJava, static_cast<jint>(code), nullptr};
    } else if (hook->binding) {
      outcome = handle_binding(env, static_cast<jint>(code), jin, jout,
                               st->worker, st->system);
    } else if (call_bridge(env, st, *hook, jin, jout)) {
      outcome = {IamAction::Reply, 0, nullptr};
    } else {
      outcome = {IamAction::ForwardJava, static_cast<jint>(code), nullptr};
    }
    if (!env->ExceptionCheck()) {
      if (outcome.action == IamAction::Reply) {
        if (!has_reply)
          result = STATUS_OK;
        else
          result = copy_from_java(env, st, jout, out) ? STATUS_OK : STATUS_FAILED_TRANSACTION;
      } else {
        const jint target_code = outcome.code > 0 ? outcome.code : static_cast<jint>(code);
        jobject payload = outcome.replacement ? outcome.replacement : jin;
        env->CallVoidMethod(payload, st->seek, 0);
        if (!env->ExceptionCheck() &&
            transact_java(env, st, target_code, payload, jout, reply_flags) &&
            (!has_reply || copy_from_java(env, st, jout, out)))
          result = STATUS_OK;
      }
    }
    if (outcome.replacement) recycle_parcel(env, st, outcome.replacement);
  }
  if (env->ExceptionCheck()) env->ExceptionClear();
  recycle_parcel(env, st, jout);
  recycle_parcel(env, st, jin);
  env->PopLocalFrame(nullptr);
  return result;
}

void destroy(void*) {}

// 0x2da63c: define the AIBinder class and create the local endpoint binder.
bool ensure_local(JNIEnv*, Endpoint* st) {
  if (st->local) return true;
  if (!st->klass) {
    st->klass = AIBinder_Class_define(st->descriptor,
        [](void* args) -> void* { return args; }, destroy, on_transact);
  }
  if (!st->klass) return false;
  st->local = AIBinder_new(st->klass, st);
  return st->local != nullptr;
}

// 0x2da9f4: pin the framework binder as the forwarding target for this endpoint.
bool bind_remote_java(JNIEnv* env, Endpoint* st, jobject java_binder) {
  if (!env || !st || !java_binder) return false;
  BinderRef pinned = pin_binder(env, java_binder);
  if (!pinned) return false;
  if (!AIBinder_isRemote(pinned.get())) return false;
  if (!ensure_local(env, st)) return false;
  // Never bind an endpoint to its own local proxy.
  if (pinned.get() == st->local) return false;
  AIBinder_associateClass(pinned.get(), st->klass);
  jobject global = env->NewGlobalRef(java_binder);
  if (!global) return false;
  if (st->remote_java) env->DeleteGlobalRef(st->remote_java);
  st->remote_java = global;
  st->remote = std::move(pinned);
  return true;
}

// 0x2daad4: ServiceManager.getService(name) -> remote endpoint binder.
jobject service_manager_binder(JNIEnv* env, const char* name) {
  if (!name || !*name) return nullptr;
  jclass sm = find_class(env, "android/os/ServiceManager");
  if (!sm) return nullptr;
  jmethodID get = env->GetStaticMethodID(sm, "getService",
      "(Ljava/lang/String;)Landroid/os/IBinder;");
  if (!get || env->ExceptionCheck()) {
    env->ExceptionClear();
    env->DeleteLocalRef(sm);
    return nullptr;
  }
  jstring key = env->NewStringUTF(name);
  jobject binder = key ? env->CallStaticObjectMethod(sm, get, key) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    binder = nullptr;
  }
  if (key) env->DeleteLocalRef(key);
  env->DeleteLocalRef(sm);
  return binder;
}

// 0x2deb70 table binding: endpoint service name (first, then fallback).
bool build_service_endpoint(JNIEnv* env, Endpoint* st) {
  if (!st) return false;
  if (st->remote_java) return true;
  jobject binder = service_manager_binder(env, st->service1);
  if (!binder && st->service2) binder = service_manager_binder(env, st->service2);
  if (!binder) return false;
  const bool ok = bind_remote_java(env, st, binder);
  env->DeleteLocalRef(binder);
  return ok;
}

// 0x2e1358: Stub.asInterface(local) into holder.<field>.mInstance and verify.
bool install_singleton_endpoint(JNIEnv* env, Endpoint* st, const char* holder_name,
                                const char* static_field, const char* stub_name,
                                const char* as_interface_sig) {
  if (!env || !st || !ensure_local(env, st)) return false;
  jclass holder = find_class(env, holder_name);
  jclass singleton_cls = find_class(env, "android/util/Singleton");
  jclass stub = find_class(env, stub_name);
  jobject singleton = nullptr;
  jobject local_binder = nullptr;
  jobject proxy = nullptr;
  bool ok = false;
  if (holder && singleton_cls && stub) {
    jfieldID sfield = env->GetStaticFieldID(holder, static_field, "Landroid/util/Singleton;");
    if (sfield && !env->ExceptionCheck()) singleton = env->GetStaticObjectField(holder, sfield);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      singleton = nullptr;
    }
    jmethodID as_interface = env->GetStaticMethodID(stub, "asInterface", as_interface_sig);
    jfieldID inst = env->GetFieldID(singleton_cls, "mInstance", "Ljava/lang/Object;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      as_interface = nullptr;
      inst = nullptr;
    }
    if (singleton && as_interface && inst) {
      local_binder = AIBinder_toJavaBinder(env, st->local);
      if (local_binder)
        proxy = env->CallStaticObjectMethod(stub, as_interface, local_binder);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        proxy = nullptr;
      }
      if (proxy) {
        env->MonitorEnter(singleton);
        if (!env->ExceptionCheck()) {
          env->SetObjectField(singleton, inst, proxy);
          env->MonitorExit(singleton);
        } else {
          env->ExceptionClear();
        }
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else {
          jobject check = env->GetObjectField(singleton, inst);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            check = nullptr;
          }
          ok = check && env->IsSameObject(check, proxy) == JNI_TRUE;
          if (check) env->DeleteLocalRef(check);
        }
      }
    }
  }
  if (local_binder) env->DeleteLocalRef(local_binder);
  if (proxy) env->DeleteLocalRef(proxy);
  if (singleton) env->DeleteLocalRef(singleton);
  if (stub) env->DeleteLocalRef(stub);
  if (singleton_cls) env->DeleteLocalRef(singleton_cls);
  if (holder) env->DeleteLocalRef(holder);
  return ok;
}

// 0x2e1658 + 0x2deb70: IActivityManager and IActivityTaskManager endpoints.
bool install_activity_endpoints(JNIEnv* env, jobject app, const char* role,
                                const char* host, const char* guest) {
  bool ok = true;
  Endpoint* activity = get_endpoint(env, "activity");
  if (activity && build_service_endpoint(env, activity)) {
    // Capture the original interface proxy before replacing the singleton.
    // Repeated NC1 calls must keep the original backend, not chain our own
    // endpoint as the delegate.
    if (!activity->system) {
      jclass am = find_class(env, "android/app/ActivityManager");
      jclass singleton_cls = find_class(env, "android/util/Singleton");
      jobject system = nullptr;
      if (am && singleton_cls) {
        jfieldID sf = env->GetStaticFieldID(am, "IActivityManagerSingleton",
            "Landroid/util/Singleton;");
        jobject singleton = (sf && !env->ExceptionCheck())
                                ? env->GetStaticObjectField(am, sf) : nullptr;
        if (env->ExceptionCheck()) { env->ExceptionClear(); singleton = nullptr; }
        jmethodID get = env->GetMethodID(singleton_cls, "get", "()Ljava/lang/Object;");
        if (singleton && get)
          system = env->CallObjectMethod(singleton, get);
        if (env->ExceptionCheck()) { env->ExceptionClear(); system = nullptr; }
        if (system) {
          jobject global = env->NewGlobalRef(system);
          if (global) activity->system = global;
        }
        if (singleton) env->DeleteLocalRef(singleton);
      }
      if (singleton_cls) env->DeleteLocalRef(singleton_cls);
      if (am) env->DeleteLocalRef(am);
    }

    activity->host = host ? host : "";
    activity->guest = guest ? guest : "";
    if (app && role && (strcmp(role, "svc") == 0 || strcmp(role, "rcv") == 0 || strcmp(role, "act") == 0)) {
      jclass ctx_cls = env->GetObjectClass(app);
      jmethodID get_app = ctx_cls ? env->GetMethodID(ctx_cls, "getApplicationContext",
                                                     "()Landroid/content/Context;") : nullptr;
      jobject worker = (get_app && !env->ExceptionCheck()) ? env->CallObjectMethod(app, get_app) : nullptr;
      if (env->ExceptionCheck()) { env->ExceptionClear(); worker = nullptr; }
      if (worker) {
        jobject global = env->NewGlobalRef(worker);
        if (activity->worker) env->DeleteGlobalRef(activity->worker);
        activity->worker = global;
        env->DeleteLocalRef(worker);
      }
      if (ctx_cls) env->DeleteLocalRef(ctx_cls);
    }
    const bool installed = install_singleton_endpoint(env, activity,
        "android/app/ActivityManager", "IActivityManagerSingleton",
        "android/app/IActivityManager$Stub",
        "(Landroid/os/IBinder;)Landroid/app/IActivityManager;");
    if (!installed) ok = false;

    // Publish the Java-side transaction policy state used by dispatchParcel.
    jclass mgr = find_class(env, "com/xrdroid/venture/XrActivityManager");
    jmethodID activate = mgr ? env->GetStaticMethodID(mgr, "activate",
        "(Ljava/lang/String;Ljava/lang/String;Landroid/content/Context;Ljava/lang/Object;)V") : nullptr;
    if (activate && !env->ExceptionCheck()) {
      jstring jg = env->NewStringUTF(activity->guest.c_str());
      jstring jh = env->NewStringUTF(activity->host.c_str());
      env->CallStaticVoidMethod(mgr, activate, jg, jh, activity->worker, activity->system);
      if (env->ExceptionCheck()) env->ExceptionClear();
      if (jg) env->DeleteLocalRef(jg);
      if (jh) env->DeleteLocalRef(jh);
    } else {
      env->ExceptionClear();
    }
    if (mgr) env->DeleteLocalRef(mgr);
  } else {
    ok = false;
  }

  Endpoint* task = get_endpoint(env, "activity_task");
  if (task && build_service_endpoint(env, task)) {
    if (!install_singleton_endpoint(env, task,
        "android/app/ActivityTaskManager", "IActivityTaskManagerSingleton",
        "android/app/IActivityTaskManager$Stub",
        "(Landroid/os/IBinder;)Landroid/app/IActivityTaskManager;"))
      ok = false;
  } else {
    ok = false;
  }
  return ok;
}

// 0x2dea88 / 0x2de994: obtain IActivityClientController from ATMS.
jobject query_activity_client_controller(JNIEnv* env) {
  Endpoint* atms = get_endpoint(env, "activity_task");
  if (!atms || !atms->remote_java) return nullptr;
  jclass atms_stub = find_class(env, "android/app/IActivityTaskManager$Stub");
  if (!atms_stub) return nullptr;
  jfieldID code_field = env->GetStaticFieldID(atms_stub,
      "TRANSACTION_getActivityClientController", "I");
  const jint code = (code_field && !env->ExceptionCheck())
                        ? env->GetStaticIntField(atms_stub, code_field) : -1;
  if (env->ExceptionCheck()) env->ExceptionClear();
  env->DeleteLocalRef(atms_stub);
  if (code <= 0) return nullptr;
  jobject in = obtain_parcel(env, atms);
  jobject out = obtain_parcel(env, atms);
  jmethodID write_token = env->GetMethodID(atms->parcel_cls, "writeInterfaceToken",
                                           "(Ljava/lang/String;)V");
  jmethodID read_int = env->GetMethodID(atms->parcel_cls, "readInt", "()I");
  jmethodID read_binder = env->GetMethodID(atms->parcel_cls, "readStrongBinder",
                                           "()Landroid/os/IBinder;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    write_token = read_int = read_binder = nullptr;
  }
  jobject controller = nullptr;
  bool sent = false;
  if (in && out && write_token && read_int && read_binder) {
    jstring descriptor = env->NewStringUTF("android.app.IActivityTaskManager");
    env->CallVoidMethod(in, write_token, descriptor);
    if (descriptor) env->DeleteLocalRef(descriptor);
    if (!env->ExceptionCheck())
      sent = env->CallBooleanMethod(atms->remote_java, atms->transact, code, in, out, 0) == JNI_TRUE;
    if (!env->ExceptionCheck() && sent) {
      env->CallVoidMethod(out, atms->seek, 0);
      if (!env->ExceptionCheck() && env->CallIntMethod(out, read_int) == 0 &&
          !env->ExceptionCheck())
        controller = env->CallObjectMethod(out, read_binder);
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      controller = nullptr;
    }
  }
  recycle_parcel(env, atms, out);
  recycle_parcel(env, atms, in);
  return controller;
}

// 0x2e0c3c: IActivityClientController endpoint into ActivityClient singleton.
bool install_activity_client_controller(JNIEnv* env) {
  if (g_activity_client_installed) return true;
  jclass holder = find_class(env, "android/app/ActivityClient");
  jclass singleton_cls = find_class(env, "android/util/Singleton");
  jclass ctrl_cls = find_class(env, "android/app/ActivityClient$ActivityClientControllerSingleton");
  jclass stub = find_class(env, "android/app/IActivityClientController$Stub");
  Endpoint* ep = get_endpoint(env, "activity_client");
  bool ok = false;
  if (!holder || !singleton_cls || !ctrl_cls || !stub || !ep) {
    // Framework refs absent: original returns success without installing.
    ok = true;
  } else {
    jfieldID singleton_field = env->GetStaticFieldID(holder, "INTERFACE_SINGLETON",
        "Landroid/app/ActivityClient$ActivityClientControllerSingleton;");
    jobject singleton = (singleton_field && !env->ExceptionCheck())
                            ? env->GetStaticObjectField(holder, singleton_field) : nullptr;
    if (env->ExceptionCheck()) { env->ExceptionClear(); singleton = nullptr; }
    jfieldID known_field = env->GetFieldID(ctrl_cls, "mKnownInstance",
                                           "Landroid/app/IActivityClientController;");
    jfieldID inst_field = env->GetFieldID(singleton_cls, "mInstance", "Ljava/lang/Object;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      known_field = inst_field = nullptr;
    }
    if (!singleton) {
      ok = true;
    } else {
      jobject known = (known_field && !env->ExceptionCheck())
                          ? env->GetObjectField(singleton, known_field) : nullptr;
      if (env->ExceptionCheck()) { env->ExceptionClear(); known = nullptr; }
      jobject instance = (inst_field && !env->ExceptionCheck())
                             ? env->GetObjectField(singleton, inst_field) : nullptr;
      if (env->ExceptionCheck()) { env->ExceptionClear(); instance = nullptr; }
      jobject controller_binder = binder_of_interface(env, known);
      if (!controller_binder) controller_binder = binder_of_interface(env, instance);
      if (!controller_binder) controller_binder = query_activity_client_controller(env);
      if (controller_binder && bind_remote_java(env, ep, controller_binder)) {
        jobject local_binder = AIBinder_toJavaBinder(env, ep->local);
        jmethodID as_interface = env->GetStaticMethodID(stub, "asInterface",
            "(Landroid/os/IBinder;)Landroid/app/IActivityClientController;");
        jobject proxy = (local_binder && as_interface && !env->ExceptionCheck())
                            ? env->CallStaticObjectMethod(stub, as_interface, local_binder) : nullptr;
        if (env->ExceptionCheck()) { env->ExceptionClear(); proxy = nullptr; }
        if (proxy) {
          if (known_field && !env->ExceptionCheck()) {
            env->SetObjectField(singleton, known_field, proxy);
            if (env->ExceptionCheck()) env->ExceptionClear();
          }
          if (inst_field) {
            env->MonitorEnter(singleton);
            if (!env->ExceptionCheck()) {
              env->SetObjectField(singleton, inst_field, proxy);
              env->MonitorExit(singleton);
            } else {
              env->ExceptionClear();
            }
            if (env->ExceptionCheck()) env->ExceptionClear();
          }
          if (!env->ExceptionCheck()) {
            ok = true;
            g_activity_client_installed = true;
          }
        }
        if (proxy) env->DeleteLocalRef(proxy);
        if (local_binder) env->DeleteLocalRef(local_binder);
      }
      if (controller_binder) env->DeleteLocalRef(controller_binder);
      if (known) env->DeleteLocalRef(known);
      if (instance) env->DeleteLocalRef(instance);
    }
    if (singleton) env->DeleteLocalRef(singleton);
  }
  if (stub) env->DeleteLocalRef(stub);
  if (ctrl_cls) env->DeleteLocalRef(ctrl_cls);
  if (singleton_cls) env->DeleteLocalRef(singleton_cls);
  if (holder) env->DeleteLocalRef(holder);
  return ok;
}

// 0x2cb1cc / 0x2cb31c: Huawei HwActivityTaskManager endpoint.
bool install_hw_activity_task_manager(JNIEnv* env) {
  jclass holder = find_class(env, "com/huawei/android/app/HwActivityTaskManager");
  jclass stub = find_class(env, "com/huawei/android/app/IHwActivityTaskManager$Stub");
  if (!holder || !stub) {
    // Not a Huawei framework: original treats missing refs as no-op success.
    if (holder) env->DeleteLocalRef(holder);
    if (stub) env->DeleteLocalRef(stub);
    return true;
  }
  bool ok = true;
  jclass singleton_cls = find_class(env, "android/util/Singleton");
  jfieldID singleton_field = env->GetStaticFieldID(holder, "IActivityTaskManagerSingleton",
                                                   "Landroid/util/Singleton;");
  jobject singleton = (singleton_field && !env->ExceptionCheck())
                          ? env->GetStaticObjectField(holder, singleton_field) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); singleton = nullptr; }
  jobject current = nullptr;
  jfieldID inst_field = singleton_cls
      ? env->GetFieldID(singleton_cls, "mInstance", "Ljava/lang/Object;") : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); inst_field = nullptr; }
  if (singleton && inst_field) {
    current = env->GetObjectField(singleton, inst_field);
    if (env->ExceptionCheck()) { env->ExceptionClear(); current = nullptr; }
  }
  if (current) {
    Endpoint* ep = get_endpoint(env, "hw_atm");
    jobject binder = binder_of_interface(env, current);
    if (!ep || !binder || !bind_remote_java(env, ep, binder)) {
      ok = false;
    } else {
      ok = install_singleton_endpoint(env, ep,
          "com/huawei/android/app/HwActivityTaskManager", "IActivityTaskManagerSingleton",
          "com/huawei/android/app/IHwActivityTaskManager$Stub",
          "(Landroid/os/IBinder;)Lcom/huawei/android/app/IHwActivityTaskManager;");
    }
    if (binder) env->DeleteLocalRef(binder);
  }
  if (current) env->DeleteLocalRef(current);
  if (singleton) env->DeleteLocalRef(singleton);
  if (singleton_cls) env->DeleteLocalRef(singleton_cls);
  env->DeleteLocalRef(stub);
  env->DeleteLocalRef(holder);
  return ok;
}

// 0x2d1fd0: IWindowSession endpoint into WindowManagerGlobal.sWindowSession.
bool install_window_session(JNIEnv* env) {
  if (g_window_session_installed) return true;
  jclass wmg = find_class(env, "android/view/WindowManagerGlobal");
  jclass stub = find_class(env, "android/view/IWindowSession$Stub");
  bool ok = true;
  if (!wmg || !stub) {
    if (wmg) env->DeleteLocalRef(wmg);
    if (stub) env->DeleteLocalRef(stub);
    return true;
  }
  jfieldID session_field = env->GetStaticFieldID(wmg, "sWindowSession",
                                                 "Landroid/view/IWindowSession;");
  jobject current = (session_field && !env->ExceptionCheck())
                        ? env->GetStaticObjectField(wmg, session_field) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); current = nullptr; }
  if (current) {
    Endpoint* ep = get_endpoint(env, "window_session");
    jobject binder = binder_of_interface(env, current);
    if (!ep || !binder || !bind_remote_java(env, ep, binder)) {
      ok = false;
    } else {
      jobject local_binder = AIBinder_toJavaBinder(env, ep->local);
      jmethodID as_interface = env->GetStaticMethodID(stub, "asInterface",
          "(Landroid/os/IBinder;)Landroid/view/IWindowSession;");
      jobject proxy = (local_binder && as_interface && !env->ExceptionCheck())
                          ? env->CallStaticObjectMethod(stub, as_interface, local_binder) : nullptr;
      if (env->ExceptionCheck()) { env->ExceptionClear(); proxy = nullptr; }
      if (proxy && !env->ExceptionCheck()) {
        env->SetStaticObjectField(wmg, session_field, proxy);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          ok = false;
        } else {
          jobject check = env->GetStaticObjectField(wmg, session_field);
          ok = check && env->IsSameObject(check, proxy) == JNI_TRUE;
          if (check) env->DeleteLocalRef(check);
          if (ok) g_window_session_installed = true;
        }
      } else {
        ok = false;
      }
      if (proxy) env->DeleteLocalRef(proxy);
      if (local_binder) env->DeleteLocalRef(local_binder);
    }
    if (binder) env->DeleteLocalRef(binder);
  }
  if (current) env->DeleteLocalRef(current);
  env->DeleteLocalRef(stub);
  env->DeleteLocalRef(wmg);
  return ok;
}

}  // namespace

// 0x2e0a5c: run the endpoint build + install groups in the original order.
bool install_hook_groups(JNIEnv* env, jobject app, const char* role, const char* guest) {
  if (!env || !app || !role) return false;
  if (!guest) guest = "";
  std::lock_guard<std::mutex> guard(g_init_lock);
  char host[256] = {};
  jclass app_cls = env->GetObjectClass(app);
  jmethodID get_pkg = app_cls ? env->GetMethodID(app_cls, "getPackageName",
                                                "()Ljava/lang/String;") : nullptr;
  jstring host_str = (get_pkg && !env->ExceptionCheck())
                         ? static_cast<jstring>(env->CallObjectMethod(app, get_pkg)) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); host_str = nullptr; }
  if (host_str) {
    const char* utf = env->GetStringUTFChars(host_str, nullptr);
    if (utf) {
      snprintf(host, sizeof(host), "%s", utf);
      env->ReleaseStringUTFChars(host_str, utf);
    }
    env->DeleteLocalRef(host_str);
  }
  if (app_cls) env->DeleteLocalRef(app_cls);
  if (!host[0]) return false;

  if (g_groups_installed) {
    // An anonymous install in a host-process panel (no slot record yet) is
    // completed once the Activity envelope names the guest.
    if (g_installed_guest != guest && !g_installed_guest.empty()) return false;
    if (g_installed_guest != guest) g_installed_guest = guest;
    // Repeated NC1 refreshes the guest identity and repairs displaced
    // package endpoints.
    const bool activity = install_activity_endpoints(env, app, role, host, guest);
    if (env->ExceptionCheck()) env->ExceptionClear();
    const bool repaired = publish_package_manager(env, app);
    if (env->ExceptionCheck()) env->ExceptionClear();
    return activity || repaired;
  }

  // 0x2deb70 + 0x2e1658: IActivityManager / IActivityTaskManager.
  const bool activity = install_activity_endpoints(env, app, role, host, guest);
  if (env->ExceptionCheck()) env->ExceptionClear();
  // 0x2e0c3c: IActivityClientController.
  const bool client = install_activity_client_controller(env);
  if (env->ExceptionCheck()) env->ExceptionClear();
  // 0x2cb31c: Huawei HwActivityTaskManager (absent on non-Huawei builds).
  const bool hw = install_hw_activity_task_manager(env);
  if (env->ExceptionCheck()) env->ExceptionClear();
  // 0x2cb740: IPackageManager.
  const bool packages = publish_package_manager(env, app);
  if (env->ExceptionCheck()) env->ExceptionClear();
  // 0x2d1fd0: IWindowSession.
  const bool window = install_window_session(env);
  if (env->ExceptionCheck()) env->ExceptionClear();
  // 0x2e174c: mark the install groups complete.
  g_groups_installed = true;
  g_installed_guest = guest;
  __android_log_print(ANDROID_LOG_INFO, "XrGame",
                      "nativeExc(1) hooks activity=%d client=%d hw=%d packages=%d window=%d",
                      int(activity), int(client), int(hw), int(packages), int(window));
  return activity || client || hw || packages || window;
}

}  // namespace desk::host
