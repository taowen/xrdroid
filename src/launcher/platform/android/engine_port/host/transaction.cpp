// SPDX-License-Identifier: GPL-3.0-or-later
#include "binder_identity.h"
#include "transaction.h"
#include "jni_support.h"
#include "framework/application_thread.h"

#include <cstring>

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
enum class TransactionKind { result, new_intent, lifecycle };
jobject lifecycle_item(JNIEnv* env, jobject token, bool resume);

// 0x190f04 binds a local ApplicationThread to the transaction. Newer
// versions carry the token on the item rather than the transaction.
jobject activity_transaction(JNIEnv* env, jobject client, jobject token, jobject item, TransactionKind delivery) {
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
  jmethodID add = nullptr;
  if (obtain && delivery == TransactionKind::lifecycle) {
    add = env->GetMethodID(type, "setLifecycleStateRequest",
        "(Landroid/app/servertransaction/ActivityLifecycleItem;)V");
  } else {
    add = env->GetMethodID(type, obtain ? "addCallback" : "addTransactionItem",
        "(Landroid/app/servertransaction/ClientTransactionItem;)V");
  }
  if (!add) return nullptr;
  env->CallVoidMethod(transaction, add, item);
  // 0x192cec requests resume when the legacy lifecycle setter exists.
  if (obtain && delivery == TransactionKind::new_intent && !env->ExceptionCheck()) {
    auto set = env->GetMethodID(type, "setLifecycleStateRequest",
        "(Landroid/app/servertransaction/ActivityLifecycleItem;)V");
    if (set) {
      auto resume = lifecycle_item(env, token, true);
      if (!resume || env->ExceptionCheck()) return nullptr;
      env->CallVoidMethod(transaction, set, resume);
    } else if (!missing_method(env)) return nullptr;
  }
  return env->ExceptionCheck() ? nullptr : transaction;
}


// The reference probes obtain before constructors (0x18d300).
// Keep the selected method and its argument layout together.
struct TransactionFactory {
  jmethodID method = nullptr;
  const char* signature = nullptr;
  bool constructor = false;
};

TransactionFactory resolve_factory(JNIEnv* env, jclass type, const char* const* signatures) {
  for (auto sig = signatures; *sig; ++sig) {
    const bool ctor = std::strchr(*sig, ')')[1] == 'V';
    auto method = ctor ? env->GetMethodID(type, "<init>", *sig)
                       : env->GetStaticMethodID(type, "obtain", *sig);
    if (method) return {method, *sig, ctor};
    if (!missing_method(env)) break;
  }
  return {};
}

TransactionFactory resolve_lifecycle_factory(JNIEnv* env, jclass type, bool resume) {
  static constexpr const char* resume_signatures[] = {
      "(Z)Landroid/app/servertransaction/ResumeActivityItem;",
      "(ZZ)Landroid/app/servertransaction/ResumeActivityItem;",
      "(IZ)Landroid/app/servertransaction/ResumeActivityItem;",
      "(IZZ)Landroid/app/servertransaction/ResumeActivityItem;",
      "(Landroid/os/IBinder;ZZ)V",
      "(Landroid/os/IBinder;Z)V",
      nullptr};
  static constexpr const char* pause_signatures[] = {
      "(ZZIZZ)Landroid/app/servertransaction/PauseActivityItem;",
      "(ZZIZ)Landroid/app/servertransaction/PauseActivityItem;",
      "(Landroid/os/IBinder;ZZIZZ)Landroid/app/servertransaction/PauseActivityItem;",
      "(Landroid/os/IBinder;ZZIZ)Landroid/app/servertransaction/PauseActivityItem;",
      "()Landroid/app/servertransaction/PauseActivityItem;",
      "(Landroid/os/IBinder;ZZZZ)V",
      "(Landroid/os/IBinder;ZZZ)V",
      "(Landroid/os/IBinder;Z)V",
      "(Landroid/os/IBinder;)V",
      nullptr};
  return resolve_factory(env, type, resume ? resume_signatures : pause_signatures);
}

jobject lifecycle_item(JNIEnv* env, jobject token, bool resume) {
  auto type = env->FindClass(resume ? "android/app/servertransaction/ResumeActivityItem"
                                    : "android/app/servertransaction/PauseActivityItem");
  if (!type) return nullptr;
  static thread_local TransactionFactory factories[2];
  auto& factory = factories[resume];
  if (!factory.method) factory = resolve_lifecycle_factory(env, type, resume);
  if (!factory.method) return nullptr;

  // 0x191c54 supplies four zero ints and booleans false,false,true,false.
  // The third boolean suppresses duplicate pause reporting to the system.
  jvalue args[6]{};
  int index = 0, flags = 0;
  for (auto p = factory.signature + 1; *p != ')'; ++p, ++index) {
    if (*p == 'L') {
      args[index].l = token;
      p = std::strchr(p, ';');
    } else if (*p == 'Z') {
      args[index].z = !resume && ++flags == 3;
    }
  }
  return factory.constructor ? env->NewObjectA(type, factory.method, args)
                             : env->CallStaticObjectMethodA(type, factory.method, args);
}

// Reference NewIntentItem descriptors at 0x255928 and 0x255948.
// 0x192cec supplies zero flags and a separate resume request.
jobject new_intent_item(JNIEnv* env, jobject token, jobject intents) {
  static constexpr const char* signatures[] = {
      "(Ljava/util/List;ZZ)Landroid/app/servertransaction/NewIntentItem;",
      "(Ljava/util/List;Z)Landroid/app/servertransaction/NewIntentItem;",
      "(Ljava/util/List;)Landroid/app/servertransaction/NewIntentItem;",
      "(Landroid/os/IBinder;Ljava/util/List;Z)V",
      "(Landroid/os/IBinder;Ljava/util/List;)V", nullptr};
  auto type = env->FindClass("android/app/servertransaction/NewIntentItem");
  if (!type) return nullptr;
  static thread_local TransactionFactory factory;
  if (!factory.method) factory = resolve_factory(env, type, signatures);
  if (!factory.method) return nullptr;
  jvalue args[3]{};
  if (factory.constructor) {
    args[0].l = token;
    args[1].l = intents;
    return env->NewObjectA(type, factory.method, args);
  }
  args[0].l = intents;
  return env->CallStaticObjectMethodA(type, factory.method, args);
}

jobject singleton(JNIEnv* env, jobject value) {
  if (!value || env->ExceptionCheck()) return nullptr;
  auto list = env->FindClass("java/util/Collections");
  auto single = list ? env->GetStaticMethodID(list, "singletonList",
      "(Ljava/lang/Object;)Ljava/util/List;") : nullptr;
  return single ? env->CallStaticObjectMethod(list, single, value) : nullptr;
}

bool submit_activity(JNIEnv* env, HostState* state, jobject token, jobject payload,
                     TransactionKind delivery, jint event = 0) {
  if (!payload || env->ExceptionCheck()) return false;
  auto cls = env->FindClass("android/app/ActivityThread");
  auto current = cls ? env->GetStaticMethodID(cls, "currentActivityThread",
      "()Landroid/app/ActivityThread;") : nullptr;
  auto thread = current ? env->CallStaticObjectMethod(cls, current) : nullptr;
  if (!thread || env->ExceptionCheck()) return false;
  auto client = framework::application_thread(env, thread, cls);
  if (!client) return false;
  auto transaction = activity_transaction(env, client, token, payload, delivery);
  if (!transaction) return false;
  auto handler = get_obj_field(env, thread, cls, "mH", "Landroid/app/ActivityThread$H;");
  if (!handler) return false;
  auto stub = env->GetObjectClass(state->host);
  auto submit = stub ? env->GetMethodID(stub, "scheduleActivityTransaction",
      "(Landroid/os/Handler;Ljava/lang/Object;IIJLjava/lang/Object;)Z") : nullptr;
  return submit && env->CallBooleanMethod(state->host, submit, handler, transaction,
      state->token_slot, event, state->lifecycle_generation, token)
      && !env->ExceptionCheck();
}

}  // namespace

bool schedule_lifecycle_transaction(JNIEnv* env, HostState* state, jint event,
                                    jobject token) {
  if (!env || !state) return false;
  // 0x29151c / 0x291c54 take the token from Activity.mToken; callers that
  // already resolved it pass it in. Borrow it as a local ref either way.
  jobject local = token ? env->NewLocalRef(token)
                        : engine_stub_activity_token(env, state->activity);
  if (!local) return false;
  const bool ok = submit_activity(env, state, local,
                                  lifecycle_item(env, local, event == 1),
                                  TransactionKind::lifecycle, event);
  env->DeleteLocalRef(local);
  return ok;
}

bool schedule_new_intent(JNIEnv* env, HostState* state, jobject intent) {
  auto token = env->NewLocalRef(state->token);
  if (!token) return false;
  auto type = env->FindClass("com/android/internal/content/ReferrerIntent");
  auto ctor = type ? env->GetMethodID(type, "<init>",
      "(Landroid/content/Intent;Ljava/lang/String;)V") : nullptr;
  auto pkg = ctor ? env->NewStringUTF(state->pkg) : nullptr;
  auto intents = pkg ? singleton(env, env->NewObject(type, ctor, intent, pkg)) : nullptr;
  if (!intents || env->ExceptionCheck()) return false;
  return submit_activity(env, state, token, new_intent_item(env, token, intents), TransactionKind::new_intent);
}

// NC13 already consumed the request. Preserve null data and guest
// parcelables in the Framework transaction without another Intent copy.
bool schedule_activity_result_transaction(JNIEnv* env, HostState* state,
                                          int request, int result, jobject data) {
  auto token = env->NewLocalRef(state->token);
  if (!token) return false;
  auto type = env->FindClass("android/app/ResultInfo");
  auto ctor = type ? env->GetMethodID(type, "<init>",
      "(Ljava/lang/String;IILandroid/content/Intent;)V") : nullptr;
  auto info = ctor ? env->NewObject(type, ctor, nullptr, request, result, data) : nullptr;
  auto results = singleton(env, info);
  if (!results || env->ExceptionCheck()) return false;
  return submit_activity(env, state, token, result_item(env, token, results), TransactionKind::result);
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
// Its pre-state is PAUSED during this call, so it cannot restart a stopped slot.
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
    auto new_intent = env->FindClass("android/app/servertransaction/NewIntentItem");
    if (!new_intent || !result) return false;
    if (env->IsInstanceOf(item, new_intent)) {
      auto intents = get_obj_field(env, item, result, "mIntents", "Ljava/util/List;");
      jvalue args[2]{};
      args[0].l = live;
      args[1].l = intents;
      return intents && call_void(env, thread, cls, "handleNewIntent",
          "(Landroid/app/ActivityThread$ActivityClientRecord;Ljava/util/List;)V", args);
    }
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

static bool dispatch_activity(JNIEnv* env, jobject host, jobject token, jint event, jobject handler,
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
  if (base && event == 1) {
    auto finishing = env->GetMethodID(base, "isFinishing", "()Z");
    if (!finishing) return false;
    if (env->CallBooleanMethod(target, finishing)) return true;
    if (env->ExceptionCheck()) return false;
  }
  auto resumed = base ? env->GetFieldID(base, "mResumed", "Z") : nullptr;
  if (!resumed) return false;
  auto h = env->GetObjectClass(handler);
  auto dispatch = h ? env->GetMethodID(h, "handleMessage", "(Landroid/os/Message;)V") : nullptr;
  if (!dispatch) return false;

  constexpr int on_resume = 3, on_pause = 4;
  const int slot = state->token_slot;
  const auto generation = state->lifecycle_generation;
  env->SetObjectField(live, activity, target);
  if (env->ExceptionCheck()) return false;
  // The stub already completed the system transition. The executor needs
  // the recipient's pre-state, then the original stub state on unwind.
  const bool foreground = event != 0 || (previous == on_resume && state->started);
  const jint before = foreground && state->resumed ? on_resume : on_pause;
  if (previous != before) env->CallVoidMethod(live, set_state, before);
  bool delivered = !env->ExceptionCheck();
  if (delivered && foreground) env->CallVoidMethod(handler, dispatch, message);
  else if (delivered) delivered = dispatch_background(env, thread, cls, live, message);

  auto failure = env->ExceptionOccurred();
  if (failure) env->ExceptionClear();
  env->SetObjectField(live, activity, registered);
  env->CallVoidMethod(live, set_state, previous);
  // A throwing result can leave the foreground guest paused even after
  // the registered stub has been restored. Never retry the result itself.
  if (foreground && !env->ExceptionCheck() && activity_owner(slot, nullptr) == state &&
      generation == state->lifecycle_generation && env->IsSameObject(state->activity, target) &&
      env->IsSameObject(state->host, host) && desk::same_binder(env, state->token, token)) {
    const bool actual = env->GetBooleanField(target, resumed);
    if (failure && !event && before == on_resume && !actual && !env->ExceptionCheck()) {
      auto stub = env->GetObjectClass(host);
      auto interrupted = stub ? env->GetStaticMethodID(stub, "interruptedResult",
          "(Ljava/lang/Throwable;)Z") : nullptr;
      if (interrupted && env->CallStaticBooleanMethod(stub, interrupted, failure) &&
          !env->ExceptionCheck() && !schedule_lifecycle_transaction(env, state, 1))
        host_log("Could not schedule result recovery slot=%d", slot);
    }
    state->resumed = actual;
  }
  if (failure) {
    if (env->ExceptionCheck()) clear_exception(env, "Activity transaction cleanup");
    env->Throw(failure);
  }
  return delivered && !env->ExceptionCheck();
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_dispatchActivityTransaction(
    JNIEnv* env, jobject host, jint slot, jint event, jlong generation, jobject token,
    jobject handler, jobject message) {
  auto* state = activity_owner(slot, nullptr);
  if (!state || !env->IsSameObject(state->host, host) ||
      !desk::same_binder(env, state->token, token)) return;
  if (event && (!state->started || generation != state->lifecycle_generation ||
                state->resumed == (event == 1))) return;
  if (!dispatch_activity(env, host, token, event, handler, message, state)) {
    clear_exception(env, "Framework Activity transaction");
    host_log("Framework dispatch failed slot=%d event=%d", slot, event);
  }
}

}  // namespace desk::host
