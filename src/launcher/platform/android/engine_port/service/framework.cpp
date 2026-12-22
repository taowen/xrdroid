#include "framework.h"
#include "common/log.h"

namespace desk::service {

jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig);

jfieldID activity_thread_services_field(JNIEnv* env, jclass at_cls) {
  jfieldID fid = framework_get_field(env, "android/app/ActivityThread",
                                     "mServices", "Landroid/util/ArrayMap;",
                                     false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!fid)
    fid = env->GetFieldID(at_cls, "mServices", "Landroid/util/ArrayMap;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  return fid;
}

jobject activity_thread_service_lookup(JNIEnv* env, jobject at, jclass at_cls,
                                       jobject token) {
  if (!env || !at || !at_cls || !token)
    return nullptr;
  jfieldID services_fid = activity_thread_services_field(env, at_cls);
  if (!services_fid)
    return nullptr;
  jobject services = env->GetObjectField(at, services_fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  jobject service = nullptr;
  if (services) {
    jclass map_cls = env->GetObjectClass(services);
    jmethodID get_mid =
        map_cls ? env->GetMethodID(map_cls, "get",
                                   "(Ljava/lang/Object;)Ljava/lang/Object;")
                : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_mid = nullptr;
    }
    if (get_mid) {
      service = env->CallObjectMethod(services, get_mid, token);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        service = nullptr;
      }
    }
    if (map_cls)
      env->DeleteLocalRef(map_cls);
    env->DeleteLocalRef(services);
  }
  return service;
}

void set_object_field_fw(JNIEnv* env, jclass cls, jobject obj,
                         const char* cls_name, const char* name,
                         const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!fid)
    fid = find_field(env, cls, name, sig);
  if (fid) {
    env->SetObjectField(obj, fid, value);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
}

jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig) {
  if (!env || !cls || !name)
    return nullptr;
  jclass cur = static_cast<jclass>(env->NewLocalRef(cls));
  while (cur) {
    jfieldID fid = env->GetFieldID(cur, name, sig);
    if (fid) {
      env->DeleteLocalRef(cur);
      return fid;
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    jclass super = env->GetSuperclass(cur);
    env->DeleteLocalRef(cur);
    cur = super;
  }
  return nullptr;
}

void set_string_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* value) {
  if (!env || !obj || !value || !*value)
    return;
  jfieldID fid = find_field(env, cls, name, "Ljava/lang/String;");
  if (!fid)
    return;
  jstring jvalue = env->NewStringUTF(value);
  if (jvalue) {
    env->SetObjectField(obj, fid, jvalue);
    env->DeleteLocalRef(jvalue);
  }
}

void set_object_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = find_field(env, cls, name, sig);
  if (fid)
    env->SetObjectField(obj, fid, value);
}

void set_int_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                   jint value) {
  if (!env || !obj)
    return;
  jfieldID fid = find_field(env, cls, name, "I");
  if (fid)
    env->SetIntField(obj, fid, value);
}

void clear_jni_exception(JNIEnv* env, const char* where) {
  if (!env || !env->ExceptionCheck())
    return;
  env->ExceptionClear();
}

jobject make_target_application_info(JNIEnv* env, jobject host_app) {
  jobject app_info = nullptr;
  jclass ai_cls = env->FindClass("android/content/pm/ApplicationInfo");
  if (!ai_cls) {
    clear_jni_exception(env, "find ApplicationInfo");
    return nullptr;
  }
  if (host_app && g_target_package[0]) {
    jobject pm = jni_call_object(env, host_app, "getPackageManager",
                                 "()Landroid/content/pm/PackageManager;");
    if (pm) {
      jclass pm_cls = env->GetObjectClass(pm);
      // Runtime PackageManager lookup (original 0025b688 -> 0025b8b0).
      jmethodID runtime = pm_cls ? env->GetMethodID(
          pm_cls, "getApplicationInfo",
          "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;") : nullptr;
      if (runtime) {
        jstring jpkg = env->NewStringUTF(g_target_package);
        app_info = env->CallObjectMethod(pm, runtime, jpkg, jint(0));
        if (jpkg)
          env->DeleteLocalRef(jpkg);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          app_info = nullptr;
        }
      } else if (env->ExceptionCheck()) {
        env->ExceptionClear();
      }
      // Archive fallback when the target package is not installed in the host.
      if (!app_info && g_target_apk[0]) {
        jmethodID archive = pm_cls ? env->GetMethodID(
            pm_cls, "getPackageArchiveInfo",
            "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;") : nullptr;
        if (archive) {
          jstring jpath = env->NewStringUTF(g_target_apk);
          jobject pkg = env->CallObjectMethod(pm, archive, jpath, jint(0));
          if (jpath)
            env->DeleteLocalRef(jpath);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            pkg = nullptr;
          }
          if (pkg) {
            jclass pkg_cls = env->GetObjectClass(pkg);
            jfieldID ai_fid = pkg_cls ? env->GetFieldID(
                pkg_cls, "applicationInfo",
                "Landroid/content/pm/ApplicationInfo;") : nullptr;
            if (env->ExceptionCheck()) {
              env->ExceptionClear();
              ai_fid = nullptr;
            }
            if (ai_fid)
              app_info = env->GetObjectField(pkg, ai_fid);
            if (pkg_cls)
              env->DeleteLocalRef(pkg_cls);
            env->DeleteLocalRef(pkg);
          }
        } else if (env->ExceptionCheck()) {
          env->ExceptionClear();
        }
      }
      if (pm_cls)
        env->DeleteLocalRef(pm_cls);
      env->DeleteLocalRef(pm);
    }
  }
  if (!app_info) {
    jmethodID ctor = env->GetMethodID(ai_cls, "<init>", "()V");
    if (ctor)
      app_info = env->NewObject(ai_cls, ctor);
    else
      clear_jni_exception(env, "ApplicationInfo.<init>");
  }
  if (app_info) {
    set_string_field(env, ai_cls, app_info, "packageName", g_target_package);
    set_string_field(env, ai_cls, app_info, "sourceDir", g_target_apk);
    set_string_field(env, ai_cls, app_info, "publicSourceDir", g_target_apk);
    if (g_data_dir[0]) {
      set_string_field(env, ai_cls, app_info, "dataDir", g_data_dir);
      set_string_field(env, ai_cls, app_info, "deviceProtectedDataDir",
                       g_data_dir);
      set_string_field(env, ai_cls, app_info, "credentialProtectedDataDir",
                       g_data_dir);
    }
    if (g_target_lib[0])
      set_string_field(env, ai_cls, app_info, "nativeLibraryDir", g_target_lib);
    if (g_app_class[0])
      set_string_field(env, ai_cls, app_info, "className", g_app_class);
    if (g_target_package[0])
      set_string_field(env, ai_cls, app_info, "processName", g_target_package);
    set_int_field(env, ai_cls, app_info, "uid", static_cast<jint>(getuid()));
    jfieldID enabled = find_field(env, ai_cls, "enabled", "Z");
    if (enabled)
      env->SetBooleanField(app_info, enabled, JNI_TRUE);
  }
  env->DeleteLocalRef(ai_cls);
  return app_info;
}
jobject activity_thread_mh(JNIEnv* env, jobject at, jclass at_cls) {
  if (!env || !at || !at_cls)
    return nullptr;
  jfieldID fid = framework_get_field(env, "android/app/ActivityThread", "mH",
                                     "Landroid/app/ActivityThread$H;", false);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (!fid)
    fid = find_field(env, at_cls, "mH", "Landroid/app/ActivityThread$H;");
  if (!fid)
    return nullptr;
  jobject mh = env->GetObjectField(at, fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    mh = nullptr;
  }
  return mh;
}

// 002979c4: resolve ActivityThread$H message constants by field name.
int h_message_what(JNIEnv* env, jobject mh, const char* name, int fallback) {
  if (!env || !mh || !name)
    return fallback;
  jclass h_cls = env->GetObjectClass(mh);
  if (!h_cls) {
    env->ExceptionClear();
    return fallback;
  }
  int value = fallback;
  jfieldID static_fid = env->GetStaticFieldID(h_cls, name, "I");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    static_fid = nullptr;
  }
  if (static_fid) {
    jint read = env->GetStaticIntField(h_cls, static_fid);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      read = fallback;
    }
    value = read;
  } else {
    jfieldID fid = env->GetFieldID(h_cls, name, "I");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      fid = nullptr;
    }
    if (fid) {
      jint read = env->GetIntField(mh, fid);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        read = fallback;
      }
      value = read;
    }
  }
  env->DeleteLocalRef(h_cls);
  return value;
}

// 0027ace4: obtainMessage(what, obj) followed by Message.sendToTarget().
bool send_activity_thread_message(JNIEnv* env, jobject at, jclass at_cls,
                                  const char* what_name, int fallback_what,
                                  jobject payload) {
  if (!env || !at || !at_cls || !payload)
    return false;
  jobject mh = activity_thread_mh(env, at, at_cls);
  if (!mh)
    return false;
  int what = h_message_what(env, mh, what_name, fallback_what);
  jclass h_cls = env->GetObjectClass(mh);
  jmethodID obtain = h_cls
                         ? env->GetMethodID(
                               h_cls, "obtainMessage",
                               "(ILjava/lang/Object;)Landroid/os/Message;")
                         : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    obtain = nullptr;
  }
  jobject msg = obtain ? env->CallObjectMethod(mh, obtain, jint(what), payload)
                       : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    msg = nullptr;
  }
  bool sent = false;
  if (msg) {
    jclass msg_cls = env->GetObjectClass(msg);
    jmethodID send =
        msg_cls ? env->GetMethodID(msg_cls, "sendToTarget", "()V") : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      send = nullptr;
    }
    if (send) {
      env->CallVoidMethod(msg, send);
      if (env->ExceptionCheck())
        env->ExceptionClear();
      else
        sent = true;
    }
    if (msg_cls)
      env->DeleteLocalRef(msg_cls);
    env->DeleteLocalRef(msg);
  }
  if (h_cls)
    env->DeleteLocalRef(h_cls);
  env->DeleteLocalRef(mh);
  return sent;
}

void set_object_field_compat(JNIEnv* env, jclass cls, jobject obj,
                             const char* cls_name, const char* name,
                             const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (!fid)
    fid = find_field(env, cls, name, sig);
  if (fid) {
    env->SetObjectField(obj, fid, value);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
}

// 0027b564: build ServiceArgsData(token, args, startId, flags) and post it
// through ActivityThread$H using the SERVICE_ARGS message.
jobject make_service_args_data(JNIEnv* env, jobject token, jobject intent,
                               int start_id) {
  jclass cls = env->FindClass("android/app/ActivityThread$ServiceArgsData");
  if (!cls) {
    env->ExceptionClear();
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
  jobject data = ctor ? env->NewObject(cls, ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    data = nullptr;
  }
  if (data) {
    set_object_field_compat(env, cls, data,
                            "android/app/ActivityThread$ServiceArgsData",
                            "token", "Landroid/os/IBinder;", token);
    if (intent) {
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$ServiceArgsData",
                              "args", "Landroid/content/Intent;", intent);
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$ServiceArgsData",
                              "intent", "Landroid/content/Intent;", intent);
    }
    jfieldID sid = find_field(env, cls, "startId", "I");
    if (sid)
      env->SetIntField(data, sid, start_id);
    jfieldID flags = find_field(env, cls, "flags", "I");
    if (flags)
      env->SetIntField(data, flags, 0);
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
  env->DeleteLocalRef(cls);
  return data;
}

bool enqueue_service_args(JNIEnv* env, jobject at, jclass at_cls,
                          jobject token, jobject intent, int start_id) {
  jobject data = make_service_args_data(env, token, intent, start_id);
  if (!data)
    return false;
  bool sent = send_activity_thread_message(env, at, at_cls, "SERVICE_ARGS",
                                           0x73, data);
  env->DeleteLocalRef(data);
  return sent;
}

bool enqueue_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                          jobject binder) {
  if (!env || !at || !at_cls || !binder)
    return false;
  // 0027b9e8 / 0027ace4: Handler.obtainMessage(STOP_SERVICE, binder) ->
  // sendToTarget().  The message payload is the created service token, not a
  // ServiceArgsData object.
  return send_activity_thread_message(env, at, at_cls, "STOP_SERVICE", 0x74,
                                      binder);
}

jobject make_create_service_data(JNIEnv* env, jobject token,
                                 jobject service_info, jobject compat,
                                 jobject intent) {
  jclass cls = env->FindClass("android/app/ActivityThread$CreateServiceData");
  if (!cls) {
    env->ExceptionClear();
    return nullptr;
  }
  jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
  jobject data = ctor ? env->NewObject(cls, ctor) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    data = nullptr;
  }
  if (data) {
    set_object_field_compat(env, cls, data,
                            "android/app/ActivityThread$CreateServiceData",
                            "token", "Landroid/os/IBinder;", token);
    set_object_field_compat(env, cls, data,
                            "android/app/ActivityThread$CreateServiceData",
                            "info", "Landroid/content/pm/ServiceInfo;",
                            service_info);
    if (compat)
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$CreateServiceData",
                              "compatInfo",
                              "Landroid/content/res/CompatibilityInfo;",
                              compat);
    if (intent)
      set_object_field_compat(env, cls, data,
                              "android/app/ActivityThread$CreateServiceData",
                              "intent", "Landroid/content/Intent;", intent);
  }
  env->DeleteLocalRef(cls);
  return data;
}

// 0027afe4 / 00293f80: scheduleCreateService through ApplicationThread when
// available; otherwise post a CREATE_SERVICE message through ActivityThread$H.
bool schedule_create_service(JNIEnv* env, jobject at, jclass at_cls,
                             jobject token, jobject service_info,
                             jobject compat, jobject intent) {
  if (!env || !at || !at_cls || !token || !service_info)
    return false;
  jmethodID get_thread = env->GetMethodID(
      at_cls, "getApplicationThread",
      "()Landroid/app/ActivityThread$ApplicationThread;");
  if (env->ExceptionCheck() || !get_thread) {
    env->ExceptionClear();
    get_thread = env->GetMethodID(at_cls, "getApplicationThread",
                                  "()Landroid/app/IApplicationThread;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      get_thread = nullptr;
    }
  }
  if (!get_thread) {
    char get_thread_desc[256] = {};
    get_thread = framework_get_dynamic_method(
        env, "android/app/ActivityThread", "getApplicationThread", nullptr,
        get_thread_desc, sizeof(get_thread_desc));
  }
  jobject app_thread = get_thread ? env->CallObjectMethod(at, get_thread)
                                  : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    app_thread = nullptr;
  }
  bool scheduled = false;
  if (app_thread) {
    jclass thread_cls = env->GetObjectClass(app_thread);
    jmethodID mid = thread_cls
                        ? env->GetMethodID(
                              thread_cls, "scheduleCreateService",
                              "(Landroid/os/IBinder;Landroid/content/pm/"
                              "ServiceInfo;Landroid/content/res/"
                              "CompatibilityInfo;I)V")
                        : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      mid = nullptr;
    }
    if (mid) {
      env->CallVoidMethod(app_thread, mid, token, service_info,
                          compat ? compat : nullptr, jint(0));
      if (env->ExceptionCheck())
        env->ExceptionClear();
      else
        scheduled = true;
    } else if (thread_cls) {
      mid = env->GetMethodID(
          thread_cls, "scheduleCreateService",
          "(Landroid/os/IBinder;Landroid/content/pm/ServiceInfo;"
          "Landroid/content/res/CompatibilityInfo;)V");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        mid = nullptr;
      }
      if (mid) {
        env->CallVoidMethod(app_thread, mid, token, service_info,
                            compat ? compat : nullptr);
        if (env->ExceptionCheck())
          env->ExceptionClear();
        else
          scheduled = true;
      }
    }
    if (!scheduled) {
      bool dynamic_static = false;
      char dynamic_desc[256] = {};
      jmethodID dynamic_mid = framework_get_dynamic_method(
          env, "android/app/ActivityThread$ApplicationThread",
          "scheduleCreateService", &dynamic_static, dynamic_desc,
          sizeof(dynamic_desc));
      const char* close = strchr(dynamic_desc, ')');
      if (dynamic_mid && !dynamic_static && close && close[1] == 'V') {
        env->CallVoidMethod(app_thread, dynamic_mid, token, service_info,
                            compat ? compat : nullptr, jint(0));
        if (env->ExceptionCheck())
          env->ExceptionClear();
        else
          scheduled = true;
      }
    }
    if (thread_cls)
      env->DeleteLocalRef(thread_cls);
    env->DeleteLocalRef(app_thread);
  }
  if (!scheduled) {
    jobject data =
        make_create_service_data(env, token, service_info, compat, intent);
    if (data) {
      scheduled = send_activity_thread_message(env, at, at_cls, "CREATE_SERVICE",
                                               0x72, data);
      env->DeleteLocalRef(data);
    }
  }
  return scheduled;
}

}  // namespace desk::service
