#include "context.h"
#include "engine_internal.h"
#include "jni_support.h"
#include "target_context_dex.h"

namespace desk::host {

// Load a class from the embedded host-support dex with an
// InMemoryDexClassLoader parented to the host ClassLoader.
jclass helper_load_class(JNIEnv* env, jobject host, const char* dotted_name) {
  if (!env || !dotted_name)
    return nullptr;
  static jobject g_helper_loader = nullptr;
  jclass class_loader_cls = env->FindClass("java/lang/ClassLoader");
  if (!class_loader_cls)
    return nullptr;
  if (!g_helper_loader) {
    if (!host) {
      env->DeleteLocalRef(class_loader_cls);
      return nullptr;
    }
    jclass bb_cls = env->FindClass("java/nio/ByteBuffer");
    jclass ctx_cls = env->FindClass("android/content/Context");
    jclass loader_cls = env->FindClass("dalvik/system/InMemoryDexClassLoader");
    if (!bb_cls || !ctx_cls || !loader_cls) {
      clear_exception(env, "helper dex classes");
      if (bb_cls) env->DeleteLocalRef(bb_cls);
      if (ctx_cls) env->DeleteLocalRef(ctx_cls);
      if (loader_cls) env->DeleteLocalRef(loader_cls);
      env->DeleteLocalRef(class_loader_cls);
      return nullptr;
    }
    jobject buffer = env->NewDirectByteBuffer(
        const_cast<unsigned char*>(kHelperDex),
        static_cast<jlong>(kHelperDexSize));
    jobject parent = call_obj(env, host, ctx_cls, "getClassLoader",
                              "()Ljava/lang/ClassLoader;");
    jmethodID ctor = env->GetMethodID(
        loader_cls, "<init>",
        "(Ljava/nio/ByteBuffer;Ljava/lang/ClassLoader;)V");
    jobject loader = nullptr;
    if (ctor)
      loader = env->NewObject(loader_cls, ctor, buffer, parent);
    if (env->ExceptionCheck()) {
      clear_exception(env, "InMemoryDexClassLoader");
      loader = nullptr;
    }
    if (loader) {
      g_helper_loader = env->NewGlobalRef(loader);
      env->DeleteLocalRef(loader);
    }
    if (parent)
      env->DeleteLocalRef(parent);
    if (buffer)
      env->DeleteLocalRef(buffer);
    env->DeleteLocalRef(loader_cls);
    env->DeleteLocalRef(ctx_cls);
    env->DeleteLocalRef(bb_cls);
    if (!g_helper_loader) {
      env->DeleteLocalRef(class_loader_cls);
      return nullptr;
    }
  }
  jclass result = nullptr;
  jmethodID load_class = env->GetMethodID(
      class_loader_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
  if (load_class) {
    jstring name = static_cast<jstring>(new_jstring(env, dotted_name));
    result = static_cast<jclass>(
        env->CallObjectMethod(g_helper_loader, load_class, name));
    if (env->ExceptionCheck()) {
      clear_exception(env, dotted_name);
      result = nullptr;
    }
    env->DeleteLocalRef(name);
  } else {
    clear_exception(env, "ClassLoader.loadClass lookup");
  }
  env->DeleteLocalRef(class_loader_cls);
  return result;
}

jobject create_target_context(JNIEnv* env, jobject host, jobject resources,
                              jobject target_loader, jobject app_info,
                              const char* pkg) {
  // XRDroid host context: same TargetContext overrides plus the private
  // storage roots resolved by XrGuestLayout (the native path table maps the
  // same roots).  Fall back to the original helper class if unavailable.
  jclass cls = helper_load_class(env, host, "com.xrdroid.venture.XrStubContext");
  if (!cls) {
    clear_exception(env, "XrStubContext");
    cls = helper_load_class(env, host, "com.sanbuff.stub.TargetContext");
  }
  if (!cls)
    return nullptr;
  jmethodID ctor = env->GetMethodID(cls, "<init>", "(Landroid/content/Context;)V");
  jobject ctx = nullptr;
  if (ctor) {
    ctx = env->NewObject(cls, ctor, host);
    if (env->ExceptionCheck()) {
      clear_exception(env, "TargetContext.<init>");
      ctx = nullptr;
    }
  } else {
    clear_exception(env, "TargetContext.<init> lookup");
  }
  if (ctx) {
    set_obj_field(env, ctx, cls, "mRes",
                  "Landroid/content/res/Resources;", resources);
    set_obj_field(env, ctx, cls, "mLoader", "Ljava/lang/ClassLoader;",
                  target_loader);
    set_obj_field(env, ctx, cls, "mAppInfo",
                  "Landroid/content/pm/ApplicationInfo;", app_info);
    jstring jpkg = static_cast<jstring>(new_jstring(env, pkg));
    set_obj_field(env, ctx, cls, "mPkg", "Ljava/lang/String;", jpkg);
    env->DeleteLocalRef(jpkg);
  }
  env->DeleteLocalRef(cls);
  return ctx;
}

void install_host_support(JNIEnv* env, jobject host) {
  static bool installed = false;
  if (installed || !env || !host)
    return;
  installed = true;
  jclass cls = helper_load_class(env, host, "com.sanbuff.stub.HostSupport");
  if (!cls)
    return;
  jmethodID filter = env->GetStaticMethodID(cls, "installUncaughtFilter", "()V");
  if (filter) {
    env->CallStaticVoidMethod(cls, filter);
    if (env->ExceptionCheck())
      clear_exception(env, "installUncaughtFilter");
  } else {
    clear_exception(env, "installUncaughtFilter lookup");
  }
  jmethodID proxy = env->GetStaticMethodID(
      cls, "installContentServiceProxy", "(Landroid/app/Activity;)V");
  if (proxy) {
    env->CallStaticVoidMethod(cls, proxy, host);
    if (env->ExceptionCheck())
      clear_exception(env, "installContentServiceProxy");
  } else {
    clear_exception(env, "installContentServiceProxy lookup");
  }
  env->DeleteLocalRef(cls);
}

void install_window_callback(JNIEnv* env, jobject host, jobject target) {
  if (!env || !host || !target)
    return;
  jclass cls = helper_load_class(env, host, "com.sanbuff.stub.HostSupport");
  if (!cls)
    return;
  jmethodID mid = env->GetStaticMethodID(
      cls, "installWindowCallback",
      "(Landroid/app/Activity;Landroid/app/Activity;)V");
  if (mid) {
    env->CallStaticVoidMethod(cls, mid, host, target);
    if (env->ExceptionCheck())
      clear_exception(env, "installWindowCallback");
  } else {
    clear_exception(env, "installWindowCallback lookup");
  }
  env->DeleteLocalRef(cls);
}
jobject make_application_info(JNIEnv* env, jobject host, jobject archive_app,
                              const char* pkg, const char* apk,
                              const char* native_dir, const char* app_class) {
  jclass ai_cls = env->FindClass("android/content/pm/ApplicationInfo");
  if (!ai_cls)
    return nullptr;
  jobject info = archive_app ? env->NewLocalRef(archive_app) : nullptr;
  if (!info) {
    jmethodID ctor = env->GetMethodID(ai_cls, "<init>", "()V");
    if (ctor) {
      info = env->NewObject(ai_cls, ctor);
      if (env->ExceptionCheck()) {
        clear_exception(env, "ApplicationInfo.<init>");
        info = nullptr;
      }
    }
  }
  if (info) {
    set_string_field(env, info, ai_cls, "packageName", pkg);
    set_string_field(env, info, ai_cls, "sourceDir", apk);
    set_string_field(env, info, ai_cls, "publicSourceDir", apk);
    char data_dir[512] = {};
    char device_dir[512] = {};
    jobject host_app = jni_call_object(env, host, "getApplication",
                                       "()Landroid/app/Application;");
    if (host_app && env->ExceptionCheck()) {
      clear_exception(env, "getApplication");
      host_app = nullptr;
    }
    if (!host_app)
      host_app = call_obj(env, host, env->FindClass("android/content/Context"),
                          "getApplicationContext",
                          "()Landroid/content/Context;");
    jobject owner = host_app ? host_app : host;
    jobject app_info = jni_call_object(
        env, owner, "getApplicationInfo",
        "()Landroid/content/pm/ApplicationInfo;");
    if (app_info) {
      jclass ha_cls = env->GetObjectClass(app_info);
      if (ha_cls) {
        read_string_field(env, app_info, ha_cls, "dataDir", data_dir,
                          sizeof(data_dir));
        read_string_field(env, app_info, ha_cls, "deviceProtectedDataDir",
                          device_dir, sizeof(device_dir));
      }
      if (ha_cls)
        env->DeleteLocalRef(ha_cls);
      env->DeleteLocalRef(app_info);
    }
    if (host_app)
      env->DeleteLocalRef(host_app);
    if (data_dir[0]) {
      // Guest data lives under <hostData>/app_xrdroid/<pkg> (the same roots
      // XrGuestLayout/XrStubContext expose and the seccomp path table maps).
      char guest_data[900] = {};
      char guest_device[900] = {};
      if (pkg && pkg[0])
        snprintf(guest_data, sizeof(guest_data), "%s/app_xrdroid/%s",
                 data_dir, pkg);
      else
        snprintf(guest_data, sizeof(guest_data), "%s", data_dir);
      const char* device_base = device_dir[0] ? device_dir : data_dir;
      if (pkg && pkg[0])
        snprintf(guest_device, sizeof(guest_device), "%s/app_xrdroid/%s",
                 device_base, pkg);
      else
        snprintf(guest_device, sizeof(guest_device), "%s", device_base);
      set_string_field(env, info, ai_cls, "dataDir", guest_data);
      set_string_field(env, info, ai_cls, "deviceProtectedDataDir", guest_device);
      set_string_field(env, info, ai_cls, "credentialProtectedDataDir", guest_data);
    }
    if (native_dir && native_dir[0])
      set_string_field(env, info, ai_cls, "nativeLibraryDir", native_dir);
    if (app_class && app_class[0])
      set_string_field(env, info, ai_cls, "className", app_class);
    set_string_field(env, info, ai_cls, "processName", pkg);
    set_int_field(env, info, ai_cls, "uid", static_cast<jint>(getuid()));
    set_boolean_field(env, info, ai_cls, "enabled", JNI_TRUE);
  }
  env->DeleteLocalRef(ai_cls);
  return info;
}

jobject make_activity_info(JNIEnv* env, jobject archive_ai, const char* pkg,
                           const char* cls, jobject app_info) {
  jclass ai_cls = env->FindClass("android/content/pm/ActivityInfo");
  if (!ai_cls)
    return nullptr;
  jobject info = archive_ai ? env->NewLocalRef(archive_ai) : nullptr;
  if (!info) {
    jmethodID ctor = env->GetMethodID(ai_cls, "<init>", "()V");
    if (ctor) {
      info = env->NewObject(ai_cls, ctor);
      if (env->ExceptionCheck()) {
        clear_exception(env, "ActivityInfo.<init>");
        info = nullptr;
      }
      if (info) {
        set_string_field(env, info, ai_cls, "packageName", pkg);
        set_string_field(env, info, ai_cls, "name", cls);
        set_boolean_field(env, info, ai_cls, "enabled", JNI_TRUE);
        set_boolean_field(env, info, ai_cls, "exported", JNI_TRUE);
      }
    }
  }
  if (info) {
    set_string_field(env, info, ai_cls, "packageName", pkg);
    set_string_field(env, info, ai_cls, "name", cls);
    jobject cur_app = get_obj_field(env, info, ai_cls, "applicationInfo",
                                    "Landroid/content/pm/ApplicationInfo;");
    if (cur_app) {
      env->DeleteLocalRef(cur_app);
    } else if (app_info) {
      set_obj_field(env, info, ai_cls, "applicationInfo",
                    "Landroid/content/pm/ApplicationInfo;", app_info);
    }
  }
  env->DeleteLocalRef(ai_cls);
  return info;
}
bool install_target_providers(JNIEnv* env, jobject context, jobjectArray providers) {
  if (!context || !providers)
    return false;
  jclass cls = env->GetObjectClass(context);
  jmethodID install = cls ? env->GetMethodID(
      cls, "installProviders", "([Landroid/content/pm/ProviderInfo;)V") : nullptr;
  if (install)
    env->CallVoidMethod(context, install, providers);
  const bool success = install && !env->ExceptionCheck();
  if (!success) {
    if (env->ExceptionCheck()) env->ExceptionDescribe();
    clear_exception(env, "XrStubContext.installProviders");
  }
  if (cls)
    env->DeleteLocalRef(cls);
  return success;
}

}  // namespace desk::host
