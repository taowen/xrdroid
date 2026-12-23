#include <string>

#include "attach.h"
#include "context.h"
#include "engine_internal.h"
#include "jni_support.h"
#include "navigation.h"
#include "session.h"

namespace desk::host {

// JNI helper to invoke a void method taking two ints/blobs for result routes.
bool invoke_activity_int_method(JNIEnv* env, jobject activity,
                                const char* name, const char* sig, jint a,
                                jint b, jobject extra) {
  if (!env || !activity)
    return false;
  jclass cls = env->GetObjectClass(activity);
  if (!cls)
    return false;
  bool ok = false;
  if (strcmp(sig, "(IILandroid/content/Intent;)V") == 0) {
    jmethodID mid = env->GetMethodID(cls, name, sig);
    if (mid) {
      env->CallVoidMethod(activity, mid, a, b, extra);
      if (env->ExceptionCheck())
        clear_exception(env, name);
      else
        ok = true;
    } else {
      clear_exception(env, name);
    }
  } else if (strcmp(sig, "(I[Ljava/lang/String;[I)V") == 0) {
    jmethodID mid = env->GetMethodID(cls, name, sig);
    if (mid) {
      env->CallVoidMethod(activity, mid, a,
                          static_cast<jobject>(extra), b);
      if (env->ExceptionCheck())
        clear_exception(env, name);
      else
        ok = true;
    } else {
      clear_exception(env, name);
    }
  }
  env->DeleteLocalRef(cls);
  return ok;
}


// ---------------------------------------------------------------------------
// In-process target Activity stack
// ---------------------------------------------------------------------------
jobject activity_decor(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return nullptr;
  jclass act_cls = env->FindClass("android/app/Activity");
  if (!act_cls)
    return nullptr;
  jobject window = call_obj(env, activity, act_cls, "getWindow",
                            "()Landroid/view/Window;");
  env->DeleteLocalRef(act_cls);
  if (!window)
    return nullptr;
  jclass win_cls = env->FindClass("android/view/Window");
  jobject decor = nullptr;
  if (win_cls)
    decor = call_obj(env, window, win_cls, "getDecorView",
                     "()Landroid/view/View;");
  if (win_cls)
    env->DeleteLocalRef(win_cls);
  env->DeleteLocalRef(window);
  return decor;
}

bool present_activity_decor(JNIEnv* env, jobject host, jobject activity) {
  if (!env || !host || !activity)
    return false;
  jobject decor = activity_decor(env, activity);
  if (!decor)
    return false;
  jclass view_cls = env->FindClass("android/view/View");
  if (view_cls) {
    jobject parent = call_obj(env, decor, view_cls, "getParent",
                              "()Landroid/view/ViewParent;");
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
    env->DeleteLocalRef(view_cls);
  }
  bool shown = false;
  jclass act_cls = env->FindClass("android/app/Activity");
  if (act_cls) {
    jvalue sc[1];
    sc[0].l = decor;
    shown = call_void(env, host, act_cls, "setContentView",
                      "(Landroid/view/View;)V", sc);
    env->DeleteLocalRef(act_cls);
  }
  if (shown)
    install_window_callback(env, host, activity);
  env->DeleteLocalRef(decor);
  return shown;
}

void set_activity_resources(JNIEnv* env, jobject activity, jobject resources) {
  if (!env || !activity || !resources)
    return;
  jclass cls = env->GetObjectClass(activity);
  jclass obj_cls = env->FindClass("java/lang/Object");
  while (cls && obj_cls) {
    if (env->IsSameObject(cls, obj_cls) == JNI_TRUE)
      break;
    jfieldID rf = env->GetFieldID(cls, "mResources",
                                  "Landroid/content/res/Resources;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      rf = nullptr;
    }
    if (rf) {
      env->SetObjectField(activity, rf, resources);
      if (env->ExceptionCheck())
        env->ExceptionClear();
    }
    jclass sup = env->GetSuperclass(cls);
    env->DeleteLocalRef(cls);
    cls = sup;
  }
  if (cls)
    env->DeleteLocalRef(cls);
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
}

jobject find_archive_activity_info(JNIEnv* env, jobject host, const char* apk,
                                   const char* cls) {
  if (!env || !host || !apk || !apk[0] || !cls)
    return nullptr;
  jclass context_cls = env->FindClass("android/content/Context");
  jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
  jclass pkg_cls = env->FindClass("android/content/pm/PackageInfo");
  jobject pm = nullptr, archive = nullptr, matched = nullptr;
  jobjectArray activities = nullptr;
  if (!context_cls || !pm_cls || !pkg_cls)
    goto done;
  pm = call_obj(env, host, context_cls, "getPackageManager",
                "()Landroid/content/pm/PackageManager;");
  if (pm) {
    jmethodID get_archive = env->GetMethodID(
        pm_cls, "getPackageArchiveInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;");
    if (get_archive) {
      jstring jpath = static_cast<jstring>(new_jstring(env, apk));
      archive = env->CallObjectMethod(pm, get_archive, jpath, 137);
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
    activities = static_cast<jobjectArray>(
        get_obj_field(env, archive, pkg_cls, "activities",
                      "[Landroid/content/pm/ActivityInfo;"));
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
      if (name[0] && strcmp(name, cls) == 0) {
        matched = item;
        break;
      }
      env->DeleteLocalRef(item);
    }
  }
done:
  if (activities)
    env->DeleteLocalRef(activities);
  if (archive)
    env->DeleteLocalRef(archive);
  if (pm)
    env->DeleteLocalRef(pm);
  if (pkg_cls)
    env->DeleteLocalRef(pkg_cls);
  if (pm_cls)
    env->DeleteLocalRef(pm_cls);
  if (context_cls)
    env->DeleteLocalRef(context_cls);
  return matched;
}

jobject find_host_by_index(JNIEnv* env, jint activity_index) {
  auto* st = page_owner(activity_index, nullptr);
  return st ? env->NewLocalRef(st->host) : nullptr;
}

bool push_target_activity(JNIEnv* env, HostState* state, jobject intent,
                          const char* cls, jint request_code) {
  if (!env || !state || !state->host || !state->activity || !state->app ||
      !cls || !*cls)
    return false;
  jobject host = state->host;
  jclass context_cls = nullptr, act_cls = nullptr, ai_cls = nullptr;
  jclass icls = nullptr;
  jobject loader = nullptr, resources = nullptr, matched = nullptr;
  jobject target_ai = nullptr, target_ctx = nullptr;
  std::string implementation(cls);
  int page_index = 0;
  jobject new_activity = nullptr, host_instr = nullptr, facade = nullptr;
  jobject use_instr = nullptr, token = nullptr, label = nullptr, at = nullptr;
  jobject old_decor = nullptr;
  jobject old_activity = nullptr;
  jobject old_decor_global = nullptr;
  jobject saved_state_global = nullptr;
  jint ident = 0;
  bool committed = false;
  int frame_idx = -1;
  context_cls = env->FindClass("android/content/Context");
  act_cls = env->FindClass("android/app/Activity");
  ai_cls = env->FindClass("android/content/pm/ActivityInfo");
  if (!context_cls || !act_cls || !ai_cls)
    goto done;
  loader = call_obj(env, state->app, context_cls, "getClassLoader",
                    "()Ljava/lang/ClassLoader;");
  resources = call_obj(env, state->app, context_cls, "getResources",
                       "()Landroid/content/res/Resources;");
  if (!loader || !resources) {
    host_log("push: app loader/resources missing");
    goto done;
  }
  matched = find_archive_activity_info(env, host, state->apk_path, cls);
  target_ai = make_activity_info(env, matched, state->pkg, cls,
                                 state->app_info);
  if (!target_ai) {
    host_log("push: ActivityInfo failed for %s", cls);
    goto done;
  }
  target_ctx = create_target_context(env, host, resources, loader,
                                     state->app_info, state->pkg);
  if (!target_ctx) {
    host_log("push: TargetContext failed");
    goto done;
  }
  {
    jclass tc_cls = env->GetObjectClass(target_ctx);
    if (!tc_cls) goto done;
    bool linked = set_obj_field(env, target_ctx, tc_cls, "mApp",
                                "Landroid/app/Application;", state->app);
    env->DeleteLocalRef(tc_cls);
    if (!linked) goto done;
    char alias_target[512] = {};
    if (matched)
      read_string_field(env, matched, ai_cls, "targetActivity", alias_target, sizeof(alias_target));
    if (alias_target[0])
      implementation = alias_target[0] == '.' ? std::string(state->pkg) + alias_target : alias_target;
  }
  {
    // singleTop: reuse the top instance through onNewIntent instead of
    // stacking a duplicate Activity, matching the framework launch rules.
    bool single_top = false;
    jfieldID lm_fid = env->GetFieldID(ai_cls, "launchMode", "I");
    if (lm_fid) {
      jint lm = env->GetIntField(target_ai, lm_fid);
      if (env->ExceptionCheck()) {
        clear_exception(env, "ActivityInfo.launchMode");
        lm = 0;
      }
      if (lm == 1)
        single_top = true;
    } else {
      clear_exception(env, "ActivityInfo.launchMode lookup");
    }
    jint flags = 0;
    jclass intent_cls = env->FindClass("android/content/Intent");
    if (intent_cls) {
      jmethodID get_flags = env->GetMethodID(intent_cls, "getFlags", "()I");
      if (get_flags) {
        flags = env->CallIntMethod(intent, get_flags);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Intent.getFlags");
          flags = 0;
        }
      } else {
        clear_exception(env, "Intent.getFlags lookup");
      }
      env->DeleteLocalRef(intent_cls);
    }
    if ((flags & 0x20000000) != 0)
      single_top = true;
    if (single_top && state->activity) {
      char top_name[512] = {};
      jclass class_cls = env->FindClass("java/lang/Class");
      jclass top_cls = env->GetObjectClass(state->activity);
      if (class_cls && top_cls) {
        jmethodID get_name =
            env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
        if (get_name) {
          jobject jname = env->CallObjectMethod(top_cls, get_name);
          if (env->ExceptionCheck()) {
            clear_exception(env, "Class.getName");
            jname = nullptr;
          }
          if (jname) {
            jni_copy_string(env, static_cast<jstring>(jname), top_name,
                            sizeof(top_name));
            env->DeleteLocalRef(jname);
          }
        } else {
          clear_exception(env, "Class.getName lookup");
        }
      }
      if (top_cls)
        env->DeleteLocalRef(top_cls);
      if (class_cls)
        env->DeleteLocalRef(class_cls);
      if (top_name[0] && strcmp(top_name, cls) == 0) {
        jclass ni_cls = env->FindClass("android/app/Instrumentation");
        bool delivered = false;
        if (ni_cls && state->instr) {
          jvalue a[2];
          a[0].l = state->activity;
          a[1].l = intent;
          delivered = call_void(env, state->instr, ni_cls,
                                "callActivityOnNewIntent",
                                "(Landroid/app/Activity;Landroid/content/Intent;)V",
                                a);
        }
        if (ni_cls)
          env->DeleteLocalRef(ni_cls);
        host_log("new intent delivered to %s ok=%d", cls, delivered ? 1 : 0);
        committed = delivered;
        goto done;
      }
    }
  }
  if (state->prev_count >= kMaxPrevActivities) {
    host_log("push: activity stack full for %s", cls);
    goto done;
  }
  new_activity = instantiate_component(env, state->loaded_apk, loader,
                                       implementation.c_str(), intent, false);
  if (!new_activity) {
    host_log("push: instantiate failed %s", cls);
    goto done;
  }
  host_instr = get_obj_field(env, host, act_cls, "mInstrumentation",
                             "Landroid/app/Instrumentation;");
  if (!host_instr) {
    jclass instr_cls = env->FindClass("android/app/Instrumentation");
    if (instr_cls) {
      jmethodID ctor = env->GetMethodID(instr_cls, "<init>", "()V");
      if (ctor)
        host_instr = env->NewObject(instr_cls, ctor);
      if (env->ExceptionCheck()) {
        clear_exception(env, "new Instrumentation");
        host_instr = nullptr;
      }
      env->DeleteLocalRef(instr_cls);
    }
  }
  if (!host_instr)
    goto done;
  {
    page_index = allocate_page_index();
    facade = create_host_instrumentation(env, host, host_instr, page_index);
    use_instr = facade ? facade : host_instr;
  }
  token = get_obj_field(env, host, act_cls, "mToken",
                        "Landroid/os/IBinder;");
  {
    jfieldID ident_fid = env->GetFieldID(act_cls, "mIdent", "I");
    if (ident_fid) {
      ident = env->GetIntField(host, ident_fid);
      if (env->ExceptionCheck())
        clear_exception(env, "mIdent");
    } else {
      clear_exception(env, "mIdent lookup");
    }
  }
  label = new_jstring(env, state->pkg);
  {
    jclass at_cls = env->FindClass("android/app/ActivityThread");
    jmethodID current = framework_get_method(
        env, "android/app/ActivityThread", "currentActivityThread",
        "()Landroid/app/ActivityThread;", true);
    if (at_cls && current) {
      at = env->CallStaticObjectMethod(at_cls, current);
      if (env->ExceptionCheck()) {
        clear_exception(env, "currentActivityThread");
        at = nullptr;
      }
    }
    if (at_cls)
      env->DeleteLocalRef(at_cls);
  }
  if (!at || !invoke_activity_attach(env, new_activity, target_ctx, at,
                                     use_instr, token, ident, state->app,
                                     intent, target_ai, label)) {
    host_log("push: Activity.attach failed for %s", cls);
    goto done;
  }
  set_activity_resources(env, new_activity, resources);
  {
    jint theme = 0;
    jmethodID get_theme = env->GetMethodID(ai_cls, "getThemeResource", "()I");
    if (get_theme) {
      theme = env->CallIntMethod(target_ai, get_theme);
      if (env->ExceptionCheck()) {
        clear_exception(env, "getThemeResource");
        theme = 0;
      }
    } else {
      clear_exception(env, "getThemeResource lookup");
    }
    if (theme == 0 && state->app_info) {
      jclass appi_cls = env->FindClass("android/content/pm/ApplicationInfo");
      if (appi_cls) {
        jfieldID tf = env->GetFieldID(appi_cls, "theme", "I");
        if (tf) {
          theme = env->GetIntField(state->app_info, tf);
          if (env->ExceptionCheck()) {
            clear_exception(env, "ApplicationInfo.theme");
            theme = 0;
          }
        } else {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(appi_cls);
      }
    }
    if (theme != 0) {
      jvalue a[1];
      a[0].i = theme;
      call_void(env, new_activity, act_cls, "setTheme", "(I)V", a);
    }
  }

  icls = env->FindClass("android/app/Instrumentation");
  if (!icls)
    goto done;
  old_activity = state->activity;
  if (!old_activity || !state->instr)
    goto done;
  {
    bool was_created = state->created;
    bool was_started = state->started;
    bool was_resumed = state->resumed;
    // Save the previous page instance state while it can still provide it.
    if (was_created) {
      jclass bundle_cls = env->FindClass("android/os/Bundle");
      if (bundle_cls) {
        jmethodID bctor = env->GetMethodID(bundle_cls, "<init>", "()V");
        jobject bundle = nullptr;
        if (bctor)
          bundle = env->NewObject(bundle_cls, bctor);
        if (env->ExceptionCheck()) {
          clear_exception(env, "Bundle.<init>");
          bundle = nullptr;
        }
        if (bundle) {
          jvalue sa[2];
          sa[0].l = old_activity;
          sa[1].l = bundle;
          call_void(env, state->instr, icls,
                    "callActivityOnSaveInstanceState",
                    "(Landroid/app/Activity;Landroid/os/Bundle;)V", sa);
          saved_state_global = env->NewGlobalRef(bundle);
          env->DeleteLocalRef(bundle);
        }
        env->DeleteLocalRef(bundle_cls);
      } else {
        clear_exception(env, "Bundle class");
      }
    }
    if (was_resumed) {
      jvalue a[1];
      a[0].l = old_activity;
      if (!call_void(env, state->instr, icls, "callActivityOnPause",
                     "(Landroid/app/Activity;)V", a)) {
        host_log("push: pause previous activity failed for %s", cls);
        goto done;
      }
    }
    old_decor = activity_decor(env, old_activity);
    old_decor_global = old_decor ? env->NewGlobalRef(old_decor) : nullptr;

    // Commit the new frame, then run its lifecycle. State flags are only
    // raised as each callback succeeds so a failed page is not left active.
    frame_idx = state->prev_count;
    state->prev_page_index[frame_idx] = state->page_index;
    state->page_index = page_index;
    state->prev_activity[frame_idx] = state->activity;  // transfer ownership
    state->prev_decor[frame_idx] = old_decor_global;    // transfer ownership
    old_decor_global = nullptr;
    state->prev_instr[frame_idx] = state->instr;        // transfer ownership
    state->prev_state[frame_idx] = saved_state_global;  // transfer ownership
    saved_state_global = nullptr;
    state->prev_request_code[frame_idx] = request_code;
    state->prev_created[frame_idx] = was_created;
    state->prev_started[frame_idx] = was_started;
    state->prev_resumed[frame_idx] = was_resumed;
    state->prev_result_delivered[frame_idx] = false;
    state->prev_count = frame_idx + 1;
    state->activity = env->NewGlobalRef(new_activity);
    state->instr = env->NewGlobalRef(use_instr);
    state->created = false;
    state->started = false;
    state->resumed = false;

    bool ok_create = false, ok_start = false, ok_resume = false;
    {
      jvalue ac[2];
      ac[0].l = new_activity;
      ac[1].l = nullptr;
      ok_create = call_void(env, state->instr, icls, "callActivityOnCreate",
                            "(Landroid/app/Activity;Landroid/os/Bundle;)V", ac);
    }
    if (ok_create) {
      state->created = true;
      jvalue a1[1];
      a1[0].l = new_activity;
      ok_start = call_void(env, state->instr, icls, "callActivityOnStart",
                           "(Landroid/app/Activity;)V", a1);
    }
    if (ok_create && ok_start) {
      state->started = true;
      jvalue a2[1];
      a2[0].l = new_activity;
      ok_resume = call_void(env, state->instr, icls, "callActivityOnResume",
                            "(Landroid/app/Activity;)V", a2);
    }
    if (ok_create && ok_start && ok_resume) {
      state->resumed = true;
      if (present_activity_decor(env, host, new_activity)) {
        if (was_started && state->prev_instr[frame_idx]) {
          jvalue a3[1];
          a3[0].l = old_activity;
          if (call_void(env, state->prev_instr[frame_idx], icls,
                        "callActivityOnStop", "(Landroid/app/Activity;)V",
                        a3)) {
            state->prev_started[frame_idx] = false;
          }
        }
        host_log("pushed target activity %s request=%d depth=%d", cls,
                 static_cast<int>(request_code), state->prev_count);
        committed = true;
        goto done;
      }
      host_log("push: presenting decor failed for %s", cls);
    }

    host_log("push: lifecycle failed for %s create=%d start=%d resume=%d", cls,
             ok_create ? 1 : 0, ok_start ? 1 : 0, ok_resume ? 1 : 0);
    // Tear down the partially created page.
    if (state->resumed && state->instr) {
      jvalue a[1];
      a[0].l = new_activity;
      call_void(env, state->instr, icls, "callActivityOnPause",
                "(Landroid/app/Activity;)V", a);
    }
    if (state->started && state->instr) {
      jvalue a[1];
      a[0].l = new_activity;
      call_void(env, state->instr, icls, "callActivityOnStop",
                "(Landroid/app/Activity;)V", a);
    }
    if (state->created && state->instr) {
      jvalue a[1];
      a[0].l = new_activity;
      call_void(env, state->instr, icls, "callActivityOnDestroy",
                "(Landroid/app/Activity;)V", a);
    }
    // Roll the stack slot back to the previous page.
    state->prev_count = frame_idx;
    delete_global(env, state->activity);
    delete_global(env, state->instr);
    engine_retire_page_requests(state->page_index);
    state->page_index = state->prev_page_index[frame_idx];
    state->prev_page_index[frame_idx] = 0;
    state->activity = state->prev_activity[frame_idx];
    state->prev_activity[frame_idx] = nullptr;
    state->instr = state->prev_instr[frame_idx];
    state->prev_instr[frame_idx] = nullptr;
    delete_global(env, state->prev_decor[frame_idx]);
    delete_global(env, state->prev_state[frame_idx]);
    state->prev_request_code[frame_idx] = -1;
    state->created = state->prev_created[frame_idx];
    state->started = state->prev_started[frame_idx];
    state->resumed = false;
    bool restore_resume = state->prev_resumed[frame_idx];
    state->prev_created[frame_idx] = false;
    state->prev_started[frame_idx] = false;
    state->prev_resumed[frame_idx] = false;
    state->prev_result_delivered[frame_idx] = false;
    frame_idx = -1;
    if (state->activity)
      present_activity_decor(env, host, state->activity);
    if (restore_resume && state->instr) {
      jvalue r[1];
      r[0].l = state->activity;
      if (call_void(env, state->instr, icls, "callActivityOnResume",
                    "(Landroid/app/Activity;)V", r))
        state->resumed = true;
    }
  }
done:
  if (old_decor_global)
    delete_global(env, old_decor_global);
  if (saved_state_global)
    delete_global(env, saved_state_global);
  if (old_decor)
    env->DeleteLocalRef(old_decor);
  if (icls)
    env->DeleteLocalRef(icls);
  if (at)
    env->DeleteLocalRef(at);
  if (label)
    env->DeleteLocalRef(label);
  if (token)
    env->DeleteLocalRef(token);
  if (facade)
    env->DeleteLocalRef(facade);
  if (host_instr)
    env->DeleteLocalRef(host_instr);
  if (new_activity)
    env->DeleteLocalRef(new_activity);
  if (target_ctx)
    env->DeleteLocalRef(target_ctx);
  if (target_ai)
    env->DeleteLocalRef(target_ai);
  if (matched)
    env->DeleteLocalRef(matched);
  if (resources)
    env->DeleteLocalRef(resources);
  if (loader)
    env->DeleteLocalRef(loader);
  if (ai_cls)
    env->DeleteLocalRef(ai_cls);
  if (act_cls)
    env->DeleteLocalRef(act_cls);
  if (context_cls)
    env->DeleteLocalRef(context_cls);
  return committed;
}

bool pop_target_activity(JNIEnv* env, HostState* st, jint result_code,
                         jobject result_data) {
  if (!env || !st || st->prev_count <= 0)
    return false;
  jobject cur = st->activity ? env->NewLocalRef(st->activity) : nullptr;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (!icls) {
    if (cur)
      env->DeleteLocalRef(cur);
    return false;
  }
  bool cur_created = st->created;
  bool cur_started = st->started;
  bool cur_resumed = st->resumed;
  jobject old_activity = st->activity;
  jobject old_instr = st->instr;
  if (cur && old_instr && cur_resumed) {
    jvalue a[1];
    a[0].l = cur;
    if (!call_void(env, old_instr, icls, "callActivityOnPause",
                   "(Landroid/app/Activity;)V", a)) {
      host_log("pop: pause failed, keeping current activity depth=%d",
               st->prev_count);
      env->DeleteLocalRef(icls);
      if (cur)
        env->DeleteLocalRef(cur);
      return false;
    }
    st->resumed = false;
  }
  int idx = st->prev_count - 1;
  jobject prev = st->prev_activity[idx];
  jobject prev_instr = st->prev_instr[idx];
  jobject prev_state = st->prev_state[idx];
  jobject prev_decor = st->prev_decor[idx];
  jint req = st->prev_request_code[idx];
  bool prev_created = st->prev_created[idx];
  bool prev_was_started = st->prev_started[idx];
  bool prev_was_resumed = st->prev_resumed[idx];
  bool result_delivered = st->prev_result_delivered[idx];

  // Promote the previous frame before any callback so re-entrant queries see
  // A at the top (depth == idx) while it restarts, receives results and
  // resumes.  The frame slot is retained in locals for rollback.
  const int old_page = st->page_index;
  const int previous_page = st->prev_page_index[idx];
  st->page_index = previous_page;
  st->prev_page_index[idx] = 0;
  st->prev_activity[idx] = nullptr;
  st->prev_instr[idx] = nullptr;
  st->prev_state[idx] = nullptr;
  st->prev_decor[idx] = nullptr;
  st->prev_request_code[idx] = -1;
  st->prev_created[idx] = false;
  st->prev_started[idx] = false;
  st->prev_resumed[idx] = false;
  st->prev_result_delivered[idx] = false;
  st->prev_count = idx;
  st->activity = prev;
  st->instr = prev_instr;
  st->created = prev_created;
  st->started = prev_was_started;
  st->resumed = false;

  bool restored_ok = prev && prev_instr;
  bool ui_swapped = false;
  if (restored_ok) {
    if (prev_decor) {
      jclass view_cls = env->FindClass("android/view/View");
      if (view_cls) {
        jobject parent = call_obj(env, prev_decor, view_cls, "getParent",
                                  "()Landroid/view/ViewParent;");
        if (parent) {
          jclass vg_cls = env->FindClass("android/view/ViewGroup");
          if (vg_cls) {
            jvalue a[1];
            a[0].l = prev_decor;
            call_void(env, parent, vg_cls, "removeView",
                      "(Landroid/view/View;)V", a);
            env->DeleteLocalRef(vg_cls);
          }
          env->DeleteLocalRef(parent);
        }
        env->DeleteLocalRef(view_cls);
      }
      bool content_ok = false;
      jclass act_cls = env->FindClass("android/app/Activity");
      if (act_cls && st->host) {
        jvalue sc[1];
        sc[0].l = prev_decor;
        content_ok = call_void(env, st->host, act_cls, "setContentView",
                               "(Landroid/view/View;)V", sc);
        env->DeleteLocalRef(act_cls);
      }
      if (content_ok) {
        install_window_callback(env, st->host, prev);
        ui_swapped = true;
      } else {
        restored_ok = false;
      }
    } else if (prev) {
      if (present_activity_decor(env, st->host, prev))
        ui_swapped = true;
      else
        restored_ok = false;
    }
  }

  bool restarted = false;
  bool started_here = false;
  if (restored_ok) {
    jvalue a[1];
    a[0].l = prev;
    if (!prev_was_started) {
      if (prev_created) {
        restarted = call_void(env, prev_instr, icls, "callActivityOnRestart",
                              "(Landroid/app/Activity;)V", a);
        if (!restarted)
          restored_ok = false;
      }
      if (restored_ok) {
        if (call_void(env, prev_instr, icls, "callActivityOnStart",
                      "(Landroid/app/Activity;)V", a)) {
          started_here = true;
          st->started = true;
        } else {
          restored_ok = false;
        }
      }
    }
    if (restored_ok) {
      if (req >= 0 && !result_delivered) {
        // Framework order: the request record is consumed before the result
        // callback runs, so a callback that re-registers the same request
        // code leaves the new entry intact.  The delivered flag flips only
        // after the callback succeeds so a failure can be retried.
        engine_discard_page_request(previous_page, static_cast<int>(req));
        if (invoke_activity_int_method(env, prev, "onActivityResult",
                                       "(IILandroid/content/Intent;)V", req,
                                       result_code, result_data))
          result_delivered = true;
        else
          restored_ok = false;
      }
      if (restored_ok &&
          !call_void(env, prev_instr, icls, "callActivityOnResume",
                     "(Landroid/app/Activity;)V", a))
        restored_ok = false;
    }
  }

  if (!restored_ok) {
    // Transactional rollback: undo the partial restore and put B back on top.
    if (started_here && prev && prev_instr) {
      jvalue sa[1];
      sa[0].l = prev;
      call_void(env, prev_instr, icls, "callActivityOnStop",
                "(Landroid/app/Activity;)V", sa);
    }
    if (ui_swapped && cur)
      present_activity_decor(env, st->host, cur);
    st->prev_count = idx + 1;
    st->prev_page_index[idx] = previous_page;
    st->page_index = old_page;
    st->prev_activity[idx] = prev;
    st->prev_instr[idx] = prev_instr;
    st->prev_state[idx] = prev_state;
    st->prev_decor[idx] = prev_decor;
    st->prev_request_code[idx] = req;
    st->prev_created[idx] = prev_created;
    st->prev_started[idx] = prev_was_started;
    st->prev_resumed[idx] = prev_was_resumed;
    st->prev_result_delivered[idx] = result_delivered;
    st->activity = old_activity;
    st->instr = old_instr;
    st->created = cur_created;
    st->started = cur_started;
    if (cur && old_instr && cur_resumed) {
      jvalue ra[1];
      ra[0].l = cur;
      if (call_void(env, old_instr, icls, "callActivityOnResume",
                    "(Landroid/app/Activity;)V", ra))
        st->resumed = true;
      else
        st->resumed = false;
    } else {
      st->resumed = false;
    }
    host_log("pop failed: depth=%d restarted=%d started=%d resumed=%d",
             st->prev_count, restarted ? 1 : 0, st->started ? 1 : 0,
             st->resumed ? 1 : 0);
    env->DeleteLocalRef(icls);
    if (cur)
      env->DeleteLocalRef(cur);
    return false;
  }

  // Commit the already-promoted frame and destroy the finished page.
  st->started = true;
  st->resumed = true;
  delete_global(env, old_activity);
  if (prev_state)
    delete_global(env, prev_state);
  if (prev_decor)
    delete_global(env, prev_decor);

  if (cur && old_instr) {
    jvalue a[1];
    a[0].l = cur;
    if (cur_started)
      call_void(env, old_instr, icls, "callActivityOnStop",
                "(Landroid/app/Activity;)V", a);
    if (cur_created)
      call_void(env, old_instr, icls, "callActivityOnDestroy",
                "(Landroid/app/Activity;)V", a);
  }
  engine_retire_page_requests(old_page);
  if (old_instr)
    delete_global(env, old_instr);
  if (cur)
    env->DeleteLocalRef(cur);

  host_log("popped target activity request=%d depth=%d restarted=%d "
           "started=%d resumed=%d",
           static_cast<int>(req), st->prev_count, restarted ? 1 : 0,
           st->started ? 1 : 0, st->resumed ? 1 : 0);
  env->DeleteLocalRef(icls);
  return true;
}

}  // namespace desk::host
