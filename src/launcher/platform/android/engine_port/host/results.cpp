// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine_internal.h"
#include "jni_support.h"
#include "session.h"
#include "transaction.h"

namespace desk {

using namespace host;

bool target_host_on_activity_result(JNIEnv* env, int page, int request, int result, jobject data) {
  auto* state = page_owner(page, nullptr);
  if (!env || !state || !state->token || !state->activity) return false;
  bool posted = schedule_activity_result_transaction(env, state, request, result, data);
  if (!posted) clear_exception(env, "post Activity result");
  return posted;
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_deliverScheduledResult(
    JNIEnv* env, jobject host, jint page, jobject token, jobject payload) {
  auto* state = page_owner(page, nullptr);
  if (!state || !env->IsSameObject(state->host, host) ||
      !env->IsSameObject(state->token, token)) return;
  auto target = env->NewLocalRef(state->activity);
  if (target && !deliver_framework_results(env, host, target, token, payload, state->resumed)) {
    clear_exception(env, "Framework Activity result");
    host_log("Framework result delivery failed for page %d", page);
  }
}

bool target_host_on_permission_result(JNIEnv* env, int page_index,
                                      int request_code, jobject permissions,
                                      jobject grants) {
  jobject target = nullptr;
  if (!env || !page_owner(page_index, &target)) return false;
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
