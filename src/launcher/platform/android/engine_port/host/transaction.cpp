#include "engine_internal.h"
#include "jni_support.h"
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

bool schedule_return_is_void(const char* desc) {
  if (!desc)
    return false;
  const char* close = strchr(desc, ')');
  return close && close[1] == 'V';
}

bool schedule_return_is_reference(const char* desc) {
  if (!desc)
    return false;
  const char* close = strchr(desc, ')');
  return close && (close[1] == 'L' || close[1] == '[');
}

bool invoke_confirmed_schedule(JNIEnv* env, jobject tx, jmethodID mid,
                               const char* desc) {
  if (!env || !tx || !mid || !desc)
    return false;
  if (schedule_return_is_void(desc)) {
    env->CallVoidMethod(tx, mid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return false;
    }
    return true;
  }
  if (schedule_return_is_reference(desc)) {
    jobject ret = env->CallObjectMethod(tx, mid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      if (ret)
        env->DeleteLocalRef(ret);
      return false;
    }
    if (ret)
      env->DeleteLocalRef(ret);
    return true;
  }
  host_log("schedule unsupported return descriptor=%s", desc);
  return false;
}

bool schedule_client_transaction(JNIEnv* env, jobject tx, HostState* st,
                                 jclass ct_cls) {
  if (!env || !tx || !ct_cls)
    return false;
  if (st && st->tx_schedule) {
    env->CallVoidMethod(tx, st->tx_schedule);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    else
      return true;
  }
  // Fixed object-return signatures used by recent framework versions.
  static const char* const kObjectSigs[] = {
      "()Landroid/app/servertransaction/ClientTransaction;",
      "()Landroid/os/IBinder;", "()Ljava/lang/Object;"};
  for (const char* sig : kObjectSigs) {
    jmethodID mid = env->GetMethodID(ct_cls, "schedule", sig);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      mid = nullptr;
    }
    if (!mid)
      continue;
    if (invoke_confirmed_schedule(env, tx, mid, sig))
      return true;
  }
  // Cached dynamic lookup (resolved and validated through reflection).
  bool dynamic_static = false;
  char dynamic_desc[256] = {};
  jmethodID dynamic_mid = framework_get_dynamic_method(
      env, "android/app/servertransaction/ClientTransaction", "schedule",
      &dynamic_static, dynamic_desc, sizeof(dynamic_desc));
  if (dynamic_mid && !dynamic_static && dynamic_desc[0]) {
    if (invoke_confirmed_schedule(env, tx, dynamic_mid, dynamic_desc))
      return true;
  }
  // Reflection fallback: every candidate must have its return type
  // confirmed.  A failed query aborts instead of assuming an object result.
  jclass class_cls = env->FindClass("java/lang/Class");
  jclass method_cls = env->FindClass("java/lang/reflect/Method");
  if (!class_cls || !method_cls) {
    env->ExceptionClear();
    if (class_cls)
      env->DeleteLocalRef(class_cls);
    if (method_cls)
      env->DeleteLocalRef(method_cls);
    host_log("schedule reflection aborted: class lookup failed");
    return false;
  }
  jmethodID gm = env->GetMethodID(class_cls, "getMethods",
                                  "()[Ljava/lang/reflect/Method;");
  jmethodID name_mid =
      env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
  jmethodID params_mid = env->GetMethodID(
      method_cls, "getParameterTypes", "()[Ljava/lang/Class;");
  jmethodID ret_mid = env->GetMethodID(
      method_cls, "getReturnType", "()Ljava/lang/Class;");
  jmethodID cname_mid =
      env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
  if (env->ExceptionCheck() || !gm || !name_mid || !params_mid || !ret_mid ||
      !cname_mid) {
    env->ExceptionClear();
    env->DeleteLocalRef(class_cls);
    env->DeleteLocalRef(method_cls);
    host_log("schedule reflection aborted: method query setup failed");
    return false;
  }
  jobjectArray methods =
      static_cast<jobjectArray>(env->CallObjectMethod(ct_cls, gm));
  if (env->ExceptionCheck() || !methods) {
    env->ExceptionClear();
    if (methods)
      env->DeleteLocalRef(methods);
    env->DeleteLocalRef(class_cls);
    env->DeleteLocalRef(method_cls);
    host_log("schedule reflection aborted: getMethods failed");
    return false;
  }
  bool scheduled = false;
  bool query_failed = false;
  jsize count = env->GetArrayLength(methods);
  for (jsize mi = 0; mi < count && !scheduled && !query_failed; ++mi) {
    jobject method = env->GetObjectArrayElement(methods, mi);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      query_failed = true;
      break;
    }
    if (!method)
      continue;
    jstring jname =
        static_cast<jstring>(env->CallObjectMethod(method, name_mid));
    if (env->ExceptionCheck() || !jname) {
      env->ExceptionClear();
      if (jname)
        env->DeleteLocalRef(jname);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    char name[128] = {};
    bool have_name = jni_copy_string(env, jname, name, sizeof(name));
    env->DeleteLocalRef(jname);
    if (!have_name) {
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    if (strcmp(name, "schedule") != 0) {
      env->DeleteLocalRef(method);
      continue;
    }
    jobjectArray params =
        static_cast<jobjectArray>(env->CallObjectMethod(method, params_mid));
    if (env->ExceptionCheck() || !params) {
      env->ExceptionClear();
      if (params)
        env->DeleteLocalRef(params);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    jsize param_count = env->GetArrayLength(params);
    env->DeleteLocalRef(params);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    if (param_count != 0) {
      env->DeleteLocalRef(method);
      continue;
    }
    jobject ret_cls = env->CallObjectMethod(method, ret_mid);
    if (env->ExceptionCheck() || !ret_cls) {
      env->ExceptionClear();
      if (ret_cls)
        env->DeleteLocalRef(ret_cls);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    jstring rname =
        static_cast<jstring>(env->CallObjectMethod(ret_cls, cname_mid));
    env->DeleteLocalRef(ret_cls);
    if (env->ExceptionCheck() || !rname) {
      env->ExceptionClear();
      if (rname)
        env->DeleteLocalRef(rname);
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    char ret_name[128] = {};
    bool have_ret = jni_copy_string(env, rname, ret_name, sizeof(ret_name));
    env->DeleteLocalRef(rname);
    if (!have_ret || !ret_name[0]) {
      env->DeleteLocalRef(method);
      query_failed = true;
      break;
    }
    bool returns_void = strcmp(ret_name, "void") == 0;
    bool returns_reference = ret_name[0] == '[';
    if (!returns_void && !returns_reference) {
      static const char* const kPrimitives[] = {
          "boolean", "byte", "char", "short", "int",
          "long", "float", "double"};
      bool primitive = false;
      for (const char* p : kPrimitives) {
        if (strcmp(ret_name, p) == 0) {
          primitive = true;
          break;
        }
      }
      if (primitive) {
        host_log("schedule reflection aborted: primitive return %s",
                 ret_name);
        env->DeleteLocalRef(method);
        query_failed = true;
        break;
      }
      returns_reference = true;
    }
    jmethodID reflected = env->FromReflectedMethod(method);
    if (env->ExceptionCheck() || !reflected) {
      env->ExceptionClear();
      env->DeleteLocalRef(method);
      query_failed = true;
      host_log("schedule reflection aborted: FromReflectedMethod failed");
      break;
    }
    if (returns_void) {
      env->CallVoidMethod(tx, reflected);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
      } else {
        scheduled = true;
      }
    } else if (returns_reference) {
      jobject ret = env->CallObjectMethod(tx, reflected);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        if (ret)
          env->DeleteLocalRef(ret);
      } else {
        if (ret)
          env->DeleteLocalRef(ret);
        scheduled = true;
      }
    }
    env->DeleteLocalRef(method);
  }
  if (!scheduled && query_failed)
    host_log("schedule reflection aborted: query failure");
  env->DeleteLocalRef(methods);
  env->DeleteLocalRef(class_cls);
  env->DeleteLocalRef(method_cls);
  return scheduled;
}

// Port of 0x293500 / 0x28d300 result dispatch: build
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

bool schedule_activity_result_transaction(JNIEnv* env, jobject host,
                                          HostState* st, int request_code,
                                          int result_code, jobject data) {
  if (!env || !host || !st)
    return false;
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

  jobject tx = nullptr;
  if (item) {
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
        if (!schedule_client_transaction(env, tx, st, ct_cls)) {
          env->DeleteLocalRef(tx);
          tx = nullptr;
        }
      }
      env->DeleteLocalRef(ct_cls);
    }
  }
  bool ok = tx != nullptr;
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
