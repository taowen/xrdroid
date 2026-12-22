// SPDX-License-Identifier: GPL-3.0-or-later
#include "../core/session_manager.h"
#include "../activity/task_manager.h"
#include "bridge.h"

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
}  // namespace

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

extern "C" JNIEXPORT jobject JNICALL XR_METHOD(read)(JNIEnv* env, jclass, jstring dir, jint) {
  try {
    const auto files = paths::from_utf8(text(env, dir));
    return snapshot(env, read_session(files));
  } catch (const std::exception& e) { fail(env, e, "java/io/IOException"); return nullptr; }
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
}  // namespace venture::private_app
