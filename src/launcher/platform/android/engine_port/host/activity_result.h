// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>

namespace desk::host {

// The caller handles any pending JNI exception. Once guest code has been
// entered, rolling back the UI must not restore the consumed request.
template<class Forget>
bool deliver_activity_result(JNIEnv* env, jobject recipient, jint& request,
                             jint result, jobject data, Forget forget) {
  if (request < 0) return true;
  auto type = env->GetObjectClass(recipient);
  if (!type) return false;
  auto callback = env->GetMethodID(type, "onActivityResult", "(IILandroid/content/Intent;)V");
  env->DeleteLocalRef(type);
  if (!callback) return false;
  const jint code = request;
  request = -1;
  forget(code);
  env->CallVoidMethod(recipient, callback, code, result, data);
  return !env->ExceptionCheck();
}

}  // namespace desk::host
