// SPDX-License-Identifier: GPL-3.0-or-later
#include "transaction.h"
#include "jni_support.h"
#include "framework/application_thread.h"

namespace desk::host {
namespace {
constexpr auto item_class = "android/app/servertransaction/ActivityResultItem";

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

enum class Factory { unknown, list, list_flag, token };
struct ItemFactory {
  Factory kind = Factory::unknown;
  jmethodID method = nullptr;
};

ItemFactory resolve_item_factory(JNIEnv* env, jclass type) {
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
  return {};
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
    default:
      return nullptr;
  }
}
// 0x190f04 binds a local ApplicationThread to the transaction. Newer
// versions carry the token on the item rather than the transaction.
jobject result_transaction(JNIEnv* env, jobject client, jobject token, jobject item) {
  auto type = env->FindClass("android/app/servertransaction/ClientTransaction");
  if (!type) return nullptr;
  auto obtain = env->GetStaticMethodID(type, "obtain",
      "(Landroid/app/IApplicationThread;Landroid/os/IBinder;)Landroid/app/servertransaction/ClientTransaction;");
  jobject transaction = nullptr;
  if (obtain) {
    transaction = env->CallStaticObjectMethod(type, obtain, client, token);
  } else {
    if (!missing_method(env)) return nullptr;
    auto init = env->GetMethodID(type, "<init>", "(Landroid/app/IApplicationThread;)V");
    if (!init) return nullptr;
    transaction = env->NewObject(type, init, client);
  }
  if (!transaction || env->ExceptionCheck()) return nullptr;
  auto add = env->GetMethodID(type, obtain ? "addCallback" : "addTransactionItem",
      "(Landroid/app/servertransaction/ClientTransactionItem;)V");
  if (!add) return nullptr;
  env->CallVoidMethod(transaction, add, item);
  return env->ExceptionCheck() ? nullptr : transaction;
}

}  // namespace

// NC13 already consumed the request. Preserve null data and guest
// parcelables in the Framework transaction without another Intent copy.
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
  auto cls = env->FindClass("android/app/ActivityThread");
  auto current = cls ? env->GetStaticMethodID(cls, "currentActivityThread",
      "()Landroid/app/ActivityThread;") : nullptr;
  auto thread = current ? env->CallStaticObjectMethod(cls, current) : nullptr;
  if (!thread || env->ExceptionCheck()) return false;
  auto client = framework::application_thread(env, thread, cls);
  if (!client) return false;
  auto transaction = result_transaction(env, client, token, payload);
  if (!transaction) return false;
  auto handler = get_obj_field(env, thread, cls, "mH", "Landroid/app/ActivityThread$H;");
  if (!handler) return false;
  auto stub = env->GetObjectClass(host);
  auto submit = stub ? env->GetMethodID(stub, "scheduleResult",
      "(Landroid/os/Handler;Ljava/lang/Object;ILjava/lang/Object;)Z") : nullptr;
  return submit && env->CallBooleanMethod(host, submit, handler, transaction, page, token)
      && !env->ExceptionCheck();
}

// 0x191290 supports both void and RemoteException-returning schedule.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubActivity_submitTransaction(JNIEnv* env, jclass, jobject transaction) {
  auto type = env->GetObjectClass(transaction);
  if (!type) return false;
  auto schedule = env->GetMethodID(type, "schedule", "()V");
  if (schedule) {
    env->CallVoidMethod(transaction, schedule);
    return !env->ExceptionCheck();
  }
  if (!missing_method(env)) return false;
  schedule = env->GetMethodID(type, "schedule", "()Landroid/os/RemoteException;");
  return schedule && !env->CallObjectMethod(transaction, schedule) && !env->ExceptionCheck();
}

// An NC13 for a covered caller must not bring it to the foreground.
// TransactionExecutor's last flag excludes the final lifecycle transition.
// Its pre-state is PAUSED during this call, so it cannot restart a stopped page.
static bool dispatch_background(JNIEnv* env, jobject thread, jclass cls, jobject live,
                                jobject message) {
  auto msg = env->GetObjectClass(message);
  auto transaction = msg ? get_obj_field(env, message, msg, "obj", "Ljava/lang/Object;") : nullptr;
  if (!transaction) return false;
  auto type = env->GetObjectClass(transaction);
  if (!type) return false;
  auto getter = env->GetMethodID(type, "getTransactionItems", "()Ljava/util/List;");
  const bool legacy = !getter;
  if (legacy && missing_method(env))
    getter = env->GetMethodID(type, "getCallbacks", "()Ljava/util/List;");
  if (!getter) return false;
  auto items = env->CallObjectMethod(transaction, getter);
  if (!items || env->ExceptionCheck()) return false;
  auto list = env->FindClass("java/util/List");
  jvalue index[1]{};
  auto item = list ? call_obj(env, items, list, "get", "(I)Ljava/lang/Object;", index) : nullptr;
  if (!item) return false;
  // Older ClientTransaction versions have a callback list and no
  // executeNonLifecycleItem. Keep the same scheduled message and token.
  if (legacy) {
    auto result = env->GetObjectClass(item);
    auto data = result ? get_obj_field(env, item, result, "mResultInfoList", "Ljava/util/List;") : nullptr;
    if (!data) return false;
    jvalue args[3]{};
    args[0].l = live;
    args[1].l = data;
    args[2].l = env->NewStringUTF("ACTIVITY_RESULT");
    return args[2].l && call_void(env, thread, cls, "handleSendResult",
        "(Landroid/app/ActivityThread$ActivityClientRecord;Ljava/util/List;Ljava/lang/String;)V", args);
  }
  auto executor = call_obj(env, thread, cls, "getTransactionExecutor",
      "()Landroid/app/servertransaction/TransactionExecutor;");
  if (!executor) return false;
  auto executor_type = env->GetObjectClass(executor);
  auto execute = executor_type ? env->GetMethodID(executor_type, "executeNonLifecycleItem",
      "(Landroid/app/servertransaction/ClientTransaction;"
      "Landroid/app/servertransaction/ClientTransactionItem;Z)V") : nullptr;
  if (!execute) return false;
  env->CallVoidMethod(executor, execute, transaction, item, JNI_TRUE);
  return !env->ExceptionCheck();
}

static bool dispatch_result(JNIEnv* env, jobject host, jobject token, jobject handler,
                            jobject message, HostState* state) {
  auto target = env->NewLocalRef(state->activity);
  if (!target) return false;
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

  auto get_state = env->GetMethodID(record, "getLifecycleState", "()I");
  if (!get_state) return false;
  const jint previous = env->CallIntMethod(live, get_state);
  if (env->ExceptionCheck()) return false;
  auto set_state = env->GetMethodID(record, "setState", "(I)V");
  if (!set_state) return false;
  auto base = env->FindClass("android/app/Activity");
  auto resumed = base ? env->GetFieldID(base, "mResumed", "Z") : nullptr;
  if (!resumed) return false;
  auto h = env->GetObjectClass(handler);
  auto dispatch = h ? env->GetMethodID(h, "handleMessage", "(Landroid/os/Message;)V") : nullptr;
  if (!dispatch) return false;

  constexpr int on_resume = 3, on_pause = 4;
  const int page = state->page_index;
  const auto generation = state->lifecycle_generation;
  env->SetObjectField(live, activity, target);
  if (env->ExceptionCheck()) return false;
  const bool foreground = previous == on_resume && state->started;
  if (!foreground || !state->resumed) env->CallVoidMethod(live, set_state, on_pause);
  bool delivered = !env->ExceptionCheck();
  if (delivered && foreground) env->CallVoidMethod(handler, dispatch, message);
  else if (delivered) delivered = dispatch_background(env, thread, cls, live, message);

  auto failure = env->ExceptionOccurred();
  if (failure) env->ExceptionClear();
  env->SetObjectField(live, activity, registered);
  env->CallVoidMethod(live, set_state, previous);
  if (failure) env->Throw(failure);
  if (foreground && !env->ExceptionCheck() && page_owner(page, nullptr) == state &&
      generation == state->lifecycle_generation && env->IsSameObject(state->activity, target))
    state->resumed = env->GetBooleanField(target, resumed);
  return delivered && !env->ExceptionCheck();
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_dispatchResultTransaction(
    JNIEnv* env, jobject host, jint page, jobject token, jobject handler, jobject message) {
  auto* state = page_owner(page, nullptr);
  if (!state || !env->IsSameObject(state->host, host) ||
      !env->IsSameObject(state->token, token)) return;
  if (!dispatch_result(env, host, token, handler, message, state)) {
    clear_exception(env, "Framework Activity result");
    host_log("Framework result delivery failed for page %d", page);
  }
}

}  // namespace desk::host
