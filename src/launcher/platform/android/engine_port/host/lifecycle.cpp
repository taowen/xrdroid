#include "activity_owners.h"
#include "context.h"
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"
#include "launch.h"
#include "session.h"
#include "transaction.h"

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
                                                        jboolean changing, jboolean finishing) {
  int index = engine_unregister_stub(env, host, !changing && !finishing);
  if (!index) return;
  auto* state = host_state_for(env, host);
  bool retain = changing && state && state->token && state->created;
  host_log("retire stub slot=%d retained=%d", index, int(retain));
  if (!state || retain) return;
  // Detach first so guest teardown cannot recursively destroy this session.
  HostState retired = *state;
  *state = HostState{};
  destroy_session(env, &retired);
}

static bool guest_finishing(JNIEnv* env, jobject activity) {
  auto type = env->FindClass("android/app/Activity");
  auto method = type ? env->GetMethodID(type, "isFinishing", "()Z") : nullptr;
  return !method || env->CallBooleanMethod(activity, method);
}

// Activity.perform* drives FragmentController and the pre/post callbacks.
// Instrumentation alone only invokes the guest method on these transitions.
// Fall back only on lookup failure. A throwing callback must not run twice.
static bool transition(JNIEnv* env, HostState* state, const char* name, const char* signature,
                       const char* fallback, jboolean flag = JNI_FALSE) {
  auto method = framework_get_method(env, "android/app/Activity", name, signature, false);
  jvalue args[2]{};
  args[0].z = flag;
  if (method && signature[1] != 'Z') args[0].l = env->NewStringUTF(name);
  else if (method && signature[2] == 'L') args[1].l = env->NewStringUTF(name);
  if (!method) {
    const char* legacy = signature[1] == 'Z' && signature[2] == 'L' ? "(Z)V" : "()V";
    method = framework_get_method(env, "android/app/Activity", name, legacy, false);
  }
  if (!method) {
    auto cls = env->FindClass("android/app/Instrumentation");
    if (!cls) return false;
    args[0].l = state->activity;
    bool ok = call_void(env, state->instr, cls, fallback, "(Landroid/app/Activity;)V", args);
    env->DeleteLocalRef(cls);
    return ok;
  }
  if (!env->ExceptionCheck()) env->CallVoidMethodA(state->activity, method, args);
  if (!env->ExceptionCheck()) return true;
  clear_exception(env, name);
  return false;
}

static void pause_guest(JNIEnv* env, HostState* st) {
  if (!env || !st || !st->activity || !st->instr || !st->resumed)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    return;
  jvalue a[1];
  a[0].l = st->activity;
  st->resumed = false;
  call_void(env, st->instr, icls, "callActivityOnPause",
            "(Landroid/app/Activity;)V", a);
  env->DeleteLocalRef(icls);
}

void host::stop_guest(JNIEnv* env, HostState* state) {
  if (!state->started) return;
  // Stop may run in the same system transaction as pause. Complete that
  // pause here and invalidate queued work even if this slot starts again.
  ++state->lifecycle_generation;
  state->started = false;
  const int slot = state->token_slot;
  pause_guest(env, state);
  if (state->token_slot != slot || !state->activity) return;
  // Android stops the stub window. The guest shares its token.
  transition(env, state, "performStop", "(ZLjava/lang/String;)V", "callActivityOnStop", JNI_TRUE);
}

bool host::dispatch_instance_state(JNIEnv* env, HostState* st, const char* name, jobject bundle) {
  constexpr auto signature = "(Landroid/app/Activity;Landroid/os/Bundle;)V";
  auto method = framework_get_method(env, "android/app/Instrumentation", name, signature, false);
  jvalue args[2]{};
  args[0].l = st->activity;
  args[1].l = bundle;
  if (!method) {
    auto cls = env->FindClass("android/app/Instrumentation");
    if (!cls) return false;
    bool ok = call_void(env, st->instr, cls, name, signature, args);
    env->DeleteLocalRef(cls);
    return ok;
  }
  env->CallVoidMethodA(st->instr, method, args);
  if (!env->ExceptionCheck()) return true;
  clear_exception(env, name);
  return false;
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_sanbuff_stub_StubActivity_saveRegisteredRequests(JNIEnv* env, jobject host) {
  auto* st = host_state_for(env, host);
  if (!st || !st->created || st->token_slot <= 0) return nullptr;
  ActivityOwners::RequestCodes codes{};
  int count = activity_owners.snapshot(st->token_slot, codes);
  if (!count) return nullptr;
  auto saved = env->NewIntArray(count);
  if (saved) env->SetIntArrayRegion(saved, 0, count, codes.data());
  return saved;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubActivity_saveRegisteredState(JNIEnv* env, jobject host, jobject out) {
  auto* st = host_state_for(env, host);
  return st && st->created && st->activity && st->instr && !guest_finishing(env, st->activity) &&
         dispatch_instance_state(env, st, "callActivityOnSaveInstanceState", out);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_setRegisteredStarted(JNIEnv* env, jobject host, jboolean start,
                                                       jobject saved) {
  auto* st = host_state_for(env, host);
  if (!st || !st->created || !st->activity || !st->instr || st->started == bool(start)) return;
  if (!start) {
    stop_guest(env, st);
    return;
  }
  if (guest_finishing(env, st->activity)) return;
  const int slot = st->token_slot;
  // performRestart(false) leaves the single start below to this caller.
  if (st->started_once &&
      (!transition(env, st, "performRestart", "(Z)V", "callActivityOnRestart") ||
       activity_owner(slot, nullptr) != st || guest_finishing(env, st->activity))) return;
  if (!transition(env, st, "performStart", "(Ljava/lang/String;)V", "callActivityOnStart") ||
      activity_owner(slot, nullptr) != st) return;
  st->started = true;
  bool first = !st->started_once;
  st->started_once = true;
  if (first && !guest_finishing(env, st->activity)) {
    if (saved && (!dispatch_instance_state(env, st, "callActivityOnRestoreInstanceState", saved) ||
                  activity_owner(slot, nullptr) != st || guest_finishing(env, st->activity))) return;
    dispatch_instance_state(env, st, "callActivityOnPostCreate", saved);
  }
}

// 0x291b14: Activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED).
// Runs at the start of the resume path (0x29151c) before the transaction is
// built. A failure is non-fatal, matching the original's ExceptionClear.
static bool add_hardware_accelerated_flag(JNIEnv* env, jobject activity) {
  if (!env || !activity) return false;
  auto get_window = framework_get_method(env, "android/app/Activity", "getWindow",
                                         "()Landroid/view/Window;", false);
  if (!get_window) return false;
  jobject window = env->CallObjectMethod(activity, get_window);
  if (env->ExceptionCheck()) {
    clear_exception(env, "Activity.getWindow");
    window = nullptr;
  }
  if (!window) return false;
  auto add_flags = framework_get_method(env, "android/view/Window", "addFlags",
                                        "(I)V", false);
  bool ok = false;
  if (add_flags) {
    env->CallVoidMethod(window, add_flags, jint(0x01000000));
    ok = !env->ExceptionCheck();
    if (!ok) clear_exception(env, "Window.addFlags");
  }
  env->DeleteLocalRef(window);
  return ok;
}

// 0x7d0c0 case 14.  0x29151c (event 1, resume) and 0x291c54 (event 2, pause)
// both read the transaction token from Activity.mToken (0x291c1c -> 0x29493c).
// The resume path additionally sets FLAG_HARDWARE_ACCELERATED (0x291b14) and,
// after scheduling, re-selects the activity in the owner table with the state
// word marked ready (0x256654 -> 0x28ad4c -> 0x257fa0/0x256cd4).
void schedule_host_lifecycle(JNIEnv* env, jint event) {
  auto* st = activity_owner(activity_owners.current(), nullptr);
  if (!st || !st->started || !st->activity || (event != 1 && event != 2)) return;
  jobject token = engine_stub_activity_token(env, st->activity);
  if (!token) {
    host_log("Activity.mToken unavailable event=%d", event);
    return;
  }
  if (event == 1 && !add_hardware_accelerated_flag(env, st->activity))
    host_log("Window.addFlags(FLAG_HARDWARE_ACCELERATED) failed");
  if (!schedule_lifecycle_transaction(env, st, event, token)) {
    clear_exception(env, "schedule lifecycle transaction");
    host_log("Activity lifecycle submission failed event=%d", event);
  } else if (event == 1) {
    const int slot = engine_stub_slot_of_token(env, token);
    if (slot > 0) activity_owners.select(slot);
  }
  env->DeleteLocalRef(token);
}

}  // namespace desk
