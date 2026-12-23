#include "context.h"
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"
#include "launch.h"
#include "session.h"

namespace desk {

using namespace host;

bool target_host_launch(JNIEnv* env, jobject host, jobject stub_intent) {
  patch_hidden_api_checks();
  ensure_java_debuggable();
  engine_exempt_hidden_api(env);
  jclass activity_cls = env->FindClass("android/app/Activity");
  if (!activity_cls) {
    clear_exception(env, "Activity class");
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
    env->DeleteLocalRef(activity_cls);
    return false;
  }
  install_activity_client_proxy(env, host);

  HostState* existing = host_state_for(env, host);
  if (existing && existing->used && existing->created && launch_pkg[0] &&
      strcmp(launch_pkg, existing->pkg) == 0 && launch_cls[0] &&
      strcmp(launch_cls, existing->cls) == 0) {
    host_log("adopted existing target session %s", launch_cls);
    env->DeleteLocalRef(activity_cls);
    return true;
  }
  if (existing)
    destroy_session(env, existing);

  // A recreated StubActivity (configuration change) adopts the still-live
  // target session whose previous host is no longer registered.
  prune_closed_sessions(env);
  jobject token = engine_stub_token_for_index(env, engine_stub_slot_of_activity(env, host));
  HostState* adopt = find_recreated_session(env, token, launch_pkg, launch_cls);
  if (token) env->DeleteLocalRef(token);
  if (adopt) {
    if (!adopt_target_window(env, adopt, host)) {
      env->DeleteLocalRef(activity_cls);
      return false;
    }
    host_log("adopted existing target session %s", launch_cls);
    env->DeleteLocalRef(activity_cls);
    return true;
  }

  HostState* state = alloc_host_state(env);
  if (!state) {
    host_log("launch: session table full");
    env->DeleteLocalRef(activity_cls);
    return false;
  }
  bool ok = launch_target(env, host, stub_intent, activity_cls, state);
  if (!ok)
    clear_host_state(env, state);
  env->DeleteLocalRef(activity_cls);
  return ok;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubActivity_selectRegisteredHost(JNIEnv* env, jobject host) {
  return engine_select_stub(env, host);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_releaseRegisteredHost(JNIEnv* env, jobject host,
                                                        jboolean changing) {
  int index = engine_unregister_stub(env, host);
  if (!index) return;
  target_host_clear_pending_results(env, host);
  auto* state = host_state_for(env, host);
  bool retain = changing && state && state->token && state->created;
  host_log("retire stub slot=%d retained=%d", index, int(retain));
  if (!state || retain) return;
  // Detach first so guest teardown cannot recursively destroy this session.
  HostState retired = *state;
  *state = HostState{};
  destroy_session(env, &retired);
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
