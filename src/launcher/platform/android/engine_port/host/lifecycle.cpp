#include "context.h"
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"
#include "launch.h"
#include "session.h"

namespace desk {

using namespace host;

static bool g_target_host_last_launch_ok = false;

bool target_host_last_launch_ok() { return g_target_host_last_launch_ok; }

bool target_host_launch(JNIEnv* env) {
  g_target_host_last_launch_ok = false;
  if (!env)
    return false;
  patch_hidden_api_checks();
  ensure_java_debuggable();
  engine_exempt_hidden_api(env);
  jclass stub_cls = env->FindClass("com/sanbuff/stub/StubActivity");
  if (!stub_cls) {
    clear_exception(env, "FindClass StubActivity");
    return false;
  }
  jfieldID inst_fid = env->GetStaticFieldID(
      stub_cls, "sInstance", "Landroid/app/Activity;");
  jobject host = nullptr;
  if (inst_fid) {
    host = env->GetStaticObjectField(stub_cls, inst_fid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "sInstance");
      host = nullptr;
    }
  } else {
    clear_exception(env, "sInstance lookup");
  }
  env->DeleteLocalRef(stub_cls);
  if (!host) {
    host_log("launch: no StubActivity instance");
    return false;
  }
  jclass activity_cls = env->FindClass("android/app/Activity");
  if (!activity_cls) {
    clear_exception(env, "Activity class");
    env->DeleteLocalRef(host);
    return false;
  }
  jobject stub_intent =
      call_obj(env, host, activity_cls, "getIntent", "()Landroid/content/Intent;");
  if (!stub_intent) {
    host_log("launch: no stub intent");
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return false;
  }
  char launch_pkg[256] = {};
  char launch_cls[256] = {};
  intent_get_string_extra(env, stub_intent, "TARGET_PACKAGE", launch_pkg,
                          sizeof(launch_pkg));
  intent_get_string_extra(env, stub_intent, "TARGET_CLASS", launch_cls,
                          sizeof(launch_cls));
  if (launch_cls[0] == '.' && launch_pkg[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_cls);
    snprintf(launch_cls, sizeof(launch_cls), "%s", expanded);
  }
  if (!launch_pkg[0] || !launch_cls[0]) {
    // Original Sanbuff launch contract: StubActivity always carries
    // TARGET_PACKAGE and TARGET_CLASS for the native target host.
    host_log("launch: missing TARGET_PACKAGE/TARGET_CLASS");
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return false;
  }
  install_activity_client_proxy(env, host);

  HostState* existing = host_state_for(env, host);
  if (existing && existing->used && existing->created && launch_pkg[0] &&
      strcmp(launch_pkg, existing->pkg) == 0 && launch_cls[0] &&
      strcmp(launch_cls, existing->cls) == 0) {
    host_log("adopted existing target session %s", launch_cls);
    g_target_host_last_launch_ok = true;
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return true;
  }
  if (existing)
    destroy_session(env, existing);

  // A recreated StubActivity (configuration change) adopts the still-live
  // target session whose previous host is no longer registered.
  prune_closed_sessions(env);
  HostState* adopt = find_recreated_session(env, launch_pkg, launch_cls);
  if (adopt) {
    adopt_target_window(env, adopt, host);
    host_log("adopted existing target session %s", launch_cls);
    g_target_host_last_launch_ok = true;
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return true;
  }

  HostState* state = alloc_host_state(env);
  if (!state) {
    host_log("launch: session table full");
    env->DeleteLocalRef(stub_intent);
    env->DeleteLocalRef(activity_cls);
    env->DeleteLocalRef(host);
    return false;
  }
  bool ok = launch_target(env, host, stub_intent, activity_cls, state);
  if (!ok)
    clear_host_state(env, state);
  g_target_host_last_launch_ok = ok;
  env->DeleteLocalRef(stub_intent);
  env->DeleteLocalRef(activity_cls);
  env->DeleteLocalRef(host);
  return ok;
}

void target_host_on_resume(JNIEnv* env, jobject host) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity || !st->instr || !st->created)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    return;
  if (!st->started) {
    jvalue a[1];
    a[0].l = st->activity;
    if (!call_void(env, st->instr, icls, "callActivityOnStart",
                   "(Landroid/app/Activity;)V", a)) {
      host_log("resume: target activity onStart failed");
      env->DeleteLocalRef(icls);
      return;
    }
    st->started = true;
  }
  if (!st->resumed) {
    jvalue a[1];
    a[0].l = st->activity;
    if (call_void(env, st->instr, icls, "callActivityOnResume",
                  "(Landroid/app/Activity;)V", a)) {
      st->resumed = true;
      update_record_paused(env, st, JNI_FALSE);
    }
  }
  env->DeleteLocalRef(icls);
}

void target_host_on_pause(JNIEnv* env, jobject host) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity || !st->instr || !st->resumed)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    return;
  jvalue a[1];
  a[0].l = st->activity;
  call_void(env, st->instr, icls, "callActivityOnPause",
            "(Landroid/app/Activity;)V", a);
  st->resumed = false;
  update_record_paused(env, st, JNI_TRUE);
  env->DeleteLocalRef(icls);
}
jobject target_host_on_touch(JNIEnv* env, jobject host, jobject event) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity || !event)
    return nullptr;
  jclass cls = env->GetObjectClass(st->activity);
  if (!cls)
    return nullptr;
  jmethodID mid =
      env->GetMethodID(cls, "dispatchTouchEvent", "(Landroid/view/MotionEvent;)Z");
  jobject result = nullptr;
  if (mid) {
    jboolean handled = env->CallBooleanMethod(st->activity, mid, event);
    if (env->ExceptionCheck()) {
      clear_exception(env, "dispatchTouchEvent");
    } else if (handled) {
      result = box_bool(env, JNI_TRUE);
    }
  } else {
    clear_exception(env, "dispatchTouchEvent lookup");
  }
  env->DeleteLocalRef(cls);
  return result;
}

jobject target_host_on_back(JNIEnv* env, jobject host) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity)
    return nullptr;
  jclass cls = env->GetObjectClass(st->activity);
  if (!cls)
    return nullptr;
  jmethodID mid = env->GetMethodID(cls, "onBackPressed", "()V");
  jobject result = nullptr;
  if (mid) {
    env->CallVoidMethod(st->activity, mid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onBackPressed");
    } else {
      result = box_bool(env, JNI_TRUE);
    }
  } else {
    clear_exception(env, "onBackPressed lookup");
  }
  env->DeleteLocalRef(cls);
  return result;
}

jclass target_load_helper_class(JNIEnv* env, jobject host,
                                const char* dotted_name) {
  return helper_load_class(env, host, dotted_name);
}

}  // namespace desk
