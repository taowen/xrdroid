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

void queue_deferred_action(JNIEnv* env, HostState* st, int action,
                           jint result_code, jobject result_data,
                           jint finish_task) {
  if (!env || !st)
    return;
  if (st->deferred_action)
    host_log("deferred action overwritten old=%d new=%d", st->deferred_action,
             action);
  st->deferred_action = action;
  st->deferred_result_code = result_code;
  st->deferred_finish_task = finish_task;
  delete_global(env, st->deferred_result_data);
  st->deferred_result_data =
      (action == 1 && result_data) ? env->NewGlobalRef(result_data) : nullptr;
}

jint drain_deferred_actions(JNIEnv* env, HostState* st) {
  if (!env || !st)
    return kHostFinishFailed;
  jint result = kHostFinishHandled;
  int guard = 0;
  while (st->deferred_action && !st->transition && guard++ < 8) {
    int action = st->deferred_action;
    jint result_code = st->deferred_result_code;
    jobject result_data = st->deferred_result_data;
    st->deferred_action = 0;
    st->deferred_result_data = nullptr;
    if (st->prev_count <= 0) {
      if (action == 1) {
        // A re-entrant finish of the root page closes the host through the
        // normal Activity.finish() delegate path.
        jclass act_cls = env->FindClass("android/app/Activity");
        bool ok = false;
        if (act_cls) {
          ok = call_void(env, st->host, act_cls, "finish", "()V");
          env->DeleteLocalRef(act_cls);
        }
        if (!ok)
          host_log("deferred root finish failed");
        result = ok ? kHostFinishHandled : kHostFinishFailed;
      } else {
        // Root back during a transition: do not silently finish the host.
        host_log("deferred root back recorded at root");
        result = kHostFinishHandled;
      }
    } else {
      st->transition = true;
      bool ok = pop_target_activity(
          env, st, action == 1 ? result_code : 0,
          action == 1 ? result_data : nullptr);
      st->transition = false;
      if (!ok)
        host_log("deferred %s pop failed depth=%d",
                 action == 1 ? "finish" : "back", st->prev_count);
      result = ok ? kHostFinishHandled : kHostFinishFailed;
    }
    if (result_data)
      env->DeleteGlobalRef(result_data);
  }
  if (st->deferred_action)
    result = kHostFinishDeferred;
  return result;
}

jint JNICALL host_ac_finish(JNIEnv* env, jclass, jobject token,
                            jint result_code, jobject result_data,
                            jint finish_task) {
  if (!env || !token)
    return kHostFinishNotHandled;
  HostState* st = host_state_for_token(env, token);
  if (!st || !st->activity)
    return kHostFinishNotHandled;
  if (st->transition) {
    queue_deferred_action(env, st, 1, result_code, result_data, finish_task);
    host_log("activity client finish deferred during transition");
    return kHostFinishDeferred;
  }
  if (st->prev_count <= 0) {
    // Explicit finish of the root page: delegate to the real ActivityClient.
    host_log("activity client finish root forwarded finishTask=%d",
             static_cast<int>(finish_task));
    return kHostFinishNotHandled;
  }
  st->transition = true;
  bool ok = pop_target_activity(env, st, result_code, result_data);
  st->transition = false;
  jint status = ok ? kHostFinishHandled : kHostFinishFailed;
  if (st->deferred_action) {
    jint drained = drain_deferred_actions(env, st);
    if (!ok || drained != kHostFinishHandled)
      status = ok ? drained : kHostFinishFailed;
  }
  host_log("activity client finish popped=%d depth=%d finishTask=%d status=%d",
           ok ? 1 : 0, st->prev_count, static_cast<int>(finish_task),
           static_cast<int>(status));
  return status;
}

jint JNICALL host_ac_back_root(JNIEnv* env, jclass, jobject token) {
  if (!env || !token)
    return kHostFinishNotHandled;
  HostState* st = host_state_for_token(env, token);
  if (!st || !st->activity)
    return kHostFinishNotHandled;
  if (st->transition) {
    queue_deferred_action(env, st, 2, 0, nullptr, 0);
    host_log("activity client back-root deferred during transition");
    return kHostFinishDeferred;
  }
  if (st->prev_count <= 0)
    return kHostFinishNotHandled;
  st->transition = true;
  bool ok = pop_target_activity(env, st, 0, nullptr);
  st->transition = false;
  jint status = ok ? kHostFinishHandled : kHostFinishFailed;
  if (st->deferred_action) {
    jint drained = drain_deferred_actions(env, st);
    if (!ok || drained != kHostFinishHandled)
      status = ok ? drained : kHostFinishFailed;
  }
  host_log("activity client back-root popped=%d depth=%d status=%d",
           ok ? 1 : 0, st->prev_count, static_cast<int>(status));
  return status;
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
  bool ok = false;
  if (st->prev_count > 0) {
    ok = pop_target_activity(env, st, result_code, result_data);
  } else {
    jclass act_cls = env->FindClass("android/app/Activity");
    if (act_cls) {
      ok = call_void(env, host, act_cls, "finish", "()V");
      env->DeleteLocalRef(act_cls);
    }
    host_log("finish root host result=%d", static_cast<int>(result_code));
  }
  if (field_data)
    env->DeleteLocalRef(field_data);
  env->DeleteLocalRef(host);
  return ok ? JNI_TRUE : JNI_FALSE;
}

}  // namespace desk::host
