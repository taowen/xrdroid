// SPDX-License-Identifier: GPL-3.0-or-later
#include "context.h"
#include "jni_support.h"

namespace desk::host {
namespace {

// Process lifetime. Both references are protected by ActivityThread.class.
// Neither points to an Activity, guest Application or guest class loader.
jobject system_pm = nullptr;
jobject process_pm = nullptr;

struct Endpoints {
  JNIEnv* env;
  jclass thread;
  jfieldID field;
  jobject manager;
  jfieldID member;

  bool matches(jobject actual, jobject expected) const {
    return actual && !env->ExceptionCheck() && env->IsSameObject(actual, expected);
  }

  // Called with the class monitor held. Take a fresh snapshot after proxy
  // construction since class loading can re-enter the package manager.
  bool publish(jobject original, jobject adapter) const {
    auto global = env->GetStaticObjectField(thread, field);
    if (!global || env->ExceptionCheck()) return false;
    auto local = env->GetObjectField(manager, member);
    if (!local || env->ExceptionCheck()) return false;
    const bool replace_global = matches(global, original);
    const bool replace_local = matches(local, original);
    if ((!replace_global && !matches(global, adapter)) ||
        (!replace_local && !matches(local, adapter))) return false;

    if (replace_global) env->SetStaticObjectField(thread, field, adapter);
    if (replace_local && !env->ExceptionCheck()) env->SetObjectField(manager, member, adapter);
    if (!env->ExceptionCheck() && matches(env->GetStaticObjectField(thread, field), adapter) &&
        matches(env->GetObjectField(manager, member), adapter)) return true;

    // Roll back only this attempt. An endpoint already owned on entry
    // must survive failure to repair its peer.
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (replace_global && matches(env->GetStaticObjectField(thread, field), adapter))
      env->SetStaticObjectField(thread, field, global);
    if (replace_local && !env->ExceptionCheck() && matches(env->GetObjectField(manager, member), adapter))
      env->SetObjectField(manager, member, local);
    return false;
  }
};

}  // namespace

// NC1, 0x1a6728 -> 0x1e0a5c -> 0x1cb740, before receiver registration.
bool publish_package_manager(JNIEnv* env, jobject app) {
  auto manager = call_obj(env, app, env->GetObjectClass(app), "getPackageManager",
                          "()Landroid/content/pm/PackageManager;");
  if (!manager || env->ExceptionCheck()) return false;
  constexpr auto sig = "Landroid/content/pm/IPackageManager;";
  auto member = env->GetFieldID(env->GetObjectClass(manager), "mPM", sig);
  auto thread = member ? env->FindClass("android/app/ActivityThread") : nullptr;
  auto field = thread ? env->GetStaticFieldID(thread, "sPackageManager", sig) : nullptr;
  if (!field || env->MonitorEnter(thread) != JNI_OK) return false;
  Endpoints endpoints{env, thread, field, manager, member};
  if (process_pm) {
    const bool ok = endpoints.publish(system_pm, process_pm);
    env->MonitorExit(thread);
    return ok && !env->ExceptionCheck();
  }
  auto previous = env->GetStaticObjectField(thread, field);
  env->MonitorExit(thread);
  if (!previous || env->ExceptionCheck()) return false;

  auto packages = env->FindClass("com/xrdroid/venture/XrArchivePackages");
  auto create = packages ? env->GetStaticMethodID(packages, "processView",
      "(Ljava/lang/Object;)Ljava/lang/Object;") : nullptr;
  auto scoped = create ? env->CallStaticObjectMethod(packages, create, previous) : nullptr;
  if (!scoped || env->ExceptionCheck() || env->MonitorEnter(thread) != JNI_OK) return false;
  bool ok = false;
  if (process_pm) {
    ok = endpoints.publish(system_pm, process_pm);
  } else {
    auto delegate = env->NewGlobalRef(previous);
    auto adapter = delegate ? env->NewGlobalRef(scoped) : nullptr;
    if (adapter && endpoints.publish(previous, scoped)) {
      system_pm = delegate;
      process_pm = adapter;
      ok = true;
    } else {
      if (adapter) env->DeleteGlobalRef(adapter);
      if (delegate) env->DeleteGlobalRef(delegate);
    }
  }
  env->MonitorExit(thread);
  return ok && !env->ExceptionCheck();
}

}  // namespace desk::host
