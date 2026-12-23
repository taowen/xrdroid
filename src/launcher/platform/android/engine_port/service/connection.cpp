// SPDX-License-Identifier: GPL-3.0-or-later
#include <jni.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif
#include <algorithm>
#include <mutex>
#include <vector>

namespace {
// Android's ServiceDispatcher retains the adapter during the registration.
// Weak references let framework Context cleanup collect forgotten connections.
struct Registration {
  jweak adapter;
  bool accepted;
  jobject local;  // No Android ServiceDispatcher owns an in-process registration.
};
std::mutex connections_mutex;
std::vector<Registration> connections;

void prune(JNIEnv* env) {
  auto end = std::remove_if(connections.begin(), connections.end(), [&](const auto& r) {
    if (!env->IsSameObject(r.adapter, nullptr)) return false;
    env->DeleteWeakGlobalRef(r.adapter);
    return true;
  });
  connections.erase(end, connections.end());
}

auto find_registration(JNIEnv* env, jobject adapter) {
  return std::find_if(connections.begin(), connections.end(), [&](const auto& r) {
    return env->IsSameObject(r.adapter, adapter);
  });
}
}  // namespace

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrServiceConnection_register(
    JNIEnv* env, jobject self, jstring package, jstring service) {
  // libnative 0x16695c..0x1669e8 stores ComponentName(package, class)
  // separately from the actual service binder.
  jobject name = nullptr;
  if (package && service) {
    jclass type = env->FindClass("android/content/ComponentName");
    if (!type) return nullptr;
    auto ctor = env->GetMethodID(type, "<init>", "(Ljava/lang/String;Ljava/lang/String;)V");
    if (!ctor) return nullptr;
    name = env->NewObject(type, ctor, package, service);
    if (!name || env->ExceptionCheck()) return nullptr;
  }
  auto weak = env->NewWeakGlobalRef(self);
  if (!weak) return nullptr;
  std::lock_guard<std::mutex> lock(connections_mutex);
  prune(env);
  connections.push_back({weak, false, nullptr});
  return name;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrServiceConnection_finish(JNIEnv* env, jobject self, jboolean accepted, jboolean local) {
  std::lock_guard<std::mutex> lock(connections_mutex);
  auto it = find_registration(env, self);
  if (it == connections.end()) return JNI_FALSE; // detached during bind
  if (accepted && (!local || (it->local = env->NewGlobalRef(self)))) {
    it->accepted = true;
    return JNI_TRUE;
  }
  env->DeleteWeakGlobalRef(it->adapter);
  connections.erase(it);
  return JNI_FALSE;
}

extern "C" JNIEXPORT jobjectArray JNICALL
Java_com_xrdroid_venture_XrServiceConnection_detach(
    JNIEnv* env, jclass type, jobject host, jobject client) {
  auto context = env->GetFieldID(type, "host", "Landroid/content/Context;");
  if (!context) return nullptr;
  auto receiver = env->GetFieldID(type, "client", "Landroid/content/ServiceConnection;");
  if (!receiver) return nullptr;

  std::lock_guard<std::mutex> lock(connections_mutex);
  prune(env);
  std::vector<size_t> selected;
  std::vector<jobject> bound;
  for (size_t i = 0; i < connections.size(); ++i) {
    auto& r = connections[i];
    auto adapter = env->NewLocalRef(r.adapter);
    if (!adapter) {
      if (env->ExceptionCheck()) return nullptr;
      continue;
    }
    auto owner = env->GetObjectField(adapter, context);
    auto callback = env->GetObjectField(adapter, receiver);
    bool match = host ? env->IsSameObject(host, owner) &&
                            (!client || env->IsSameObject(client, callback))
                      : !client;  // worker exit
    env->DeleteLocalRef(owner);
    env->DeleteLocalRef(callback);
    if (match) selected.push_back(i);
    if (match && r.accepted) bound.push_back(adapter);
    else env->DeleteLocalRef(adapter);
  }
  if (selected.empty()) return nullptr;
  // An empty array means finish() will release an in-flight bind. Null
  // means this is an unrelated system connection owned by the base Context.
  auto result = env->NewObjectArray(static_cast<jsize>(bound.size()), type, nullptr);
  if (!result) return nullptr;
  for (size_t i = 0; i < bound.size(); ++i) {
    env->SetObjectArrayElement(result, static_cast<jsize>(i), bound[i]);
    if (env->ExceptionCheck()) return nullptr;
  }
  for (auto i = selected.rbegin(); i != selected.rend(); ++i) {
    if (connections[*i].local) env->DeleteGlobalRef(connections[*i].local);
    env->DeleteWeakGlobalRef(connections[*i].adapter);
    connections.erase(connections.begin() + *i);
  }
  return result;
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrServiceConnection_publish(
    JNIEnv* env, jobject self, jint event, jobject binder, jobject actual) {
  static constexpr const char* methods[] = {
      nullptr, "onServiceConnected", "onServiceDisconnected", "onBindingDied", "onNullBinding"};
  if (event < 1 || event > 4) return;
  {
    std::lock_guard<std::mutex> lock(connections_mutex);
    if (find_registration(env, self) == connections.end()) return;
  }
  // Never call into the guest under the registry lock. The adapter is a
  // strong JNI local for the duration of this callback, including reentry.
  auto type = env->GetObjectClass(self);
  if (!type) return;
  auto receiver = env->GetFieldID(type, "client", "Landroid/content/ServiceConnection;");
  if (!receiver) return;
  auto component = env->GetFieldID(type, "guest", "Landroid/content/ComponentName;");
  if (!component) return;
  auto iface = env->FindClass("android/content/ServiceConnection");
  if (!iface) return;
  auto callback = env->GetMethodID(iface, methods[event], event == 1
      ? "(Landroid/content/ComponentName;Landroid/os/IBinder;)V"
      : "(Landroid/content/ComponentName;)V");
  if (!callback) return;
  auto client = env->GetObjectField(self, receiver);
  auto name = env->GetObjectField(self, component);
  bool routed = name != nullptr;
  if (!routed) name = actual;
  if (event == 1) env->CallVoidMethod(client, callback, name, binder);
  else env->CallVoidMethod(client, callback, name);
#ifdef __ANDROID__
  if (routed && !env->ExceptionCheck())
    __android_log_print(ANDROID_LOG_INFO, "XrGame",
                        "Guest service connection delivered event=%d binder=%d", event, binder != nullptr);
#endif
}
