// SPDX-License-Identifier: GPL-3.0-or-later
#include "binding_connections.h"
#include "../binder_identity.h"
#include <android/binder_parcel.h>
#include <mutex>
#include <string>

namespace desk::host {
namespace {
struct {
  JavaVM* vm;
  AIBinder_Class* type;
  jclass stub, component;
  jmethodID as_interface, connected, component_ctor, unbind;
  transaction_code_t connected_code;
} api{};

struct Connection {
  BinderRef original;
  std::string package, service, isolation;
  // ComponentName reported back to the client is the one carried by the
  // original bind Intent (0x25c090 stores the source package/class pair),
  // not the normalized ServiceInfo name used for slot selection.
  std::string callback_package, callback_class;
};

// The system owns each live callback. A weak index avoids retaining forgotten
// clients or failed binds. Promote before consulting any Connection state.
struct DropWeak {
  void operator()(AIBinder_Weak* p) const { AIBinder_Weak_delete(p); }
};
std::mutex lock;
std::vector<std::unique_ptr<AIBinder_Weak, DropWeak>> records;

struct Thread {
  JNIEnv* env = nullptr;
  bool attached = false;
  Thread() {
    if (api.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED)
      attached = api.vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
  }
  ~Thread() { if (attached) api.vm->DetachCurrentThread(); }
};

jobject connection(JNIEnv* env, AIBinder* binder) {
  auto token = AIBinder_toJavaBinder(env, binder);
  return token ? env->CallStaticObjectMethod(api.stub, api.as_interface, token) : nullptr;
}

bool discard_string(void* state, int32_t size, char** value) {
  if (size <= 0 || size > 4096) return false;
  auto& buffer = *static_cast<std::string*>(state);
  buffer.resize(size);
  *value = buffer.data();
  return true;
}

// IServiceConnection.connected(ComponentName, IBinder, boolean). Only the
// component changes. The Framework dispatcher owns executor and death handling.
binder_status_t receive(AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel*) {
  if (code != api.connected_code) return STATUS_UNKNOWN_TRANSACTION;
  int32_t present;
  std::string discarded;
  if (AParcel_readInt32(in, &present) != STATUS_OK || present != 1 ||
      AParcel_readString(in, &discarded, discard_string) != STATUS_OK ||
      AParcel_readString(in, &discarded, discard_string) != STATUS_OK) return STATUS_BAD_VALUE;
  AIBinder* raw = nullptr;
  if (AParcel_readStrongBinder(in, &raw) != STATUS_OK) return STATUS_BAD_VALUE;
  BinderRef service(raw);
  bool dead;
  if (AParcel_readBool(in, &dead) != STATUS_OK) return STATUS_BAD_VALUE;
  auto& record = *static_cast<Connection*>(AIBinder_getUserData(binder));
  Thread thread;
  auto env = thread.env;
  if (!env || env->PushLocalFrame(12) < 0) return STATUS_NO_MEMORY;
  auto client = connection(env, record.original.get());
  const auto& component_package =
      record.callback_package.empty() ? record.package : record.callback_package;
  const auto& component_class =
      record.callback_class.empty() ? record.service : record.callback_class;
  auto pkg = client ? env->NewStringUTF(component_package.c_str()) : nullptr;
  auto cls = pkg ? env->NewStringUTF(component_class.c_str()) : nullptr;
  auto name = cls ? env->NewObject(api.component, api.component_ctor, pkg, cls) : nullptr;
  auto value = name && service ? AIBinder_toJavaBinder(env, service.get()) : nullptr;
  bool ok = name && (!service || value);
  if (ok) env->CallVoidMethod(client, api.connected, name, value, static_cast<jboolean>(dead));
  if (env->ExceptionCheck()) { env->ExceptionClear(); ok = false; }
  env->PopLocalFrame(nullptr);
  // A dead or null binding retires this mapping; the next bind must create a
  // fresh connection proxy instead of reusing a stale callback record.
  if (!service || dead) {
    std::lock_guard<std::mutex> guard(lock);
    for (auto it = records.begin(); it != records.end(); ++it) {
      BinderRef candidate(AIBinder_Weak_promote(it->get()));
      if (candidate.get() == binder) { records.erase(it); break; }
    }
  }
  return ok ? STATUS_OK : STATUS_FAILED_TRANSACTION;
}

bool copy(JNIEnv* env, jstring value, std::string& result) {
  if (!value) return false;
  auto text = env->GetStringUTFChars(value, nullptr);
  if (!text) return false;
  result.assign(text);
  env->ReleaseStringUTFChars(value, text);
  return true;
}
}  // namespace

bool init_connections(JNIEnv* env, jclass manager) {
  if (env->GetJavaVM(&api.vm) != JNI_OK) return false;
  auto stub = env->FindClass("android/app/IServiceConnection$Stub");
  auto iface = stub ? env->FindClass("android/app/IServiceConnection") : nullptr;
  auto component = iface ? env->FindClass("android/content/ComponentName") : nullptr;
  if (!component) return false;
  api.stub = static_cast<jclass>(env->NewGlobalRef(stub));
  if (!api.stub) return false;
  api.component = static_cast<jclass>(env->NewGlobalRef(component));
  if (!api.component) return false;
  auto field = env->GetStaticFieldID(stub, "TRANSACTION_connected", "I");
  if (!field) return false;
  api.connected_code = env->GetStaticIntField(stub, field);
  api.as_interface = env->GetStaticMethodID(stub, "asInterface", "(Landroid/os/IBinder;)Landroid/app/IServiceConnection;");
  if (!api.as_interface) return false;
  api.component_ctor = env->GetMethodID(component, "<init>", "(Ljava/lang/String;Ljava/lang/String;)V");
  if (!api.component_ctor) return false;
  api.connected = env->GetMethodID(iface, "connected", "(Landroid/content/ComponentName;Landroid/os/IBinder;Z)V");
  if (!api.connected) return false;
  api.unbind = env->GetMethodID(manager, "unbindService", "(Landroid/app/IServiceConnection;)Z");
  if (!api.unbind) return false;
  api.type = AIBinder_Class_define("android.app.IServiceConnection", [](void* p) { return p; },
      [](void* p) { delete static_cast<Connection*>(p); }, receive);
  return api.type != nullptr;
}

jobject map_connection(JNIEnv* env, jobject original, jstring package, jstring service,
                       jstring isolation, jstring callback_package, jstring callback_class) {
  auto next = std::make_unique<Connection>();
  next->original = pin_binder(env, original);
  if (!next->original || !copy(env, package, next->package) || !copy(env, service, next->service) ||
      (isolation && !copy(env, isolation, next->isolation))) return nullptr;
  if (!copy(env, callback_package, next->callback_package) ||
      !copy(env, callback_class, next->callback_class)) return nullptr;
  if (next->callback_package.empty()) next->callback_package = next->package;
  if (next->callback_class.empty()) next->callback_class = next->service;
  BinderRef mapped;
  {
    std::lock_guard<std::mutex> guard(lock);
    for (auto it = records.begin(); it != records.end();) {
      BinderRef candidate(AIBinder_Weak_promote(it->get()));
      if (!candidate) { it = records.erase(it); continue; }
      auto& row = *static_cast<Connection*>(AIBinder_getUserData(candidate.get()));
      if (!AIBinder_isAlive(row.original.get())) { it = records.erase(it); continue; }
      if (row.original == next->original && row.package == next->package &&
          row.service == next->service && row.isolation == next->isolation &&
          row.callback_package == next->callback_package &&
          row.callback_class == next->callback_class) {
        mapped = std::move(candidate);
        break;
      }
      ++it;
    }
    if (!mapped) {
      mapped.reset(AIBinder_new(api.type, next.get()));
      if (!mapped) return nullptr;
      next.release();
      records.emplace_back(AIBinder_Weak_new(mapped.get()));
      if (!records.back()) { records.pop_back(); return nullptr; }
    }
  }
  return AIBinder_toJavaBinder(env, mapped.get());
}

int unbind_connections(JNIEnv* env, jobject system, jobject original) {
  auto client = pin_binder(env, original);
  if (!client) return -1;
  std::vector<BinderRef> found;
  {
    std::lock_guard<std::mutex> guard(lock);
    for (auto it = records.begin(); it != records.end();) {
      BinderRef candidate(AIBinder_Weak_promote(it->get()));
      if (!candidate) { it = records.erase(it); continue; }
      auto& row = *static_cast<Connection*>(AIBinder_getUserData(candidate.get()));
      if (row.original != client) { ++it; continue; }
      found.push_back(std::move(candidate));
      it = records.erase(it);
    }
  }
  if (found.empty()) return -1;
  bool accepted = false;
  for (auto& item : found) {
    auto remote = connection(env, item.get());
    if (!remote) continue;
    jboolean result = env->CallBooleanMethod(system, api.unbind, remote);
    env->DeleteLocalRef(remote);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      continue;
    }
    accepted = accepted || result == JNI_TRUE;
  }
  return accepted ? 1 : 0;
}
}  // namespace desk::host
