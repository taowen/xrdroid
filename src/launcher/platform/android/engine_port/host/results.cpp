// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine_internal.h"
#include "jni_support.h"
#include "session.h"
#include "transaction.h"

namespace desk {

using namespace host;

bool target_host_on_activity_result(JNIEnv* env, int slot, int request, int result, jobject data) {
  auto* state = activity_owner(slot, nullptr);
  if (!env || !state || !state->token || !state->activity) return false;
  bool posted = schedule_activity_result_transaction(env, state, request, result, data);
  if (!posted) clear_exception(env, "post Activity result");
  return posted;
}

bool target_host_on_permission_result(JNIEnv* env, int token_slot,
                                      int request_code, jobject permissions,
                                      jobject grants) {
  jobject target = nullptr;
  if (!env || !activity_owner(token_slot, &target)) return false;
  jobject recipient = env->NewLocalRef(target);
  if (!recipient) return false;
  jclass cls = env->GetObjectClass(recipient);
  if (!cls) {
    env->DeleteLocalRef(recipient);
    return false;
  }
  bool ok = false;
  jmethodID mid = env->GetMethodID(cls, "onRequestPermissionsResult",
                                   "(I[Ljava/lang/String;[I)V");
  if (mid) {
    env->CallVoidMethod(recipient, mid, jint(request_code), permissions,
                        grants);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onRequestPermissionsResult");
    } else {
      ok = true;
    }
  } else {
    clear_exception(env, "onRequestPermissionsResult lookup");
  }
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(recipient);
  return ok;
}

}  // namespace desk
