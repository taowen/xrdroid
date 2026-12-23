// SPDX-License-Identifier: GPL-3.0-or-later
#include "transaction.h"
#include "jni_support.h"

namespace desk::host {
namespace {
constexpr auto item_class = "android/app/servertransaction/ActivityResultItem";
constexpr auto execute_signature =
    "(Landroid/app/ClientTransactionHandler;Landroid/app/ActivityThread$ActivityClientRecord;"
    "Landroid/app/servertransaction/PendingTransactionActions;)V";

// The reference probes the static factories before the token constructor
// (0x18d300, descriptor array at 0x255958). Cache boot-class methods only.
// A missing signature permits another lookup. A throwing call never does.
bool missing_method(JNIEnv* env) {
  auto error = env->ExceptionOccurred();
  if (!error) return false;
  env->ExceptionClear();
  auto type = env->FindClass("java/lang/NoSuchMethodError");
  if (!type) return false;
  bool missing = env->IsInstanceOf(error, type);
  if (!missing) env->Throw(error);
  env->DeleteLocalRef(error);
  env->DeleteLocalRef(type);
  return missing;
}

enum class Factory { unknown, list, list_flag, token, legacy };
struct ItemFactory {
  Factory kind = Factory::unknown;
  jmethodID method = nullptr;
};

ItemFactory resolve_item_factory(JNIEnv* env, jclass type) {
  if (!env->GetMethodID(type, "execute", execute_signature)) {
    if (!missing_method(env)) return {};
    return {Factory::legacy};
  }
  auto obtain = env->GetStaticMethodID(type, "obtain",
      "(Ljava/util/List;)Landroid/app/servertransaction/ActivityResultItem;");
  if (obtain) return {Factory::list, obtain};
  if (!missing_method(env)) return {};
  obtain = env->GetStaticMethodID(type, "obtain",
      "(Ljava/util/List;Z)Landroid/app/servertransaction/ActivityResultItem;");
  if (obtain) return {Factory::list_flag, obtain};
  if (!missing_method(env)) return {};
  auto ctor = env->GetMethodID(type, "<init>", "(Landroid/os/IBinder;Ljava/util/List;)V");
  if (ctor) return {Factory::token, ctor};
  if (!missing_method(env)) return {};
  return {Factory::legacy};
}

jobject result_item(JNIEnv* env, jobject token, jobject results) {
  auto type = env->FindClass(item_class);
  if (!type) return nullptr;
  static thread_local ItemFactory factory;
  if (factory.kind == Factory::unknown) factory = resolve_item_factory(env, type);
  switch (factory.kind) {
    case Factory::list:
      return env->CallStaticObjectMethod(type, factory.method, results);
    case Factory::list_flag:
      return env->CallStaticObjectMethod(type, factory.method, results, JNI_FALSE);
    case Factory::token:
      return env->NewObject(type, factory.method, token, results);
    case Factory::legacy:
      return results;
    default:
      return nullptr;
  }
}
}  // namespace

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
  auto payload = result_item(env, token, results);
  if (!payload || env->ExceptionCheck()) return false;
  auto stub = env->GetObjectClass(host);
  auto post = stub ? env->GetMethodID(stub, "postScheduledResult",
      "(ILjava/lang/Object;Ljava/lang/Object;)Z") : nullptr;
  return post && env->CallBooleanMethod(host, post, page, token, payload) && !env->ExceptionCheck();
}

// Only the main thread enters here. Keep the system token and its record
// registered throughout delivery. Calling back into the stub would reenter NC13.
bool deliver_framework_results(JNIEnv* env, jobject host, jobject target,
                               jobject token, jobject payload, bool resumed) {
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
  auto activity = env->GetFieldID(record, "activity", "Landroid/app/Activity;");
  if (!activity) return false;
  auto registered = env->GetObjectField(live, activity);
  if (!registered || !env->IsSameObject(host, registered)) return false;

  auto item = env->FindClass(item_class);
  if (!item) return false;
  const bool execute = env->IsInstanceOf(payload, item);
  jvalue args[3]{};
  if (execute) {
    auto actions = env->FindClass("android/app/servertransaction/PendingTransactionActions");
    auto init = actions ? env->GetMethodID(actions, "<init>", "()V") : nullptr;
    args[0].l = thread;
    args[1].l = live;
    args[2].l = init ? env->NewObject(actions, init) : nullptr;
  } else {
    args[0].l = live;
    args[1].l = payload;
    args[2].l = env->NewStringUTF("ACTIVITY_RESULT");
  }
  if (!args[2].l || env->ExceptionCheck()) return false;
  auto method = execute ? env->GetMethodID(item, "execute", execute_signature)
                        : env->GetMethodID(cls, "deliverResults",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Ljava/util/List;Ljava/lang/String;)V");
  if (!method) return false;

  // NC14 may still be queued behind this result. handleSendResult must use
  // the recipient's current pause state, not the stub's later resume.
  auto paused = execute ? env->GetFieldID(record, "paused", "Z") : nullptr;
  if (execute && !paused) return false;
  const jboolean previous = paused ? env->GetBooleanField(live, paused) : JNI_FALSE;
  const bool adjust = paused && previous != !resumed;
  if (env->ExceptionCheck()) return false;

  env->SetObjectField(live, activity, target);
  if (env->ExceptionCheck()) return false;
  if (adjust) env->SetBooleanField(live, paused, !resumed);
  if (!env->ExceptionCheck())
    env->CallVoidMethodA(execute ? payload : thread, method, args);

  // JNI field writes require a clear exception state, even during unwind.
  auto failure = env->ExceptionOccurred();
  if (failure) env->ExceptionClear();
  env->SetObjectField(live, activity, registered);
  if (adjust) env->SetBooleanField(live, paused, previous);
  if (failure) env->Throw(failure);
  return !env->ExceptionCheck();
}

}  // namespace desk::host
