#include "context.h"
#include "engine_internal.h"
#include "framework_bridge.h"
#include "jni_support.h"

namespace desk {

using namespace host;

// Deliver a broadcast routed through StubReceiverRcvN/SvcN to the target
// receiver class inside the stub receiver process.  The target LoadedApk is
// built from TARGET_PACKAGE/TARGET_APK so the receiver runs against the
// target package resources, class loader and Application like the original
// Sanbuff receiver process.
bool target_host_dispatch_receiver(JNIEnv* env, jobject host_context,
                                   jstring receiver_name, jobject original_intent,
                                   jobject envelope) {
  if (!env || !host_context || !receiver_name || !envelope)
    return false;
  patch_hidden_api_checks();
  engine_exempt_hidden_api(env);
  char cls[256] = {};
  jni_copy_string(env, receiver_name, cls, sizeof(cls));
  if (!cls[0])
    return false;
  char pkg[256] = {};
  char apk[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  intent_get_string_extra(env, envelope, "TARGET_PACKAGE", pkg, sizeof(pkg));
  intent_get_string_extra(env, envelope, "TARGET_APK", apk, sizeof(apk));
  intent_get_string_extra(env, envelope, "TARGET_NATIVE_DIR", native_dir,
                          sizeof(native_dir));
  intent_get_string_extra(env, envelope, "TARGET_APP_CLASS", app_class,
                          sizeof(app_class));
  if (!pkg[0] || !apk[0]) {
    host_log("receiver: missing target package/apk");
    return false;
  }
  if (cls[0] == '.' && pkg[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", pkg, cls);
    snprintf(cls, sizeof(cls), "%s", expanded);
  }
  if (access(apk, R_OK) != 0) {
    host_log("receiver: apk missing %s", apk);
    return false;
  }
  // Keep the native engine target state in sync with the envelope.
  const bool state_ok = engine_configure_target(
      pkg, apk, native_dir[0] ? native_dir : g_target_lib, app_class,
      g_data_dir, g_host_package, g_host_data_dir, g_target_profile);
  (void)state_ok;

  jclass context_cls = env->FindClass("android/content/Context");
  jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
  jclass pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!context_cls || !pm_cls || !pkg_cls || !at_cls) {
    clear_exception(env, "receiver classes");
    return false;
  }
  jobject pm = call_obj(env, host_context, context_cls, "getPackageManager",
                        "()Landroid/content/pm/PackageManager;");
  jobject archive = nullptr;
  jobject archive_app = nullptr;
  jobjectArray providers = nullptr;
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      // GET_ACTIVITIES|GET_PROVIDERS|GET_RECEIVERS|GET_SERVICES|GET_META_DATA
      archive = env->CallObjectMethod(pm, get_archive, jpath, jint(0x137 | 0x008 | 0x400));
      if (env->ExceptionCheck()) {
        clear_exception(env, "getPackageArchiveInfo");
        archive = nullptr;
      }
      if (jpath)
        env->DeleteLocalRef(jpath);
    } else {
      clear_exception(env, "getPackageArchiveInfo lookup");
    }
  }
  if (archive) {
    archive_app = get_obj_field(env, archive, pkg_cls, "applicationInfo",
                                "Landroid/content/pm/ApplicationInfo;");
    providers = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "providers",
                      "[Landroid/content/pm/ProviderInfo;"));
  }
  if (!app_class[0] && archive_app) {
    jclass acls = env->GetObjectClass(archive_app);
    if (acls) {
      read_string_field(env, archive_app, acls, "className", app_class,
                        sizeof(app_class));
      env->DeleteLocalRef(acls);
    }
  }
  if (!app_class[0])
    snprintf(app_class, sizeof(app_class), "%s",
             g_app_class[0] ? g_app_class : "android.app.Application");

  jobject app_info = make_application_info(env, host_context, archive_app,
                                           pkg, apk, native_dir, app_class);
  if (!app_info) {
    host_log("receiver: ApplicationInfo failed");
    return false;
  }
  jmethodID current = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current) {
    clear_exception(env, "currentActivityThread lookup");
    return false;
  }
  jobject at = env->CallStaticObjectMethod(at_cls, current);
  if (env->ExceptionCheck()) {
    clear_exception(env, "currentActivityThread");
    return false;
  }
  jobject compat = nullptr;
  {
    jclass compat_cls =
        env->FindClass("android/content/res/CompatibilityInfo");
    if (compat_cls) {
      jfieldID def = env->GetStaticFieldID(
          compat_cls, "DEFAULT_COMPATIBILITY_INFO",
          "Landroid/content/res/CompatibilityInfo;");
      if (def) {
        compat = env->GetStaticObjectField(compat_cls, def);
        if (env->ExceptionCheck()) {
          clear_exception(env, "DEFAULT_COMPATIBILITY_INFO");
          compat = nullptr;
        }
      }
      env->DeleteLocalRef(compat_cls);
    }
  }
  jobject loaded_apk = nullptr;
  jmethodID get_pkg = env->GetMethodID(
      at_cls, "getPackageInfoNoCheck",
      "(Landroid/content/pm/ApplicationInfo;Landroid/content/res/CompatibilityInfo;)Landroid/app/LoadedApk;");
  if (get_pkg && at)
    loaded_apk = env->CallObjectMethod(at, get_pkg, app_info, compat);
  if (env->ExceptionCheck()) {
    clear_exception(env, "getPackageInfoNoCheck");
    loaded_apk = nullptr;
  }
  if (!loaded_apk) {
    host_log("receiver: getPackageInfoNoCheck failed");
    return false;
  }
  jclass loaded_cls = env->GetObjectClass(loaded_apk);
  jobject loader = call_obj(env, loaded_apk, loaded_cls, "getClassLoader",
                            "()Ljava/lang/ClassLoader;");
  jobject resources = call_obj(env, loaded_apk, loaded_cls, "getResources",
                               "()Landroid/content/res/Resources;");
  if (!loader || !resources) {
    host_log("receiver: loader/resources missing");
    return false;
  }
  jobject target_ctx = create_target_context(env, host_context, resources,
                                             loader, app_info, pkg);
  if (!target_ctx) {
    host_log("receiver: TargetContext failed");
    return false;
  }
  // Reuse the target Application created by a previous delivery in this
  // process, otherwise create it exactly like the activity host.
  jobject target_app = get_obj_field(env, loaded_apk, loaded_cls, "mApplication",
                                     "Landroid/app/Application;");
  if (!target_app) {
    jobject app_clazz = class_for_name(env, app_class, loader);
    if (app_clazz)
      target_app = new_instance(env, app_clazz);
    if (target_app) {
      jclass cw_cls = env->FindClass("android/content/ContextWrapper");
      if (cw_cls) {
        jvalue a[1];
        a[0].l = target_ctx;
        call_void(env, target_app, cw_cls, "attachBaseContext",
                  "(Landroid/content/Context;)V", a);
        env->DeleteLocalRef(cw_cls);
      }
      set_obj_field(env, loaded_apk, loaded_cls, "mApplication",
                    "Landroid/app/Application;", target_app);
      jclass tc_cls = env->GetObjectClass(target_ctx);
      if (tc_cls) {
        set_obj_field(env, target_ctx, tc_cls, "mApp",
                      "Landroid/app/Application;", target_app);
        env->DeleteLocalRef(tc_cls);
      }
      if (providers && !install_target_providers(env, target_ctx, providers)) {
        return false;
      }
      jclass app_base = env->FindClass("android/app/Application");
      if (app_base) {
        call_void(env, target_app, app_base, "onCreate", "()V");
        env->DeleteLocalRef(app_base);
      }
    }
  }
  if (!target_app) {
    host_log("receiver: target Application failed for %s", app_class);
    return false;
  }
  {
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (tc_cls) {
      set_obj_field(env, target_ctx, tc_cls, "mApp",
                    "Landroid/app/Application;", target_app);
      env->DeleteLocalRef(tc_cls);
    }
  }
  if (original_intent) {
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (intent_cls) {
      jmethodID set_loader = env->GetMethodID(
          intent_cls, "setExtrasClassLoader", "(Ljava/lang/ClassLoader;)V");
      if (set_loader) {
        env->CallVoidMethod(original_intent, set_loader, loader);
        if (env->ExceptionCheck())
          clear_exception(env, "Intent.setExtrasClassLoader");
      }
      env->DeleteLocalRef(intent_cls);
    }
  }
  jobject receiver_clazz = class_for_name(env, cls, loader);
  if (!receiver_clazz) {
    host_log("receiver: class not found %s", cls);
    return false;
  }
  jobject receiver = new_instance(env, receiver_clazz);
  if (!receiver) {
    host_log("receiver: instantiate failed %s", cls);
    return false;
  }
  jclass br_cls = env->FindClass("android/content/BroadcastReceiver");
  jmethodID on_receive =
      br_cls ? env->GetMethodID(br_cls, "onReceive",
                                "(Landroid/content/Context;Landroid/content/Intent;)V")
             : nullptr;
  bool ok = false;
  if (on_receive && target_ctx && original_intent) {
    env->CallVoidMethod(receiver, on_receive, target_ctx, original_intent);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onReceive");
    } else {
      ok = true;
    }
  } else {
    clear_exception(env, "onReceive lookup");
  }
  host_log("receiver: %s delivered=%d", cls, ok ? 1 : 0);
  return ok;
}

}  // namespace desk
