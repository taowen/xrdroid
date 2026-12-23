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
  auto* state = host_state_for(env, host);
  if (state) clear_result_receipts(env, state);
  bool retain = changing && state && state->token && state->created;
  host_log("retire stub slot=%d retained=%d", index, int(retain));
  if (!state || retain) return;
  // Detach first so guest teardown cannot recursively destroy this session.
  HostState retired = std::move(*state);
  *state = HostState{};
  destroy_session(env, &retired);
}

static bool guest_finishing(JNIEnv* env, jobject activity) {
  auto type = env->FindClass("android/app/Activity");
  auto method = type ? env->GetMethodID(type, "isFinishing", "()Z") : nullptr;
  return !method || env->CallBooleanMethod(activity, method);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_setRegisteredStarted(JNIEnv* env, jobject host, jboolean start) {
  auto* st = host_state_for(env, host);
  if (!st || !st->created || !st->activity || !st->instr || st->started == bool(start)) return;
  jclass cls = env->FindClass("android/app/Instrumentation");
  if (!cls) return;
  jvalue args[2]{};
  args[0].l = st->activity;
  constexpr auto sig = "(Landroid/app/Activity;)V";
  if (!start) {
    st->started = false;
    call_void(env, st->instr, cls, "callActivityOnStop", sig, args);
    return;
  }
  if (guest_finishing(env, st->activity)) return;
  if (st->started_once && !call_void(env, st->instr, cls, "callActivityOnRestart", sig, args))
    return;
  if (!call_void(env, st->instr, cls, "callActivityOnStart", sig, args)) return;
  st->started = true;
  if (!st->started_once && !guest_finishing(env, st->activity))
    call_void(env, st->instr, cls, "callActivityOnPostCreate",
              "(Landroid/app/Activity;Landroid/os/Bundle;)V", args);
  st->started_once = true;
}

void target_host_on_resume(JNIEnv* env, jobject host) {
  auto* st = host_state_for(env, host);
  if (!st || !st->started || st->resumed || guest_finishing(env, st->activity)) return;
  jclass cls = env->FindClass("android/app/Instrumentation");
  if (!cls) return;
  jvalue args[1]{};
  args[0].l = st->activity;
  if (call_void(env, st->instr, cls, "callActivityOnResume", "(Landroid/app/Activity;)V", args)) {
    st->resumed = true;
  }
  env->DeleteLocalRef(cls);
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
  env->DeleteLocalRef(icls);
}
jclass target_load_helper_class(JNIEnv* env, jobject host,
                                const char* dotted_name) {
  return helper_load_class(env, host, dotted_name);
}

}  // namespace desk
