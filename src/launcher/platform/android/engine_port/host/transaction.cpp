// SPDX-License-Identifier: GPL-3.0-or-later
#include "transaction.h"
#include "jni_support.h"

namespace desk::host {

// NC13 has already consumed the request. Keep the ResultInfo intact across
// the main queue, including null data and the original guest parcelables.
bool schedule_activity_result_transaction(JNIEnv* env, HostState* state,
                                          int request, int result, jobject data) {
  auto host = env->NewLocalRef(state->host);
  auto token = host ? env->NewLocalRef(state->token) : nullptr;
  int page = state->page_index;
  if (!token) return false;
  auto type = env->FindClass("android/app/ResultInfo");
  auto ctor = type ? env->GetMethodID(type, "<init>",
      "(Ljava/lang/String;IILandroid/content/Intent;)V") : nullptr;
  auto info = ctor ? env->NewObject(type, ctor, nullptr, request, result, data) : nullptr;
  if (!info || env->ExceptionCheck()) return false;
  auto list = env->FindClass("java/util/Collections");
  auto single = list ? env->GetStaticMethodID(list, "singletonList",
      "(Ljava/lang/Object;)Ljava/util/List;") : nullptr;
  auto results = single ? env->CallStaticObjectMethod(list, single, info) : nullptr;
  if (!results || env->ExceptionCheck()) return false;
  auto stub = env->GetObjectClass(host);
  auto post = stub ? env->GetMethodID(stub, "postScheduledResult",
      "(ILjava/lang/Object;Ljava/lang/Object;)Z") : nullptr;
  return post && env->CallBooleanMethod(host, post, page, token, results) && !env->ExceptionCheck();
}

// The registered token identifies the stub. A second transaction addressed
// to it would re-enter NC13, possibly consuming a newly registered request.
// Use ActivityThread's normal delivery with an unregistered guest record.
// Never replace the live record or change the foreground lifecycle state.
bool deliver_framework_results(JNIEnv* env, jobject host, jobject target,
                               jobject token, jobject results) {
  auto cls = env->FindClass("android/app/ActivityThread");
  auto current = cls ? env->GetStaticMethodID(cls, "currentActivityThread",
      "()Landroid/app/ActivityThread;") : nullptr;
  auto thread = current ? env->CallStaticObjectMethod(cls, current) : nullptr;
  if (!thread || env->ExceptionCheck()) return false;
  jvalue lookup[1]{};
  lookup[0].l = token;
  auto live = call_obj(env, thread, cls, "getActivityClient",
      "(Landroid/os/IBinder;)Landroid/app/ActivityThread$ActivityClientRecord;", lookup);
  if (!live) return false;
  auto record = env->GetObjectClass(live);
  if (!record) return false;
  constexpr auto activity_sig = "Landroid/app/Activity;";
  auto registered = get_obj_field(env, live, record, "activity", activity_sig);
  if (!registered || !env->IsSameObject(host, registered)) return false;

  auto ctor = env->GetMethodID(record, "<init>", "()V");
  auto guest = ctor ? env->NewObject(record, ctor) : nullptr;
  if (!guest || env->ExceptionCheck()) return false;
  auto activity = env->FindClass("android/app/Activity");
  if (!activity) return false;
  constexpr auto info_sig = "Landroid/content/pm/ActivityInfo;";
  constexpr auto intent_sig = "Landroid/content/Intent;";
  auto info = get_obj_field(env, target, activity, "mActivityInfo", info_sig);
  auto intent = get_obj_field(env, target, activity, "mIntent", intent_sig);
  if (!info || !set_obj_field(env, guest, record, "activity", activity_sig, target) ||
      !set_obj_field(env, guest, record, "token", "Landroid/os/IBinder;", token) ||
      !set_obj_field(env, guest, record, "activityInfo", info_sig, info) ||
      !set_obj_field(env, guest, record, "intent", intent_sig, intent)) return false;
  jvalue args[3]{};
  args[0].l = guest;
  args[1].l = results;
  args[2].l = env->NewStringUTF("ACTIVITY_RESULT");
  return args[2].l && call_void(env, thread, cls, "deliverResults",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Ljava/util/List;Ljava/lang/String;)V", args);
}

}  // namespace desk::host
