// SPDX-License-Identifier: GPL-3.0-or-later
// Native IActivityManager endpoint and generic (interface, transaction) hook
// dispatcher (libnative 0x2da63c / 0x2dacb8 / 0x2e1358 / 0x1c5428).
#include "binding_endpoint.h"
#include "binder_identity.h"

#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/binder_parcel_jni.h>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <vector>

namespace desk::host {
namespace {

struct Endpoint {
  JavaVM* vm = nullptr;
  jclass parcel_cls = nullptr;
  jclass manager_cls = nullptr;
  jmethodID obtain = nullptr;
  jmethodID seek = nullptr;
  jmethodID recycle = nullptr;
  jmethodID as_binder = nullptr;
  jmethodID transact = nullptr;
  jmethodID dispatch = nullptr;
  jobject system = nullptr;
  jobject worker = nullptr;
  std::string host;
  std::string guest;
  BinderRef remote;
  AIBinder_Class* klass = nullptr;
  AIBinder* local = nullptr;
  AParcel* (*from_java)(JNIEnv*, jobject) = nullptr;
  int32_t (*get_size)(const AParcel*) = nullptr;
  binder_status_t (*append)(const AParcel*, AParcel*, int32_t, int32_t) = nullptr;
};

struct Hook {
  const char* name;
  jint code = -1;
  bool binding = false;
  jstring op = nullptr;
};

Endpoint* g_endpoint = nullptr;
std::vector<Hook> g_hooks;
std::mutex g_init_lock;

struct Thread {
  JNIEnv* env = nullptr;
  bool attached = false;
  explicit Thread(JavaVM* vm) {
    if (!vm) return;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED)
      attached = vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
  }
  ~Thread() {
    if (attached) g_endpoint && g_endpoint->vm && g_endpoint->vm->DetachCurrentThread();
  }
};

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
  st->from_java = reinterpret_cast<decltype(st->from_java)>(
      dlsym(RTLD_DEFAULT, "AParcel_fromJavaParcel"));
  st->get_size = reinterpret_cast<decltype(st->get_size)>(
      dlsym(RTLD_DEFAULT, "AParcel_getDataSize"));
  st->append = reinterpret_cast<decltype(st->append)>(
      dlsym(RTLD_DEFAULT, "AParcel_appendFrom"));
  if (!st->from_java || !st->get_size || !st->append) return false;
  auto parcel = env->FindClass("android/os/Parcel");
  auto manager = env->FindClass("com/xrdroid/venture/XrActivityManager");
  auto iface = env->FindClass("android/os/IInterface");
  auto binder = env->FindClass("android/os/IBinder");
  if (!parcel || !manager || !iface || !binder) return false;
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
  return st->obtain && st->seek && st->recycle && st->as_binder && st->transact && st->dispatch;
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

bool transact_java(JNIEnv* env, Endpoint* st, jint code, jobject in, jobject out) {
  auto binder = env->CallObjectMethod(st->system, st->as_binder);
  if (!binder || env->ExceptionCheck()) return false;
  bool ok = env->CallBooleanMethod(binder, st->transact, code, in, out, 0);
  env->DeleteLocalRef(binder);
  return ok && !env->ExceptionCheck();
}

binder_status_t forward_raw(Endpoint* st, transaction_code_t code, const AParcel* in,
                            AParcel* out, int flags) {
  if (!st->remote) return STATUS_UNKNOWN_TRANSACTION;
  const int32_t in_size = st->get_size(in);
  AParcel* txn = nullptr;
  binder_status_t status = AIBinder_prepareTransaction(st->remote.get(), &txn);
  if (status != STATUS_OK || !txn) return status;
  if (in_size > 0) {
    status = st->append(in, txn, 0, in_size);
    if (status == STATUS_OK) status = AParcel_setDataPosition(txn, 0);
    if (status != STATUS_OK) {
      AParcel_delete(txn);
      return status;
    }
  }
  AParcel* reply = nullptr;
  status = AIBinder_transact(st->remote.get(), code, &txn, &reply, flags);
  if (out && status == STATUS_OK && reply) {
    const int32_t reply_size = st->get_size(reply);
    if (reply_size > 0) st->append(reply, out, 0, reply_size);
  }
  if (reply) AParcel_delete(reply);
  return status;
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
  (void)binder;
  auto* st = g_endpoint;
  if (!st) return STATUS_UNKNOWN_TRANSACTION;
  Thread thread(st->vm);
  auto env = thread.env;
  if (!env || !in) return STATUS_BAD_VALUE;
  if (!out) return forward_raw(st, code, in, out, FLAG_ONEWAY);

  const Hook* hook = nullptr;
  for (const auto& candidate : g_hooks)
    if (candidate.code == static_cast<jint>(code)) { hook = &candidate; break; }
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
        result = copy_from_java(env, st, jout, out) ? STATUS_OK : STATUS_FAILED_TRANSACTION;
      } else {
        const jint target_code = outcome.code > 0 ? outcome.code : static_cast<jint>(code);
        jobject payload = outcome.replacement ? outcome.replacement : jin;
        env->CallVoidMethod(payload, st->seek, 0);
        if (!env->ExceptionCheck() &&
            transact_java(env, st, target_code, payload, jout) &&
            copy_from_java(env, st, jout, out))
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

void register_hook(JNIEnv* env, jclass stub, const char* name, bool binding) {
  jint code = transaction_code(env, stub, name);
  if (code <= 0 && name == std::string("bindIsolatedService"))
    code = transaction_code(env, stub, "bindServiceInstance");
  if (code <= 0) return;
  for (const auto& existing : g_hooks)
    if (existing.code == code) return;
  Hook hook{name, code, binding, env->NewStringUTF(name)};
  if (!hook.op) { env->ExceptionClear(); return; }
  g_hooks.push_back(hook);
}

bool init_hooks(JNIEnv* env) {
  if (!g_hooks.empty()) return true;
  auto stub = env->FindClass("android/app/IActivityManager$Stub");
  if (!stub) { env->ExceptionClear(); return false; }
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
  return !g_hooks.empty();
}

}  // namespace

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrActivityManager_createEndpoint(JNIEnv* env, jclass,
    jobject worker, jstring host, jstring guest, jobject system) {
  std::lock_guard<std::mutex> guard(g_init_lock);
  if (!system || !host || !guest) return nullptr;
  if (!g_endpoint) {
    auto* st = new Endpoint();
    if (env->GetJavaVM(&st->vm) != JNI_OK) { delete st; return nullptr; }
    if (!init_parcel_api(env, st) || !init_binding_hooks(env) || !init_hooks(env)) {
      delete st;
      return nullptr;
    }
    st->system = env->NewGlobalRef(system);
    st->worker = worker ? env->NewGlobalRef(worker) : nullptr;
    const char* h = env->GetStringUTFChars(host, nullptr);
    const char* g = env->GetStringUTFChars(guest, nullptr);
    if (!h || !g) {
      env->ExceptionClear();
      if (h) env->ReleaseStringUTFChars(host, h);
      if (g) env->ReleaseStringUTFChars(guest, g);
      delete st;
      return nullptr;
    }
    st->host = h;
    st->guest = g;
    env->ReleaseStringUTFChars(host, h);
    env->ReleaseStringUTFChars(guest, g);
    st->klass = AIBinder_Class_define("android.app.IActivityManager",
        [](void* args) -> void* { return args; }, destroy, on_transact);
    if (!st->klass) { delete st; return nullptr; }
    auto binder = env->CallObjectMethod(system, st->as_binder);
    if (!binder) { delete st; return nullptr; }
    st->remote = pin_binder(env, binder);
    env->DeleteLocalRef(binder);
    if (!st->remote) { delete st; return nullptr; }
    // AIBinder_prepareTransaction needs an associated class on remote binders.
    AIBinder_associateClass(st->remote.get(), st->klass);
    st->local = AIBinder_new(st->klass, st);
    if (!st->local) { delete st; return nullptr; }
    g_endpoint = st;
  } else {
    const char* g = env->GetStringUTFChars(guest, nullptr);
    if (g) {
      g_endpoint->guest = g;
      env->ReleaseStringUTFChars(guest, g);
    }
    if (worker) {
      if (g_endpoint->worker) env->DeleteGlobalRef(g_endpoint->worker);
      g_endpoint->worker = env->NewGlobalRef(worker);
    }
  }
  return AIBinder_toJavaBinder(env, g_endpoint->local);
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrActivityManager_clearEndpoint(JNIEnv*, jclass) {
  std::lock_guard<std::mutex> guard(g_init_lock);
  if (g_endpoint) g_endpoint->guest.clear();
}

}  // namespace desk::host
