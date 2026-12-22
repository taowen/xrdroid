// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/dispatcher.h"
#include "bridge.h"
#include "../core/slot_limits.h"

namespace venture::private_app {
namespace {
jobject snapshot(JNIEnv* env, const Session& s) {
  auto cls = env->FindClass("com/xrdroid/venture/XrRuntime$Session");
  if (!cls) return nullptr;
  auto init = env->GetMethodID(cls, "<init>",
      "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
      "Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;"
      "Ljava/lang/String;Ljava/lang/String;)V");
  if (!init) return nullptr;
  jvalue fields[10]{};
  int i = 0;
  for (const auto* field : {&s.pkg, &s.entry, &s.implementation, &s.application,
                            &s.category, &s.image, &s.id, &s.root, &s.factory,
                            &s.profile}) {
    auto value = android::java_string(env, *field);
    if (!value) return nullptr;
    fields[i++].l = value;
  }
  return env->NewObjectA(cls, init, fields);
}

template<class F> jstring slot_request(JNIEnv* env, jstring key, F request) {
  try {
    auto name = text(env, key);
    auto value = runtime().coordinate([&](SlotAllocator& slots) { return request(slots, name); });
    return value.empty() ? nullptr : android::java_string(env, value);
  } catch (const std::exception& e) { fail(env, e); return nullptr; }
}
}

extern "C" JNIEXPORT void JNICALL XR_METHOD(publishComponents)(
    JNIEnv* env, jclass, jint kind, jobjectArray names, jbooleanArray enabled) {
  try {
    if (!names || !enabled || env->GetArrayLength(names) != env->GetArrayLength(enabled))
      throw std::invalid_argument("Invalid component declarations");
    const auto count = env->GetArrayLength(names);
    std::vector<jboolean> states(count);
    if (count) env->GetBooleanArrayRegion(enabled, 0, count, states.data());
    if (env->ExceptionCheck()) return;
    ComponentRegistry::Index index;
    index.reserve(count);
    for (jsize i = 0; i < count; ++i) {
      auto name = static_cast<jstring>(env->GetObjectArrayElement(names, i));
      index.try_emplace(text(env, name), ComponentRegistry::Record{i, states[i] != JNI_FALSE});
      env->DeleteLocalRef(name);
    }
    runtime().components.publish(kind, std::move(index));
  } catch (const std::exception& e) { fail(env, e); }
}

extern "C" JNIEXPORT jint JNICALL XR_METHOD(componentIndex)(
    JNIEnv* env, jclass, jint kind, jstring name, jboolean include_disabled) {
  try { return runtime().components.find(kind, text(env, name), include_disabled); }
  catch (const std::exception& e) { fail(env, e); return -1; }
}

extern "C" JNIEXPORT jobject JNICALL XR_METHOD(select)(
    JNIEnv* env, jclass, jstring files, jstring pkg, jstring entry, jstring impl, jstring app,
    jstring category, jstring image, jboolean panel, jint mode, jstring primary, jobjectArray providers,
    jobjectArray regular, jobjectArray stop_with_task, jstring factory, jstring profile,
    jstring root) {
  try {
    Session s;
    s.pkg = text(env, pkg);
    s.entry = text(env, entry);
    s.implementation = text(env, impl);
    s.application = text(env, app);
    s.category = text(env, category);
    s.image = text(env, image);
    s.primary = text(env, primary);
    if (factory) s.factory = text(env, factory);
    if (profile) s.profile = text(env, profile);
    if (root) s.root = text(env, root);
    ServiceDemand demand;
    auto collect = [&](jobjectArray names, int policy) {
      const auto count = env->GetArrayLength(names);
      for (jsize i = 0; i < count; ++i) {
        auto item = static_cast<jstring>(env->GetObjectArrayElement(names, i));
        if (!item) throw std::runtime_error("Missing process declaration");
        auto name = text(env, item);
        env->DeleteLocalRef(item);
        if (policy < 0) s.workers.push_back(std::move(name));
        else ++demand[name][policy];
      }
    };
    collect(providers, -1);
    collect(regular, 0);
    collect(stop_with_task, 1);
    return snapshot(env, publish_session(paths::from_utf8(text(env, files)), std::move(s), panel, mode, demand));
  } catch (const std::exception& e) { fail(env, e, "java/io/IOException"); return nullptr; }
}

extern "C" JNIEXPORT jobject JNICALL XR_METHOD(read)(JNIEnv* env, jclass, jstring dir, jint role) {
  try {
    const auto files = paths::from_utf8(text(env, dir));
    auto s = read_session(files);
    if (role >= -1) runtime().attach(files, s, role);
    return snapshot(env, s);
  } catch (const std::exception& e) { fail(env, e, "java/io/IOException"); return nullptr; }
}

extern "C" JNIEXPORT jint JNICALL XR_METHOD(processIndex)(JNIEnv* env, jclass, jstring name) {
  try { return runtime().process_index(text(env, name)); }
  catch (const std::exception& e) { fail(env, e); return -1; }
}

// Guest process name for a session role (-1 = primary, >=0 = worker index).
// Mirrors the worker ordering used by session_manager.cpp::plan_workers.
extern "C" JNIEXPORT jstring JNICALL XR_METHOD(processName)(
    JNIEnv* env, jclass, jstring files, jint worker) {
  try {
    const auto session = read_session(paths::from_utf8(text(env, files)));
    if (worker < 0) return android::java_string(env, session.primary);
    if (worker >= static_cast<jint>(session.workers.size())) return nullptr;
    return android::java_string(env, session.workers[worker]);
  } catch (const std::exception& e) { fail(env, e, "java/io/IOException"); return nullptr; }
}

extern "C" JNIEXPORT jstring JNICALL XR_METHOD(activity)(JNIEnv* env, jclass, jstring name, jint mode) {
  return slot_request(env, name, [&](auto& slots, const auto& key) { return slots.activity(key, mode, limits::activities.at(mode)); });
}
extern "C" JNIEXPORT jstring JNICALL XR_METHOD(service)(JNIEnv* env, jclass, jstring name, jboolean stop,
                                                        jint worker) {
  return slot_request(env, name, [&](auto& slots, const auto& key) {
    if (worker < -1 || worker >= limits::workers) throw std::invalid_argument("Invalid service process");
    return slots.service(key, stop, worker, worker < 0 ? limits::services : limits::worker_services.at(worker));
  });
}
extern "C" JNIEXPORT jstring JNICALL XR_METHOD(assigned)(JNIEnv* env, jclass, jstring name) {
  return slot_request(env, name, [](auto& slots, const auto& key) { return slots.assigned(key); });
}
extern "C" JNIEXPORT jstring JNICALL XR_METHOD(target)(JNIEnv* env, jclass, jstring slot) {
  return slot_request(env, slot, [](auto& slots, const auto& key) { return slots.target(key); });
}
extern "C" JNIEXPORT jintArray JNICALL XR_METHOD(taskIds)(JNIEnv* env, jclass, jstring dir, jstring pkg) {
  try {
    const auto files = paths::from_utf8(text(env, dir));
    const auto selected = read_session(files);
    if (selected.pkg != text(env, pkg)) return env->NewIntArray(0);
    const auto tasks = TaskManager::read(files, selected.id);
    const auto size = static_cast<jsize>(tasks.size());
    auto result = env->NewIntArray(size);
    if (result && size) env->SetIntArrayRegion(result, 0, size, tasks.data());
    return result;
  } catch (const std::exception& e) { fail(env, e, "java/io/IOException"); return nullptr; }
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(requestExit)(JNIEnv* env, jclass, jstring id) {
  try { return runtime().request_exit(text(env, id)); }
  catch (const std::exception& e) { fail(env, e); return false; }
}
extern "C" JNIEXPORT jint JNICALL XR_METHOD(pollShutdown)(JNIEnv*, jclass) {
  return static_cast<jint>(runtime().poll());
}
extern "C" JNIEXPORT jint JNICALL XR_METHOD(taskChecked)(JNIEnv*, jclass, jboolean exists) {
  return static_cast<jint>(runtime().task_checked(exists));
}
extern "C" JNIEXPORT jint JNICALL XR_METHOD(componentsChecked)(JNIEnv*, jclass, jboolean busy) {
  return runtime().components_checked(busy);
}
extern "C" JNIEXPORT void JNICALL XR_METHOD(flushTasks)(JNIEnv* env, jclass) {
  try { runtime().tasks.flush(); }
  catch (const std::exception& e) { fail(env, e, "java/io/IOException"); }
}
extern "C" JNIEXPORT void JNICALL XR_METHOD(paused)(JNIEnv* env, jclass, jint instance) {
  try { runtime().tasks.paused(instance); }
  catch (const std::exception& e) { fail(env, e, "java/io/IOException"); }
}
extern "C" JNIEXPORT void JNICALL XR_METHOD(created)(JNIEnv* env, jclass, jint instance, jint task) {
  try { runtime().tasks.created(instance, task); }
  catch (const std::exception& e) { fail(env, e, "java/io/IOException"); }
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(destroyed)(JNIEnv* env, jclass, jint instance,
                                                           jboolean changing, jboolean finishing) {
  try { return runtime().tasks.destroyed(instance, changing, finishing); }
  catch (const std::exception& e) { fail(env, e, "java/io/IOException"); return false; }
}
extern "C" JNIEXPORT void JNICALL XR_METHOD(resumed)(JNIEnv* env, jclass, jint instance) {
  try { runtime().tasks.resumed(instance); }
  catch (const std::exception& e) { fail(env, e, "java/io/IOException"); }
}
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(beginExit)(JNIEnv*, jclass) { return runtime().tasks.begin_exit(); }
extern "C" JNIEXPORT jboolean JNICALL XR_METHOD(exiting)(JNIEnv*, jclass) { return runtime().tasks.exiting(); }
extern "C" JNIEXPORT jint JNICALL XR_METHOD(live)(JNIEnv*, jclass) { return runtime().tasks.live(); }
}
