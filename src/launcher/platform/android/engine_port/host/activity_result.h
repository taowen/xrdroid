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
  // NC13 constructs ResultInfo with null resultWho and no caller token.
  // Let Activity perform Fragment bookkeeping and choose the callback
  // overload. Only fall back on lookup failure, never after guest entry.
  auto type = env->FindClass("android/app/Activity");
  if (!type) return false;
  auto callback = env->GetMethodID(type, "dispatchActivityResult",
      "(Ljava/lang/String;IILandroid/content/Intent;Ljava/lang/String;)V");
  const bool framework = callback != nullptr;
  if (!framework) {
    env->ExceptionClear();
    callback = env->GetMethodID(type, "onActivityResult", "(IILandroid/content/Intent;)V");
  }
  env->DeleteLocalRef(type);
  if (!callback) return false;
  auto reason = framework ? env->NewStringUTF("ActivityResultItem") : nullptr;
  if (framework && !reason) return false;
  const jint code = request;
  request = -1;
  forget(code);
  if (framework) {
    env->CallVoidMethod(recipient, callback, nullptr, code, result, data, reason);
    env->DeleteLocalRef(reason);
  } else {
    env->CallVoidMethod(recipient, callback, code, result, data);
  }
  return !env->ExceptionCheck();
}

}  // namespace desk::host
