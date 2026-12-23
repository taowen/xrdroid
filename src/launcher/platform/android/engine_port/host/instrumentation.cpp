#include "engine_internal.h"
#include "instrumentation.h"
#include "jni_support.h"
#include "navigation.h"
#include "session.h"

namespace desk::host {

enum HostFinishStatus {
  kHostFinishNotHandled = 0,
  kHostFinishHandled = 1,
  kHostFinishDeferred = 2,
  kHostFinishFailed = 3,
};

enum FinishAction { kFinish = 1, kBackRoot = 2 };

static bool finish_host(JNIEnv* env, HostState* st) {
  jclass cls = env->FindClass("android/app/Activity");
  if (!cls)
    return false;
  bool ok = call_void(env, st->host, cls, "finish", "()V");
  env->DeleteLocalRef(cls);
  return ok;
}

FinishTransition::FinishTransition(JNIEnv* env, HostState* state)
    : env(env), state(state), outer(state->transition) {
  state->transition = this;
}

FinishTransition::~FinishTransition() {
  if (state->transition == this)
    state->transition = outer;
  delete_global(env, data);
}

bool FinishTransition::pending() const {
  return state->transition == this && action && page == state->page_index;
}

static bool pop_and_drain(JNIEnv* env, HostState* st, jint code, jobject data) {
  jobject owned = nullptr;
  for (int n = 0; n < kMaxPrevActivities; ++n) {
    FinishTransition pop(env, st);
    bool ok = pop_target_activity(env, st, code, data);
    delete_global(env, owned);
    if (!ok || !pop.pending())
      return ok;
    if (st->prev_count <= 0) {
      // Delegate without recapturing the root finish in this transaction.
      st->transition = pop.outer;
      return pop.action != kFinish || finish_host(env, st);
    }
    code = pop.code;
    data = owned = pop.data;
    pop.data = nullptr;
  }
  delete_global(env, owned);
  host_log("finish exceeded activity stack capacity");
  return false;
}

bool FinishTransition::complete_launch() {
  state->transition = outer;
  return pop_and_drain(env, state, code, data);
}

static jint dispatch_finish(JNIEnv* env, HostState* st, FinishAction action,
                            jint code, jobject data) {
  if (!st || !st->activity)
    return kHostFinishNotHandled;
  if (st->retiring_callback)
    return kHostFinishHandled;
  if (auto* pending = st->transition) {
    if (pending->pending() && pending->action == kFinish)
      return kHostFinishDeferred;
    jobject saved = data ? env->NewGlobalRef(data) : nullptr;
    if (data && !saved)
      return kHostFinishFailed;
    delete_global(env, pending->data);
    pending->action = action;
    pending->page = st->page_index;
    pending->code = code;
    pending->data = saved;
    return kHostFinishDeferred;
  }
  if (st->prev_count <= 0)
    return kHostFinishNotHandled;

  return pop_and_drain(env, st, code, data) ? kHostFinishHandled : kHostFinishFailed;
}

jint JNICALL host_ac_finish(JNIEnv* env, jclass, jobject token,
                            jint result_code, jobject result_data,
                            jint /*finish_task*/) {
  if (!env || !token)
    return kHostFinishNotHandled;
  return dispatch_finish(env, host_state_for_token(env, token), kFinish,
                         result_code, result_data);
}

jint JNICALL host_ac_back_root(JNIEnv* env, jclass, jobject token) {
  if (!env || !token)
    return kHostFinishNotHandled;
  return dispatch_finish(env, host_state_for_token(env, token), kBackRoot, 0, nullptr);
}

jboolean JNICALL host_instr_start_activity(JNIEnv* env, jclass,
                                           jint activity_index, jobject intent,
                                           jint request_code) {
  if (!env || !intent)
    return JNI_FALSE;
  jobject host = find_host_by_index(env, activity_index);
  if (!host)
    return JNI_FALSE;
  HostState* st = host_state_for(env, host);
  if (!st || !st->created || !st->pkg[0]) {
    env->DeleteLocalRef(host);
    return JNI_FALSE;
  }
  jclass intent_cls = env->FindClass("android/content/Intent");
  jclass cn_cls = env->FindClass("android/content/ComponentName");
  char pkg[256] = {};
  char cls[256] = {};
  bool internal = false;
  if (intent_cls && cn_cls) {
    jobject comp = call_obj(env, intent, intent_cls, "getComponent",
                            "()Landroid/content/ComponentName;");
    if (comp) {
      jobject jpkg = call_obj(env, comp, cn_cls, "getPackageName",
                              "()Ljava/lang/String;");
      jobject jcls = call_obj(env, comp, cn_cls, "getClassName",
                              "()Ljava/lang/String;");
      if (jpkg) {
        jni_copy_string(env, static_cast<jstring>(jpkg), pkg, sizeof(pkg));
        env->DeleteLocalRef(jpkg);
      }
      if (jcls) {
        jni_copy_string(env, static_cast<jstring>(jcls), cls, sizeof(cls));
        env->DeleteLocalRef(jcls);
      }
      env->DeleteLocalRef(comp);
    }
    if (!pkg[0]) {
      jobject jp = call_obj(env, intent, intent_cls, "getPackage",
                            "()Ljava/lang/String;");
      if (jp) {
        jni_copy_string(env, static_cast<jstring>(jp), pkg, sizeof(pkg));
        env->DeleteLocalRef(jp);
      }
    }
  }
  if (pkg[0] && cls[0] && strcmp(pkg, st->pkg) == 0)
    internal = true;
  if (internal && cls[0] == '.') {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", pkg, cls);
    snprintf(cls, sizeof(cls), "%s", expanded);
  }
  bool ok = false;
  if (internal) {
    host_log("intercept startActivity %s/%s request=%d", pkg, cls,
             static_cast<int>(request_code));
    ok = push_target_activity(env, st, intent, cls, request_code);
  }
  if (intent_cls)
    env->DeleteLocalRef(intent_cls);
  if (cn_cls)
    env->DeleteLocalRef(cn_cls);
  env->DeleteLocalRef(host);
  return ok ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL host_instr_finish_activity(JNIEnv* env, jclass,
                                            jint activity_index,
                                            jint result_code,
                                            jobject result_data) {
  if (!env)
    return JNI_FALSE;
  jobject host = find_host_by_index(env, activity_index);
  if (!host)
    return JNI_FALSE;
  HostState* st = host_state_for(env, host);
  if (!st) {
    env->DeleteLocalRef(host);
    return JNI_FALSE;
  }
  jobject field_data = nullptr;
  if (!result_data && st->activity) {
    jclass act_cls = env->FindClass("android/app/Activity");
    if (act_cls) {
      jfieldID rc = env->GetFieldID(act_cls, "mResultCode", "I");
      if (rc) {
        result_code = env->GetIntField(st->activity, rc);
        if (env->ExceptionCheck())
          clear_exception(env, "mResultCode");
      } else {
        clear_exception(env, "mResultCode lookup");
      }
      field_data = get_obj_field(env, st->activity, act_cls, "mResultData",
                                 "Landroid/content/Intent;");
      env->DeleteLocalRef(act_cls);
    }
    if (field_data)
      result_data = field_data;
  }
  jint status = dispatch_finish(env, st, kFinish, result_code, result_data);
  bool ok = status == kHostFinishNotHandled ? finish_host(env, st)
                                            : status != kHostFinishFailed;
  if (field_data)
    env->DeleteLocalRef(field_data);
  env->DeleteLocalRef(host);
  return ok ? JNI_TRUE : JNI_FALSE;
}

}  // namespace desk::host
