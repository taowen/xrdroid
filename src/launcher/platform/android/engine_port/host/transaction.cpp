#include "engine_internal.h"
#include "schedule.h"
#include "result_payload.h"
#include "session.h"
#include "transaction.h"

namespace desk::host {

jmethodID find_method_try(JNIEnv* env, jclass cls, const char* name,
                          const char* const* sigs, int count, bool is_static) {
  if (!env || !cls || !name)
    return nullptr;
  for (int i = 0; i < count; ++i) {
    jmethodID mid = is_static
                        ? env->GetStaticMethodID(cls, name, sigs[i])
                        : env->GetMethodID(cls, name, sigs[i]);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      mid = nullptr;
    }
    if (mid)
      return mid;
  }
  return nullptr;
}

static bool schedule_client_transaction(JNIEnv* env, jobject tx, jclass ct_cls,
                                        jobject host, int page, int request, int result, jobject data) {
  // Only the asynchronous path may receive a parcelled copy. Computing
  // the URI can re-enter the guest, so resolve the session afterwards.
  auto key = result_uri(env, data);
  if (env->ExceptionCheck()) return false;
  auto* state = page_owner(page, nullptr);
  if (!state || !env->IsSameObject(state->host, host)) return false;
  jobject saved = data ? env->NewGlobalRef(data) : nullptr;
  if (data && !saved) return false;
  state->receipts.push_back({request, result, saved, std::move(key)});
  auto* pending = &state->receipts.back();
  bool ok = schedule_once(env, tx, ct_cls, state->tx_schedule, [&] {
    // Use the shared Framework cache for ROM-specific reference returns.
    bool is_static = false;
    char desc[256] = {};
    auto id = framework_get_dynamic_method(
        env, "android/app/servertransaction/ClientTransaction", "schedule",
        &is_static, desc, sizeof(desc));
    if (!id || is_static || strncmp(desc, "()", 2) ||
        (desc[2] != 'V' && desc[2] != 'L' && desc[2] != '['))
      return ScheduleMethod{};
    return ScheduleMethod{id, desc[2] == 'V'};
  });
  if (!ok && page_owner(page, nullptr) == state) {
    for (auto it = state->receipts.begin(); it != state->receipts.end(); ++it) {
      if (&*it != pending) continue;
      delete_global(env, it->data);
      state->receipts.erase(it);
      break;
    }
  }
  return ok;
}

// ResultInfo(null, requestCode, resultCode, data) -> ArrayList ->
// ActivityResultItem -> ClientTransaction(obtain or ctor) -> addCallback ->
// schedule.  The transaction executes through the ActivityThread framework;
// the virtual page itself is also notified through its host session.
// framework_find_class returns a borrowed global. Transaction cleanup
// owns local references regardless of whether the cache or FindClass won.
jclass local_framework_class(JNIEnv* env, const char* name) {
  jclass cached = framework_find_class(env, name);
  return cached ? static_cast<jclass>(env->NewLocalRef(cached)) : nullptr;
}

// PICO API 36 requests RESUMED after ActivityResultItem, even for stopped
// records. Queue the Framework delivery step alone when that change is active.
void deliver_framework_results(JNIEnv* env, jobject host, jobject token, jobject results) {
  auto cls = env->FindClass("android/app/ActivityThread");
  if (!cls) return;
  auto current = env->GetStaticMethodID(cls, "currentActivityThread", "()Landroid/app/ActivityThread;");
  if (!current) return;
  auto thread = env->CallStaticObjectMethod(cls, current);
  if (!thread) return;
  auto lookup = env->GetMethodID(cls, "getActivityClient",
      "(Landroid/os/IBinder;)Landroid/app/ActivityThread$ActivityClientRecord;");
  if (!lookup) return;
  auto record = env->CallObjectMethod(thread, lookup, token);
  if (!record) return;
  auto type = env->GetObjectClass(record);
  if (!type) return;
  auto field = env->GetFieldID(type, "activity", "Landroid/app/Activity;");
  if (!field || !env->IsSameObject(host, env->GetObjectField(record, field))) return;
  auto deliver = env->GetMethodID(cls, "deliverResults",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Ljava/util/List;Ljava/lang/String;)V");
  if (!deliver) return;
  auto reason = env->NewStringUTF("ACTIVITY_RESULT");
  if (reason) env->CallVoidMethod(thread, deliver, record, results, reason);
}

bool schedule_activity_result_transaction(JNIEnv* env, jobject host,
                                          HostState* st, int request_code,
                                          int result_code, jobject data) {
  if (!env || !host || !st)
    return false;
  const int page = st->page_index;
  jclass at_cls = local_framework_class(env, "android/app/ActivityThread");
  if (!at_cls) {
    at_cls = env->FindClass("android/app/ActivityThread");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      at_cls = nullptr;
    }
  }
  if (!at_cls)
    return false;
  jmethodID current_mid = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current_mid) {
    current_mid = env->GetStaticMethodID(
        at_cls, "currentActivityThread", "()Landroid/app/ActivityThread;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      current_mid = nullptr;
    }
  }
  jobject thread =
      current_mid ? env->CallStaticObjectMethod(at_cls, current_mid) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    thread = nullptr;
  }
  if (!thread) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  const char* gat_sigs[] = {
      "()Landroid/app/ActivityThread$ApplicationThread;",
      "()Landroid/app/IApplicationThread;"};
  jmethodID gat = find_method_try(env, at_cls, "getApplicationThread",
                                  gat_sigs, 2, false);
  if (!gat) {
    gat = framework_get_dynamic_method(env, "android/app/ActivityThread",
                                       "getApplicationThread", nullptr, nullptr,
                                       0);
  }
  jobject app_thread = gat ? env->CallObjectMethod(thread, gat) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    app_thread = nullptr;
  }
  env->DeleteLocalRef(thread);
  if (!app_thread) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  jobject token = nullptr;
  bool token_local = false;
  if (st->token) {
    token = env->NewLocalRef(st->token);
    token_local = token != nullptr;
  }
  if (!token) {
    jclass act_cls = env->FindClass("android/app/Activity");
    if (act_cls) {
      jfieldID tf = env->GetFieldID(act_cls, "mToken",
                                    "Landroid/os/IBinder;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        tf = nullptr;
      }
      if (tf) {
        token = env->GetObjectField(host, tf);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          token = nullptr;
        }
        token_local = token != nullptr;
      }
      env->DeleteLocalRef(act_cls);
    }
  }
  if (!token) {
    int slot = stub_activity_index_from_instance(env, host);
    token = engine_stub_token_for_index(env, slot);
    token_local = token != nullptr;
  }
  if (!token) {
    env->DeleteLocalRef(app_thread);
    env->DeleteLocalRef(at_cls);
    return false;
  }

  jclass ri_cls = local_framework_class(env, "android/app/ResultInfo");
  jmethodID ri_ctor = framework_get_method(
      env, "android/app/ResultInfo", "<init>",
      "(Ljava/lang/String;IILandroid/content/Intent;)V", false);
  jclass list_cls = local_framework_class(env, "java/util/ArrayList");
  jmethodID list_ctor = framework_get_method(
      env, "java/util/ArrayList", "<init>", "()V", false);
  jmethodID list_add = framework_get_method(
      env, "java/util/ArrayList", "add", "(Ljava/lang/Object;)Z", false);
  if (!ri_cls || !ri_ctor || !list_cls || !list_ctor || !list_add) {
    if (token_local)
      env->DeleteLocalRef(token);
    env->DeleteLocalRef(app_thread);
    env->DeleteLocalRef(at_cls);
    return false;
  }

  jobject result_info =
      env->NewObject(ri_cls, ri_ctor, static_cast<jstring>(nullptr),
                     static_cast<jint>(request_code),
                     static_cast<jint>(result_code), data);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result_info = nullptr;
  }
  jobject list = list_cls ? env->NewObject(list_cls, list_ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    list = nullptr;
  }
  bool list_ok = false;
  if (result_info && list) {
    jboolean added = env->CallBooleanMethod(list, list_add, result_info);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      added = JNI_FALSE;
    }
    list_ok = added != JNI_FALSE;
  }
  if (!list_ok) {
    if (list)
      env->DeleteLocalRef(list);
    if (result_info)
      env->DeleteLocalRef(result_info);
    if (token_local)
      env->DeleteLocalRef(token);
    env->DeleteLocalRef(app_thread);
    env->DeleteLocalRef(at_cls);
    return false;
  }

  jclass ari_cls =
      local_framework_class(env, "android/app/servertransaction/ActivityResultItem");
  if (!ari_cls) {
    ari_cls = env->FindClass(
        "android/app/servertransaction/ActivityResultItem");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      ari_cls = nullptr;
    }
  }
  jobject item = nullptr;
  if (ari_cls) {
    const char* obtain_sigs[] = {
        "(Ljava/util/List;)Landroid/app/servertransaction/ActivityResultItem;"};
    jmethodID obtain = find_method_try(env, ari_cls, "obtain", obtain_sigs, 1,
                                       true);
    if (obtain) {
      item = env->CallStaticObjectMethod(ari_cls, obtain, list);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        item = nullptr;
      }
    }
    if (!item) {
      const char* ctor_sigs[] = {"(Ljava/util/List;)V",
                                 "(Landroid/os/IBinder;Ljava/util/List;)V",
                                 "(Landroid/os/IBinder;Ljava/util/List;Z)V",
                                 "(Ljava/util/List;Z)V"};
      jmethodID ctor =
          find_method_try(env, ari_cls, "<init>", ctor_sigs, 1, false);
      if (ctor) {
        item = env->NewObject(ari_cls, ctor, list);
      } else {
        jmethodID with_token = find_method_try(
            env, ari_cls, "<init>", ctor_sigs + 1, 1, false);
        if (with_token)
          item = env->NewObject(ari_cls, with_token, token, list);
        else {
          jmethodID with_token_flag = find_method_try(
              env, ari_cls, "<init>", ctor_sigs + 2, 1, false);
          if (with_token_flag)
            item = env->NewObject(ari_cls, with_token_flag, token, list,
                                  JNI_FALSE);
          else {
            jmethodID with_flag = find_method_try(env, ari_cls, "<init>",
                                                  ctor_sigs + 3, 1, false);
            if (with_flag)
              item = env->NewObject(ari_cls, with_flag, list, JNI_FALSE);
          }
        }
      }
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        item = nullptr;
      }
    }
  }

  bool force_resume = false;
  bool posted = false;
  if (item) {
    auto post_state = env->GetMethodID(ari_cls, "getPostExecutionState", "()I");
    if (post_state) force_resume = env->CallIntMethod(item, post_state) == 3;
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (force_resume) {
      auto cls = env->GetObjectClass(host);
      auto post = cls ? env->GetMethodID(cls, "postScheduledResult",
          "(IILjava/lang/Object;Ljava/lang/Object;)Z") : nullptr;
      if (post) posted = env->CallBooleanMethod(host, post, page, request_code, token, list);
      if (cls) env->DeleteLocalRef(cls);
    }
  }
  jobject tx = nullptr;
  if (item && !force_resume) {
    jclass ct_cls = local_framework_class(
        env, "android/app/servertransaction/ClientTransaction");
    if (!ct_cls) {
      ct_cls = env->FindClass(
          "android/app/servertransaction/ClientTransaction");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        ct_cls = nullptr;
      }
    }
    if (ct_cls) {
      jmethodID obtain = st->tx_obtain;
      if (!obtain)
        obtain = framework_get_method(
            env, "android/app/servertransaction/ClientTransaction", "obtain",
            "(Landroid/app/IApplicationThread;Landroid/os/IBinder;)"
            "Landroid/app/servertransaction/ClientTransaction;",
            true);
      if (obtain) {
        tx = env->CallStaticObjectMethod(ct_cls, obtain, app_thread, token);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          tx = nullptr;
        }
      }
      if (!tx) {
        jmethodID ct_ctor = env->GetMethodID(
            ct_cls, "<init>", "(Landroid/app/IApplicationThread;)V");
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          ct_ctor = nullptr;
        }
        if (ct_ctor) {
          tx = env->NewObject(ct_cls, ct_ctor, app_thread);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            tx = nullptr;
          }
        }
        if (tx) {
          jmethodID set_token = env->GetMethodID(
              ct_cls, "setActivityTokenIfNotSet", "(Landroid/os/IBinder;)V");
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            set_token = nullptr;
          }
          if (set_token) {
            env->CallVoidMethod(tx, set_token, token);
          } else {
            jfieldID tok_fid = framework_get_field(
                env, "android/app/servertransaction/ClientTransaction",
                "mActivityToken", "Landroid/os/IBinder;", false);
            if (tok_fid)
              env->SetObjectField(tx, tok_fid, token);
          }
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            env->DeleteLocalRef(tx);
            tx = nullptr;
          }
        }
      }
      if (tx) {
        jmethodID add_cb = nullptr;
        int api = android_get_device_api_level();
        if (api > 0x22) {
          jmethodID add_item = env->GetMethodID(
              ct_cls, "addTransactionItem",
              "(Landroid/app/servertransaction/ClientTransactionItem;)V");
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            add_item = nullptr;
          }
          if (add_item)
            add_cb = add_item;
        }
        if (!add_cb) {
          add_cb = st->tx_add_callback;
          if (!add_cb)
            add_cb = framework_get_method(
                env, "android/app/servertransaction/ClientTransaction",
                "addCallback",
                "(Landroid/app/servertransaction/ClientTransactionItem;)V",
                false);
        }
        if (!add_cb) {
          add_cb = env->GetMethodID(
              ct_cls, "addTransactionItem",
              "(Landroid/app/servertransaction/ClientTransactionItem;)V");
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            add_cb = nullptr;
          }
        }
        if (!add_cb) {
          env->DeleteLocalRef(tx);
          tx = nullptr;
        } else {
          env->CallVoidMethod(tx, add_cb, item);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            env->DeleteLocalRef(tx);
            tx = nullptr;
          }
        }
      }
      if (tx) {
        if (!schedule_client_transaction(env, tx, ct_cls, host, page, request_code, result_code, data)) {
          env->DeleteLocalRef(tx);
          tx = nullptr;
        }
      }
      env->DeleteLocalRef(ct_cls);
    }
  }
  bool ok = posted || tx != nullptr;
  if (tx)
    env->DeleteLocalRef(tx);
  if (ari_cls)
    env->DeleteLocalRef(ari_cls);
  if (item)
    env->DeleteLocalRef(item);
  env->DeleteLocalRef(list);
  env->DeleteLocalRef(result_info);
  env->DeleteLocalRef(list_cls);
  env->DeleteLocalRef(ri_cls);
  if (token_local)
    env->DeleteLocalRef(token);
  env->DeleteLocalRef(app_thread);
  env->DeleteLocalRef(at_cls);
  return ok;
}

}  // namespace desk::host
