#include "attach.h"
#include "context.h"
#include "engine_internal.h"
#include "jni_support.h"
#include "launch.h"
#include "session.h"

namespace desk::host {

struct ProcessIdentityBackup {
  jobject bound = nullptr;
  jobject old_bound_process = nullptr;
  jclass at_cls = nullptr;
  jclass bound_cls = nullptr;
  bool patched_bound = false;
  bool patched_thread = false;
};

void apply_process_identity(JNIEnv* env, jclass at_cls, jobject at,
                            const char* pkg, ProcessIdentityBackup* backup) {
  if (!env || !at_cls || !at || !pkg || !backup)
    return;
  backup->at_cls = static_cast<jclass>(env->NewLocalRef(at_cls));
  jfieldID bound_fid = framework_get_field(
      env, "android/app/ActivityThread", "mBoundApplication",
      "Landroid/app/ActivityThread$AppBindData;", false);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  jobject bound = bound_fid ? env->GetObjectField(at, bound_fid)
                            : get_obj_field(env, at, at_cls,
                                            "mBoundApplication",
                                            "Landroid/app/ActivityThread$AppBindData;");
  if (bound) {
    backup->bound = bound;
    jclass bound_cls = env->GetObjectClass(bound);
    backup->bound_cls = bound_cls;
    jfieldID proc_fid = framework_get_field(
        env, "android/app/ActivityThread$AppBindData", "processName",
        "Ljava/lang/String;", false);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (!proc_fid && bound_cls) {
      proc_fid = env->GetFieldID(bound_cls, "processName", "Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        proc_fid = nullptr;
      }
    }
    if (proc_fid) {
      backup->old_bound_process =
          env->GetObjectField(bound, proc_fid);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        backup->old_bound_process = nullptr;
      }
      jstring jpkg = static_cast<jstring>(new_jstring(env, pkg));
      if (jpkg) {
        env->SetObjectField(bound, proc_fid, jpkg);
        env->DeleteLocalRef(jpkg);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else {
          backup->patched_bound = true;
        }
      }
    }
  }
}

void restore_process_identity(JNIEnv* env, jobject at,
                              ProcessIdentityBackup* backup) {
  if (!env || !backup)
    return;
  if (backup->patched_bound && backup->bound && backup->bound_cls) {
    jfieldID proc_fid = framework_get_field(
        env, "android/app/ActivityThread$AppBindData", "processName",
        "Ljava/lang/String;", false);
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (!proc_fid && backup->bound_cls) {
      proc_fid = env->GetFieldID(backup->bound_cls, "processName",
                                 "Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        proc_fid = nullptr;
      }
    }
    if (proc_fid) {
      env->SetObjectField(backup->bound, proc_fid,
                          backup->old_bound_process);
      if (env->ExceptionCheck())
        env->ExceptionClear();
    }
  }
  if (backup->old_bound_process)
    env->DeleteLocalRef(backup->old_bound_process);
  if (backup->bound)
    env->DeleteLocalRef(backup->bound);
  if (backup->bound_cls)
    env->DeleteLocalRef(backup->bound_cls);
  if (backup->at_cls)
    env->DeleteLocalRef(backup->at_cls);
  *backup = ProcessIdentityBackup{};
}

bool launch_target(JNIEnv* env, jobject host, jobject stub_intent,
                   jclass activity_cls, HostState* state) {
  if (!state)
    return false;
  bool ok = false;
  bool created_ok = false;
  char launch_pkg[256] = {};
  char launch_cls[256] = {};
  char launch_impl[256] = {};
  char apk[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  jclass context_cls = nullptr;
  jclass pm_cls = nullptr;
  jobject pm = nullptr;
  jobject archive = nullptr;
  jclass pkg_cls = nullptr;
  jclass ai_cls = nullptr;
  jobject archive_app = nullptr;
  jobjectArray activities = nullptr;
  jobjectArray providers = nullptr;
  jobject matched_ai = nullptr;
  jobject app_info = nullptr;
  jobject target_ai = nullptr;
  jclass at_cls = nullptr;
  jobject at = nullptr;
  jobject compat = nullptr;
  jobject loaded_apk = nullptr;
  jobject target_resources = nullptr;
  jobject target_ctx = nullptr;
  jobject loader = nullptr;
  jobject target_app = nullptr;
  jobject target_activity = nullptr;
  jobject instr = nullptr;
  jobject token = nullptr;
  jobject target_intent = nullptr;
  jobject label = nullptr;
  jobject decor = nullptr;
  jint ident = 0;
  ProcessIdentityBackup backup;

  intent_get_string_extra(env, stub_intent, "TARGET_PACKAGE", launch_pkg,
                          sizeof(launch_pkg));
  intent_get_string_extra(env, stub_intent, "TARGET_CLASS", launch_cls,
                          sizeof(launch_cls));
  intent_get_string_extra(env, stub_intent, "TARGET_APK", apk, sizeof(apk));
  intent_get_string_extra(env, stub_intent, "TARGET_NATIVE_DIR", native_dir,
                          sizeof(native_dir));
  intent_get_string_extra(env, stub_intent, "TARGET_APP_CLASS", app_class,
                          sizeof(app_class));
  if (!launch_pkg[0]) {
    host_log("launch: missing TARGET_PACKAGE");
    goto done;
  }
  if (launch_cls[0] == '.') {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_cls);
    snprintf(launch_cls, sizeof(launch_cls), "%s", expanded);
  }
  if (!apk[0]) {
    jobject files = call_obj(env, host, activity_cls, "getFilesDir",
                             "()Ljava/io/File;");
    char files_dir[700] = {};
    if (files) {
      jclass fcls = env->FindClass("java/io/File");
      if (fcls) {
        jobject path = call_obj(env, files, fcls, "getAbsolutePath",
                                "()Ljava/lang/String;");
        if (path) {
          jni_copy_string(env, static_cast<jstring>(path), files_dir,
                          sizeof(files_dir));
          env->DeleteLocalRef(path);
        }
        env->DeleteLocalRef(fcls);
      }
      env->DeleteLocalRef(files);
    }
    snprintf(apk, sizeof(apk), "%s/target_apk/%s/base.apk", files_dir,
             launch_pkg);
  }
  if (access(apk, R_OK) != 0) {
    host_log("launch: apk missing %s", apk);
    goto done;
  }

  context_cls = env->FindClass("android/content/Context");
  pm_cls = env->FindClass("android/content/pm/PackageManager");
  pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  ai_cls = env->FindClass("android/content/pm/ActivityInfo");
  if (!context_cls || !pm_cls || !pkg_cls || !ai_cls) {
    clear_exception(env, "launch classes");
    goto done;
  }
  pm = call_obj(env, host, context_cls, "getPackageManager",
                "()Landroid/content/pm/PackageManager;");
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      archive = env->CallObjectMethod(pm, get_archive, jpath,
                                      /*GET_ACTIVITIES|GET_PROVIDERS|GET_META_DATA*/ 137);
      if (env->ExceptionCheck()) {
        clear_exception(env, "getPackageArchiveInfo");
        archive = nullptr;
      }
      env->DeleteLocalRef(jpath);
    } else {
      clear_exception(env, "getPackageArchiveInfo lookup");
    }
  }
  if (archive) {
    archive_app = get_obj_field(env, archive, pkg_cls, "applicationInfo",
                                "Landroid/content/pm/ApplicationInfo;");
    activities = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "activities",
                      "[Landroid/content/pm/ActivityInfo;"));
    providers = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "providers",
                      "[Landroid/content/pm/ProviderInfo;"));
  }
  if (activities) {
    jsize n = env->GetArrayLength(activities);
    for (jsize i = 0; i < n; i++) {
      jobject item = env->GetObjectArrayElement(activities, i);
      if (!item)
        continue;
      jclass acls = env->GetObjectClass(item);
      char name[256] = {};
      if (acls)
        read_string_field(env, item, acls, "name", name, sizeof(name));
      if (acls)
        env->DeleteLocalRef(acls);
      if (!launch_cls[0]) {
        snprintf(launch_cls, sizeof(launch_cls), "%s", name);
        matched_ai = item;
        break;
      }
      if (name[0] && strcmp(name, launch_cls) == 0) {
        matched_ai = item;
        break;
      }
      env->DeleteLocalRef(item);
    }
  }
  if (!launch_cls[0]) {
    host_log("launch: no target activity class");
    goto done;
  }
  if (launch_cls[0] == '.') {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_cls);
    snprintf(launch_cls, sizeof(launch_cls), "%s", expanded);
  }
  // Activity aliases: the manifest entry (Intent component / ActivityInfo
  // name) may be an <activity-alias>; Android instantiates the resolved
  // targetActivity class while keeping the alias as the component name.
  if (matched_ai) {
    jclass matched_cls = env->GetObjectClass(matched_ai);
    if (matched_cls) {
      read_string_field(env, matched_ai, matched_cls, "targetActivity",
                        launch_impl, sizeof(launch_impl));
      env->DeleteLocalRef(matched_cls);
    }
  }
  if (launch_impl[0] == '.' && launch_pkg[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", launch_pkg, launch_impl);
    snprintf(launch_impl, sizeof(launch_impl), "%s", expanded);
  }
  if (!launch_impl[0])
    snprintf(launch_impl, sizeof(launch_impl), "%s", launch_cls);
  if (strcmp(launch_impl, launch_cls) != 0)
    host_log("launch: alias %s -> %s", launch_cls, launch_impl);
  if (!app_class[0] && archive_app) {
    jclass acls = env->GetObjectClass(archive_app);
    if (acls)
      read_string_field(env, archive_app, acls, "className", app_class,
                        sizeof(app_class));
    if (acls)
      env->DeleteLocalRef(acls);
  }
  if (!app_class[0])
    snprintf(app_class, sizeof(app_class), "%s",
             g_app_class[0] ? g_app_class : "android.app.Application");

  app_info = make_application_info(env, host, archive_app, launch_pkg, apk,
                                   native_dir, app_class);
  target_ai =
      make_activity_info(env, matched_ai, launch_pkg, launch_cls, app_info);
  if (!app_info || !target_ai) {
    host_log("launch: info objects failed");
    goto done;
  }

  at_cls = env->FindClass("android/app/ActivityThread");
  if (!at_cls) {
    clear_exception(env, "ActivityThread class");
    goto done;
  }
  {
    jmethodID current = framework_get_method(
        env, "android/app/ActivityThread", "currentActivityThread",
        "()Landroid/app/ActivityThread;", true);
    if (!current) {
      clear_exception(env, "currentActivityThread lookup");
      goto done;
    }
    at = env->CallStaticObjectMethod(at_cls, current);
    if (env->ExceptionCheck()) {
      clear_exception(env, "currentActivityThread");
      at = nullptr;
    }
  }
  if (!at) {
    host_log("launch: no ActivityThread");
    goto done;
  }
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
      } else {
        clear_exception(env, "DEFAULT_COMPATIBILITY_INFO lookup");
      }
      env->DeleteLocalRef(compat_cls);
    }
  }
  {
    jmethodID get_pkg = env->GetMethodID(
        at_cls, "getPackageInfoNoCheck",
        "(Landroid/content/pm/ApplicationInfo;Landroid/content/res/CompatibilityInfo;)Landroid/app/LoadedApk;");
    if (!get_pkg) {
      clear_exception(env, "getPackageInfoNoCheck lookup");
      goto done;
    }
    loaded_apk = env->CallObjectMethod(at, get_pkg, app_info, compat);
    if (env->ExceptionCheck()) {
      clear_exception(env, "getPackageInfoNoCheck");
      loaded_apk = nullptr;
    }
  }
  if (!loaded_apk) {
    host_log("launch: getPackageInfoNoCheck failed");
    goto done;
  }
  {
    jclass loaded_cls = env->GetObjectClass(loaded_apk);
    if (loaded_cls) {
      loader = call_obj(env, loaded_apk, loaded_cls, "getClassLoader",
                        "()Ljava/lang/ClassLoader;");
      env->DeleteLocalRef(loaded_cls);
    }
  }
  if (!loader) {
    host_log("launch: target class loader failed");
    goto done;
  }
  {
    jclass loaded_res_cls = env->GetObjectClass(loaded_apk);
    if (loaded_res_cls) {
      target_resources = call_obj(env, loaded_apk, loaded_res_cls,
                                  "getResources",
                                  "()Landroid/content/res/Resources;");
      env->DeleteLocalRef(loaded_res_cls);
    }
  }
  target_ctx = create_target_context(env, host, target_resources, loader,
                                     app_info, launch_pkg);
  if (target_resources)
    env->DeleteLocalRef(target_resources);
  if (!target_ctx) {
    host_log("launch: TargetContext creation failed");
    goto done;
  }
  install_host_support(env, host);
  apply_process_identity(env, at_cls, at, launch_pkg, &backup);
  {
    jobject app_clazz = class_for_name(env, app_class, loader);
    if (app_clazz) {
      target_app = new_instance(env, app_clazz);
      env->DeleteLocalRef(app_clazz);
    }
    if (target_app) {
      jclass cw_cls = env->FindClass("android/content/ContextWrapper");
      if (cw_cls) {
        jvalue a[1];
        a[0].l = target_ctx;
        call_void(env, target_app, cw_cls, "attachBaseContext",
                  "(Landroid/content/Context;)V", a);
        env->DeleteLocalRef(cw_cls);
      }
      {
        jclass lapk_cls = env->GetObjectClass(loaded_apk);
        if (lapk_cls) {
          set_obj_field(env, loaded_apk, lapk_cls, "mApplication",
                        "Landroid/app/Application;", target_app);
          env->DeleteLocalRef(lapk_cls);
        }
        jclass tc_cls = env->GetObjectClass(target_ctx);
        if (tc_cls) {
          set_obj_field(env, target_ctx, tc_cls, "mApp",
                        "Landroid/app/Application;", target_app);
          env->DeleteLocalRef(tc_cls);
        }
      }
      if (providers && !install_target_providers(env, target_ctx, providers)) {
        restore_process_identity(env, at, &backup);
        goto done;
      }
      jclass app_base = env->FindClass("android/app/Application");
      if (app_base) {
        call_void(env, target_app, app_base, "onCreate", "()V");
        env->DeleteLocalRef(app_base);
      }
      // The registered process Application stays owned by ActivityThread.
      // The target belongs to its LoadedApk, Context and attached components.
    } else {
      host_log("launch: Application init failed for %s", app_class);
    }
  }
  restore_process_identity(env, at, &backup);
  if (!target_app) {
    // Fall back to the host Application so the Activity can still be hosted.
    target_app = call_obj(env, host, activity_cls, "getApplication",
                          "()Landroid/app/Application;");
    if (!target_app)
      goto done;
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (tc_cls) {
      set_obj_field(env, target_ctx, tc_cls, "mApp",
                    "Landroid/app/Application;", target_app);
      env->DeleteLocalRef(tc_cls);
    }
  }

  {
    jobject act_clazz = class_for_name(env, launch_impl, loader);
    if (act_clazz) {
      target_activity = new_instance(env, act_clazz);
      env->DeleteLocalRef(act_clazz);
    }
  }
  if (!target_activity) {
    host_log("launch: target Activity instantiate failed %s", launch_impl);
    goto done;
  }
  instr = get_obj_field(env, host, activity_cls, "mInstrumentation",
                        "Landroid/app/Instrumentation;");
  if (!instr) {
    jclass icls = env->FindClass("android/app/Instrumentation");
    if (icls) {
      jmethodID ctor = env->GetMethodID(icls, "<init>", "()V");
      if (ctor) {
        instr = env->NewObject(icls, ctor);
        if (env->ExceptionCheck()) {
          clear_exception(env, "new Instrumentation");
          instr = nullptr;
        }
      }
      env->DeleteLocalRef(icls);
    }
  }
  if (!instr)
    goto done;
  {
    jint slot = stub_activity_index_from_instance(env, host);
    jobject facade = create_host_instrumentation(env, host, instr, slot);
    if (facade) {
      env->DeleteLocalRef(instr);
      instr = facade;
    }
  }
  token = get_obj_field(env, host, activity_cls, "mToken",
                        "Landroid/os/IBinder;");
  {
    jfieldID ident_fid =
        env->GetFieldID(activity_cls, "mIdent", "I");
    if (ident_fid) {
      ident = env->GetIntField(host, ident_fid);
      if (env->ExceptionCheck())
        clear_exception(env, "mIdent");
    } else {
      clear_exception(env, "mIdent lookup");
    }
  }
  // Build the target launch Intent.
  {
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (intent_cls) {
      jmethodID copy_ctor = env->GetMethodID(
          intent_cls, "<init>", "(Landroid/content/Intent;)V");
      if (copy_ctor) {
        target_intent = env->NewObject(intent_cls, copy_ctor, stub_intent);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Intent copy");
          target_intent = nullptr;
        }
      }
      if (!target_intent) {
        jmethodID ctor = env->GetMethodID(intent_cls, "<init>", "()V");
        if (ctor)
          target_intent = env->NewObject(intent_cls, ctor);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Intent ctor");
          target_intent = nullptr;
        }
      }
      if (target_intent) {
        jmethodID remove_extra =
            env->GetMethodID(intent_cls, "removeExtra",
                             "(Ljava/lang/String;)V");
        static const char* kExtras[] = {
            "TARGET_PACKAGE", "TARGET_APK",       "TARGET_CLASS",
            "TARGET_LABEL",   "TARGET_APP_CLASS", "TARGET_NATIVE_DIR",
            "TARGET_PROFILE", "TARGET_PANEL", "TARGET_DISPLAY",   "TARGET_FLOAT_MODE"};
        if (remove_extra) {
          for (const char* key : kExtras) {
            jstring jk = static_cast<jstring>(new_jstring(env, key));
            env->CallVoidMethod(target_intent, remove_extra, jk);
            if (env->ExceptionCheck())
              env->ExceptionClear();
            env->DeleteLocalRef(jk);
          }
        }
        jmethodID set_class = env->GetMethodID(
            intent_cls, "setClassName",
            "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;");
        if (set_class) {
          jstring jp = static_cast<jstring>(new_jstring(env, launch_pkg));
          jstring jc = static_cast<jstring>(new_jstring(env, launch_cls));
          env->CallObjectMethod(target_intent, set_class, jp, jc);
          if (env->ExceptionCheck())
            clear_exception(env, "Intent.setClassName");
          env->DeleteLocalRef(jp);
          env->DeleteLocalRef(jc);
        }
        jmethodID get_action =
            env->GetMethodID(intent_cls, "getAction",
                             "()Ljava/lang/String;");
        jobject action = get_action
                             ? env->CallObjectMethod(target_intent, get_action)
                             : nullptr;
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          action = nullptr;
        }
        if (!action) {
          jmethodID set_action = env->GetMethodID(
              intent_cls, "setAction",
              "(Ljava/lang/String;)Landroid/content/Intent;");
          if (set_action) {
            jstring ja = static_cast<jstring>(
                new_jstring(env, "android.intent.action.MAIN"));
            env->CallObjectMethod(target_intent, set_action, ja);
            if (env->ExceptionCheck())
              env->ExceptionClear();
            env->DeleteLocalRef(ja);
          }
          jmethodID add_cat = env->GetMethodID(
              intent_cls, "addCategory",
              "(Ljava/lang/String;)Landroid/content/Intent;");
          if (add_cat) {
            jstring jcat = static_cast<jstring>(
                new_jstring(env, "android.intent.category.LAUNCHER"));
            env->CallObjectMethod(target_intent, add_cat, jcat);
            if (env->ExceptionCheck())
              env->ExceptionClear();
            env->DeleteLocalRef(jcat);
          }
        }
        if (action)
          env->DeleteLocalRef(action);
      }
      env->DeleteLocalRef(intent_cls);
    }
  }
  // Activity label.
  {
    jclass ai_cls2 = env->FindClass("android/content/pm/ActivityInfo");
    if (ai_cls2) {
      jmethodID load_label = env->GetMethodID(
          ai_cls2, "loadLabel",
          "(Landroid/content/pm/PackageManager;)Ljava/lang/CharSequence;");
      if (load_label && pm) {
        label = env->CallObjectMethod(target_ai, load_label, pm);
        if (env->ExceptionCheck()) {
          clear_exception(env, "ActivityInfo.loadLabel");
          label = nullptr;
        }
      }
      env->DeleteLocalRef(ai_cls2);
    }
    if (!label)
      label = new_jstring(env, launch_pkg);
  }
  if (!invoke_activity_attach(env, target_activity, target_ctx, at, instr,
                              token, ident, target_app, target_intent,
                              target_ai, label)) {
    host_log("launch: Activity.attach failed");
    goto done;
  }
  // Point the target Activity at the target Application resources.
  {
    jobject res = call_obj(env, target_app, env->FindClass("android/app/Application"),
                           "getResources", "()Landroid/content/res/Resources;");
    if (res) {
      jclass cls = env->GetObjectClass(target_activity);
      while (cls) {
        jclass obj_cls = env->FindClass("java/lang/Object");
        bool is_obj = obj_cls && env->IsSameObject(cls, obj_cls);
        if (obj_cls)
          env->DeleteLocalRef(obj_cls);
        if (is_obj) {
          env->DeleteLocalRef(cls);
          break;
        }
        jfieldID rf = env->GetFieldID(cls, "mResources",
                                      "Landroid/content/res/Resources;");
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          rf = nullptr;
        }
        if (rf) {
          env->SetObjectField(target_activity, rf, res);
          if (env->ExceptionCheck())
            env->ExceptionClear();
        }
        jclass sup = env->GetSuperclass(cls);
        env->DeleteLocalRef(cls);
        cls = sup;
      }
      env->DeleteLocalRef(res);
    }
  }
  // Theme.
  {
    jint theme_res = 0;
    jclass ai_cls2 = env->FindClass("android/content/pm/ActivityInfo");
    if (ai_cls2) {
      jmethodID get_theme =
          env->GetMethodID(ai_cls2, "getThemeResource", "()I");
      if (get_theme) {
        theme_res = env->CallIntMethod(target_ai, get_theme);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          theme_res = 0;
        }
      }
      env->DeleteLocalRef(ai_cls2);
    }
    if (theme_res == 0 && app_info) {
      jclass appi_cls = env->FindClass("android/content/pm/ApplicationInfo");
      if (appi_cls) {
        jfieldID theme_fid = env->GetFieldID(appi_cls, "theme", "I");
        if (theme_fid) {
          theme_res = env->GetIntField(app_info, theme_fid);
          if (env->ExceptionCheck()) {
            env->ExceptionClear();
            theme_res = 0;
          }
        } else {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(appi_cls);
      }
    }
    if (theme_res != 0) {
      jvalue a[1];
      a[0].i = theme_res;
      jclass act_cls = env->FindClass("android/app/Activity");
      if (act_cls) {
        call_void(env, target_activity, act_cls, "setTheme", "(I)V", a);
        env->DeleteLocalRef(act_cls);
      }
    }
  }

  // Publish session state before onCreate so re-entrant callbacks see it.
  state->used = true;
  touch_session(state);
  state->host = env->NewGlobalRef(host);
  state->activity = env->NewGlobalRef(target_activity);
  state->app = env->NewGlobalRef(target_app);
  state->instr = env->NewGlobalRef(instr);
  if (token)
    state->token = env->NewGlobalRef(token);
  state->created = false;
  state->started = false;
  state->resumed = false;
  snprintf(state->pkg, sizeof(state->pkg), "%s", launch_pkg);
  snprintf(state->cls, sizeof(state->cls), "%s", launch_cls);
  snprintf(state->apk_path, sizeof(state->apk_path), "%s", apk);
  snprintf(state->native_dir, sizeof(state->native_dir), "%s", native_dir);
  snprintf(state->app_class, sizeof(state->app_class), "%s", app_class);
  if (app_info)
    state->app_info = env->NewGlobalRef(app_info);
  framework_prepare_session(env, state, token, target_ai);

  created_ok = false;
  {
    jmethodID call_create = framework_get_method(
        env, "android/app/Instrumentation", "callActivityOnCreate",
        "(Landroid/app/Activity;Landroid/os/Bundle;)V", false);
    if (call_create) {
      jvalue a[2];
      a[0].l = state->activity;
      a[1].l = nullptr;
      env->CallVoidMethodA(state->instr, call_create, a);
      if (env->ExceptionCheck())
        clear_exception(env, "callActivityOnCreate");
      else
        created_ok = true;
    } else {
      jclass icls = env->FindClass("android/app/Instrumentation");
      if (icls) {
        jvalue a[2];
        a[0].l = state->activity;
        a[1].l = nullptr;
        created_ok = call_void(env, state->instr, icls, "callActivityOnCreate",
                               "(Landroid/app/Activity;Landroid/os/Bundle;)V", a);
        env->DeleteLocalRef(icls);
      }
    }
  }
  if (!created_ok) {
    host_log("launch: target onCreate failed %s", launch_cls);
    goto done;
  }
  state->created = true;

  // Move the target decor view into the stub Activity content view.
  {
    jclass act_cls = env->FindClass("android/app/Activity");
    jobject window = call_obj(env, target_activity, act_cls, "getWindow",
                              "()Landroid/view/Window;");
    jclass win_cls = env->FindClass("android/view/Window");
    if (window && win_cls)
      decor = call_obj(env, window, win_cls, "getDecorView",
                       "()Landroid/view/View;");
    if (win_cls)
      env->DeleteLocalRef(win_cls);
    if (window)
      env->DeleteLocalRef(window);
    if (decor) {
      jclass view_cls = env->FindClass("android/view/View");
      jobject parent = call_obj(env, decor, view_cls, "getParent",
                                "()Landroid/view/ViewParent;");
      if (view_cls)
        env->DeleteLocalRef(view_cls);
      if (parent) {
        jclass vg_cls = env->FindClass("android/view/ViewGroup");
        if (vg_cls) {
          jvalue a[1];
          a[0].l = decor;
          call_void(env, parent, vg_cls, "removeView",
                    "(Landroid/view/View;)V", a);
          env->DeleteLocalRef(vg_cls);
        }
        env->DeleteLocalRef(parent);
      }
      jvalue sc[1];
      sc[0].l = decor;
      call_void(env, host, act_cls, "setContentView", "(Landroid/view/View;)V",
                sc);
    }
    env->DeleteLocalRef(act_cls);
  }
  install_window_callback(env, host, target_activity);
  host_log("hosted target activity %s (%s)", launch_impl, launch_pkg);
  ok = true;

done:
  if (decor)
    env->DeleteLocalRef(decor);
  if (label)
    env->DeleteLocalRef(label);
  if (target_intent)
    env->DeleteLocalRef(target_intent);
  if (token)
    env->DeleteLocalRef(token);
  if (instr)
    env->DeleteLocalRef(instr);
  if (target_activity)
    env->DeleteLocalRef(target_activity);
  if (target_app)
    env->DeleteLocalRef(target_app);
  if (loader)
    env->DeleteLocalRef(loader);
  if (target_ctx)
    env->DeleteLocalRef(target_ctx);
  if (loaded_apk)
    env->DeleteLocalRef(loaded_apk);
  if (compat)
    env->DeleteLocalRef(compat);
  if (at)
    env->DeleteLocalRef(at);
  if (at_cls)
    env->DeleteLocalRef(at_cls);
  if (target_ai)
    env->DeleteLocalRef(target_ai);
  if (app_info)
    env->DeleteLocalRef(app_info);
  if (matched_ai)
    env->DeleteLocalRef(matched_ai);
  if (providers)
    env->DeleteLocalRef(providers);
  if (activities)
    env->DeleteLocalRef(activities);
  if (archive_app)
    env->DeleteLocalRef(archive_app);
  if (ai_cls)
    env->DeleteLocalRef(ai_cls);
  if (pkg_cls)
    env->DeleteLocalRef(pkg_cls);
  if (archive)
    env->DeleteLocalRef(archive);
  if (pm)
    env->DeleteLocalRef(pm);
  if (pm_cls)
    env->DeleteLocalRef(pm_cls);
  if (context_cls)
    env->DeleteLocalRef(context_cls);
  return ok;
}

}  // namespace desk::host
