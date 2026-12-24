// SPDX-License-Identifier: GPL-3.0-or-later
#include "package_endpoint.h"
#include "jni_support.h"

#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel_jni.h>
#include <dlfcn.h>
#include <string>

namespace desk::host {
namespace {

struct Endpoint {
  JavaVM* vm;
  jclass type, parcel;
  jfieldID local, selected, system, user;
  jmethodID as_binder, transact, obtain, recycle, position, seek;
  AIBinder_Class* binder;
  AParcel* (*from_java)(JNIEnv*, jobject);
  int32_t (*size)(const AParcel*);
  binder_status_t (*append)(const AParcel*, AParcel*, int32_t, int32_t);
  jint oneway[4];
} api{};

bool forward(JNIEnv* env, jobject self, jint code, jobject data, jobject reply, jint flags) {
  auto original = env->GetObjectField(self, api.system);
  if (!original || env->ExceptionCheck()) return false;
  auto remote = env->CallObjectMethod(original, api.as_binder);
  if (!remote || env->ExceptionCheck()) return false;
  return env->CallBooleanMethod(remote, api.transact, code, data, reply, flags);
}

void recycle(JNIEnv* env, jobject parcel) {
  auto pending = env->ExceptionOccurred();
  if (pending) env->ExceptionClear();
  env->CallVoidMethod(parcel, api.recycle);
  if (pending) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->Throw(pending);
    env->DeleteLocalRef(pending);
  }
}

bool transact(JNIEnv* env, jobject self, jint code, jobject data, jobject reply, jint flags) {
  auto archive = env->GetObjectField(self, api.local);
  if (!archive && !env->ExceptionCheck()) archive = env->GetStaticObjectField(api.type, api.selected);
  if (env->ExceptionCheck()) return false;
  if (!archive) return forward(env, self, code, data, reply, flags);
  auto user = env->GetIntField(self, api.user);
  auto start = env->CallIntMethod(data, api.position);
  if (env->ExceptionCheck()) return false;
  auto decision = dispatch_package_query(env, api.type, code, archive, data,
      flags & FLAG_ONEWAY ? nullptr : reply, user);
  if (!env->ExceptionCheck()) env->CallVoidMethod(data, api.seek, start);
  if (decision.action == PackageAction::Rewrite) {
    auto edited = decision.replacement;
    if (!edited) return false;
    if (!env->ExceptionCheck()) env->CallVoidMethod(edited, api.seek, 0);
    bool ok = !env->ExceptionCheck() && forward(env, self, code, edited, reply, flags);
    recycle(env, edited);
    return ok;
  }
  if (env->ExceptionCheck()) return false;
  return decision.action == PackageAction::Reply || forward(env, self, code, data, reply, flags);
}

// Binder can release its last strong reference on a non-Java thread.
struct Thread {
  JNIEnv* env = nullptr;
  bool attached = false;
  Thread() {
    if (api.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED)
      attached = api.vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
  }
  ~Thread() { if (attached) api.vm->DetachCurrentThread(); }
};

void destroy(void* state) {
  Thread thread;
  if (thread.env) thread.env->DeleteGlobalRef(static_cast<jobject>(state));
}

// appendFrom copies the Binder object table too. Marshalling to raw bytes
// would drop file descriptors and embedded strong references.
struct Buffer {
  JNIEnv* env;
  jobject parcel;
  AParcel* native;
  explicit Buffer(JNIEnv* e) : env(e), parcel(e->CallStaticObjectMethod(api.parcel, api.obtain)),
      native(parcel ? api.from_java(e, parcel) : nullptr) {}
  ~Buffer() {
    if (native) AParcel_delete(native);
    if (parcel) recycle(env, parcel);
  }
};

binder_status_t transfer(JNIEnv* env, jobject self, jint code, const AParcel* in, AParcel* out) {
  Buffer data(env);
  if (!data.native) return STATUS_NO_MEMORY;
  auto status = api.append(in, data.native, 0, api.size(in));
  if (status != STATUS_OK) return status;
  status = AParcel_setDataPosition(data.native, 0);
  if (status != STATUS_OK) return status;
  // The NDK callback does not expose flags. Use the device's transaction
  // fields for the one-way calls in the generated IPackageManager client.
  for (auto one : api.oneway) {
    if (code == one)
      return transact(env, self, code, data.parcel, nullptr, FLAG_ONEWAY) ? STATUS_OK : STATUS_UNKNOWN_TRANSACTION;
  }
  if (!out) return STATUS_BAD_VALUE;
  Buffer reply(env);
  if (!reply.native) return STATUS_NO_MEMORY;
  if (!transact(env, self, code, data.parcel, reply.parcel, 0)) return STATUS_UNKNOWN_TRANSACTION;
  if (env->ExceptionCheck()) return STATUS_FAILED_TRANSACTION;
  return api.append(reply.native, out, 0, api.size(reply.native));
}

binder_status_t receive(AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel* out) {
  Thread thread;
  auto env = thread.env;
  auto state = static_cast<jobject>(AIBinder_getUserData(binder));
  if (!env || !state || !in) return STATUS_BAD_VALUE;
  if (env->PushLocalFrame(32) != JNI_OK) return STATUS_NO_MEMORY;
  auto status = transfer(env, state, code, in, out);
  if (env->ExceptionCheck()) {
    clear_exception(env, "IPackageManager transaction");
    status = STATUS_FAILED_TRANSACTION;
  }
  env->PopLocalFrame(nullptr);
  return status;
}

}  // namespace

bool init_package_endpoint(JNIEnv* env, jclass type, jclass stub, jclass parcel) {
  if (env->GetJavaVM(&api.vm) != JNI_OK) return false;
  api.type = static_cast<jclass>(env->NewGlobalRef(type));
  api.parcel = static_cast<jclass>(env->NewGlobalRef(parcel));
  auto iface = env->FindClass("android/os/IInterface");
  auto binder = iface ? env->FindClass("android/os/IBinder") : nullptr;
  if (!binder) return false;
  constexpr auto sig = "Lcom/xrdroid/venture/XrArchivePackages$Snapshot;";
  api.local = env->GetFieldID(type, "local", sig);
  if (!api.local) return false;
  api.selected = env->GetStaticFieldID(type, "selected", sig);
  if (!api.selected) return false;
  api.system = env->GetFieldID(type, "system", "Landroid/os/IInterface;");
  if (!api.system) return false;
  api.user = env->GetFieldID(type, "user", "I");
  if (!api.user) return false;
  api.as_binder = env->GetMethodID(iface, "asBinder", "()Landroid/os/IBinder;");
  if (!api.as_binder) return false;
  api.transact = env->GetMethodID(binder, "transact", "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z");
  if (!api.transact) return false;
  api.position = env->GetMethodID(parcel, "dataPosition", "()I");
  if (!api.position) return false;
  api.seek = env->GetMethodID(parcel, "setDataPosition", "(I)V");
  if (!api.seek) return false;
  api.obtain = env->GetStaticMethodID(parcel, "obtain", "()Landroid/os/Parcel;");
  if (!api.obtain) return false;
  api.recycle = env->GetMethodID(parcel, "recycle", "()V");
  if (!api.recycle) return false;
  api.from_java = reinterpret_cast<decltype(api.from_java)>(dlsym(RTLD_DEFAULT, "AParcel_fromJavaParcel"));
  api.size = reinterpret_cast<decltype(api.size)>(dlsym(RTLD_DEFAULT, "AParcel_getDataSize"));
  api.append = reinterpret_cast<decltype(api.append)>(dlsym(RTLD_DEFAULT, "AParcel_appendFrom"));
  if (!api.from_java || !api.size || !api.append) return true;
  int index = 0;
  for (auto name : {"notifyDataChange", "notifyDexLoad", "notifyPackageUse", "registerDexModule"}) {
    auto field = std::string("TRANSACTION_") + name;
    auto id = env->GetStaticFieldID(stub, field.c_str(), "I");
    if (!id) {
      clear_exception(env, field.c_str());
      continue;
    }
    api.oneway[index++] = env->GetStaticIntField(stub, id);
  }
  api.binder = AIBinder_Class_define("android.content.pm.IPackageManager",
      [](void* state) { return state; }, destroy, receive);
  return api.binder != nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrArchivePackages_newEndpoint(JNIEnv* env, jobject self) {
  if (!api.binder) return nullptr;
  auto state = env->NewGlobalRef(self);
  if (!state) return nullptr;
  auto binder = AIBinder_new(api.binder, state);
  if (!binder) {
    env->DeleteGlobalRef(state);
    return nullptr;
  }
  auto result = AIBinder_toJavaBinder(env, binder);
  AIBinder_decStrong(binder);
  return result;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrArchivePackages_owner(JNIEnv* env, jclass, jobject endpoint) {
  if (!api.binder || !endpoint) return nullptr;
  auto binder = AIBinder_fromJavaBinder(env, endpoint);
  if (!binder) return nullptr;
  auto state = AIBinder_getClass(binder) == api.binder ? AIBinder_getUserData(binder) : nullptr;
  auto result = state ? env->NewLocalRef(static_cast<jobject>(state)) : nullptr;
  AIBinder_decStrong(binder);
  return result;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrArchivePackages_onTransact(JNIEnv* env, jobject self, jint code,
    jobject data, jobject reply, jint flags) {
  return transact(env, self, code, data, reply, flags);
}

}  // namespace desk::host
