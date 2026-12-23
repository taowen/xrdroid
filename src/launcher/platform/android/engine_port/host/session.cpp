#include <atomic>
#include "context.h"
#include "engine_internal.h"
#include "jni_support.h"
#include "session.h"

namespace desk::host {

namespace {
HostState g_hosts[12];
unsigned long long g_host_serial = 0;
}  // namespace

int allocate_page_index() {
  static std::atomic<unsigned> next{1};
  unsigned index;
  do {
    index = next.fetch_add(1, std::memory_order_relaxed) & 0x7fffffffU;
  } while (!index);
  return static_cast<int>(index);
}

// Borrow the exact live object before issuing JNI calls. A null output asks
// for the current page only (an old facade must not finish its successor).
HostState* page_owner(int index, jobject* recipient) {
  if (recipient) *recipient = nullptr;
  if (index <= 0) return nullptr;
  for (auto& st : g_hosts) {
    if (!st.used || !st.host) continue;
    if (st.page_index == index && st.activity) {
      if (recipient) *recipient = st.activity;
      return &st;
    }
    if (!recipient) continue;
    for (int i = 0; i < st.prev_count; ++i) {
      if (st.prev_page_index[i] == index && st.prev_activity[i]) {
        *recipient = st.prev_activity[i];
        return &st;
      }
    }
  }
  return nullptr;
}

void touch_session(HostState* state) {
  state->serial = ++g_host_serial;
}

void delete_global(JNIEnv* env, jobject& ref) {
  if (env && ref) {
    env->DeleteGlobalRef(ref);
    ref = nullptr;
  }
}

HostState* host_state_for(JNIEnv* env, jobject host) {
  if (!env || !host)
    return nullptr;
  for (auto& st : g_hosts) {
    if (st.used && st.host &&
        env->IsSameObject(host, st.host) == JNI_TRUE)
      return &st;
  }
  return nullptr;
}

HostState* host_state_for_token(JNIEnv* env, jobject token) {
  if (!env || !token)
    return nullptr;
  for (auto& st : g_hosts) {
    if (st.used && st.token &&
        env->IsSameObject(token, st.token) == JNI_TRUE)
      return &st;
  }
  return nullptr;
}

void clear_host_state(JNIEnv* env, HostState* st) {
  if (!st)
    return;
  for (int i = 0; i < st->prev_count && i < kMaxPrevActivities; i++) {
    engine_retire_page_requests(st->prev_page_index[i]);
    delete_global(env, st->prev_activity[i]);
    delete_global(env, st->prev_decor[i]);
    delete_global(env, st->prev_instr[i]);
    delete_global(env, st->prev_state[i]);
  }
  engine_retire_page_requests(st->page_index);
  delete_global(env, st->activity);
  delete_global(env, st->app_info);
  delete_global(env, st->loaded_apk);
  delete_global(env, st->app);
  delete_global(env, st->instr);
  delete_global(env, st->token);
  delete_global(env, st->record);
  delete_global(env, st->host);
  delete_global(env, st->deferred_result_data);
  *st = HostState{};
}

void destroy_session(JNIEnv* env, HostState* st) {
  if (!env || !st)
    return;
  jclass icls = env->FindClass("android/app/Instrumentation");
  if (icls) {
    jvalue a[1];
    auto destroy_one = [&](jobject activity, jobject instr, bool started,
                           bool created) {
      if (!activity || !instr)
        return;
      a[0].l = activity;
      if (started)
        call_void(env, instr, icls, "callActivityOnStop",
                  "(Landroid/app/Activity;)V", a);
      if (created)
        call_void(env, instr, icls, "callActivityOnDestroy",
                  "(Landroid/app/Activity;)V", a);
    };
    destroy_one(st->activity, st->instr, st->started, st->created);
    for (int i = st->prev_count - 1; i >= 0; i--)
      destroy_one(st->prev_activity[i], st->prev_instr[i],
                  st->prev_started[i], st->prev_created[i]);
    env->DeleteLocalRef(icls);
  }
  target_host_clear_pending_results(env, st->host);
  clear_host_state(env, st);
}

HostState* alloc_host_state(JNIEnv* env) {
  for (auto& st : g_hosts) {
    if (!st.used) {
      st.used = true;
      st.serial = ++g_host_serial;
      return &st;
    }
  }
  HostState* victim = &g_hosts[0];
  for (auto& st : g_hosts) {
    if (st.serial < victim->serial)
      victim = &st;
  }
  destroy_session(env, victim);
  victim->used = true;
  victim->serial = ++g_host_serial;
  return victim;
}

void set_cached_obj_field(JNIEnv* env, jobject obj, const char* cls_name,
                          const char* name, const char* sig, jobject value) {
  if (!env || !obj || !value)
    return;
  jfieldID fid = framework_get_field(env, cls_name, name, sig, false);
  if (!fid)
    return;
  env->SetObjectField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
  }
}

// Resolve the cached ActivityThread transaction entry points and keep a
// per-session ActivityClientRecord snapshot wired with the cached field IDs.
void framework_prepare_session(JNIEnv* env, HostState* state, jobject token,
                               jobject target_ai) {
  if (!env || !state || !state->activity)
    return;
  state->handle_bind = framework_get_method(
      env, "android/app/ActivityThread", "handleBindApplication",
      "(Landroid/app/ActivityThread$AppBindData;)V", false);
  state->perform_launch = framework_get_method(
      env, "android/app/ActivityThread", "performLaunchActivity",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/content/Intent;)Landroid/app/Activity;",
      false);
  state->handle_launch = framework_get_method(
      env, "android/app/ActivityThread", "handleLaunchActivity",
      "(Landroid/app/ActivityThread$ActivityClientRecord;Landroid/app/servertransaction/PendingTransactionActions;Landroid/content/Intent;)Landroid/app/Activity;",
      false);
  state->tx_schedule = framework_get_method(
      env, "android/app/servertransaction/ClientTransaction", "schedule",
      "()V", false);
  state->tx_obtain = framework_get_method(
      env, "android/app/servertransaction/ClientTransaction", "obtain",
      "(Landroid/app/IApplicationThread;Landroid/os/IBinder;)Landroid/app/servertransaction/ClientTransaction;",
      true);
  state->tx_add_callback = framework_get_method(
      env, "android/app/servertransaction/ClientTransaction", "addCallback",
      "(Landroid/app/servertransaction/ClientTransactionItem;)V", false);
  (void)framework_get_field(env, "android/app/servertransaction/LaunchActivityItem",
                            "intent", "Landroid/content/Intent;", false);
  (void)framework_get_field(env, "android/app/servertransaction/LaunchActivityItem",
                            "mIntent", "Landroid/content/Intent;", false);
  (void)framework_get_field(env, "android/app/servertransaction/ClientTransaction",
                            "mActivityCallbacks", "Ljava/util/List;", false);
  (void)framework_get_field(env, "android/app/servertransaction/ClientTransaction",
                            "mActivityToken", "Landroid/os/IBinder;", false);
  if (state->record)
    return;
  const char* rec_name = "android/app/ActivityThread$ActivityClientRecord";
  jclass rec_cls = framework_find_class(env, rec_name);
  if (!rec_cls)
    return;
  jobject rec = env->AllocObject(rec_cls);
  if (!rec)
    return;
  set_cached_obj_field(env, rec, rec_name, "activity",
                       "Landroid/app/Activity;", state->activity);
  if (target_ai)
    set_cached_obj_field(env, rec, rec_name, "mActivityInfo",
                         "Landroid/content/pm/ActivityInfo;", target_ai);
  if (token)
    set_cached_obj_field(env, rec, rec_name, "token",
                         "Landroid/os/IBinder;", token);
  jfieldID paused = framework_get_field(env, rec_name, "paused", "Z", false);
  if (paused) {
    env->SetBooleanField(rec, paused, JNI_FALSE);
    if (env->ExceptionCheck())
      clear_exception(env, "ActivityClientRecord.paused");
  }
  jmethodID get_window = framework_get_method(
      env, "android/app/Activity", "getWindow", "()Landroid/view/Window;",
      false);
  if (get_window) {
    jobject window = env->CallObjectMethod(state->activity, get_window);
    if (env->ExceptionCheck()) {
      clear_exception(env, "Activity.getWindow");
    } else if (window) {
      set_cached_obj_field(env, rec, rec_name, "window",
                           "Landroid/view/Window;", window);
      env->DeleteLocalRef(window);
    }
  }
  state->record = env->NewGlobalRef(rec);
  env->DeleteLocalRef(rec);
}

bool host_is_changing_configurations(JNIEnv* env, jobject host) {
  if (!env || !host)
    return false;
  jclass cls = env->FindClass("android/app/Activity");
  if (!cls)
    return false;
  jmethodID mid =
      env->GetMethodID(cls, "isChangingConfigurations", "()Z");
  jboolean changing = JNI_FALSE;
  if (mid) {
    changing = env->CallBooleanMethod(host, mid);
    if (env->ExceptionCheck()) {
      clear_exception(env, "isChangingConfigurations");
      changing = JNI_FALSE;
    }
  } else {
    clear_exception(env, "isChangingConfigurations lookup");
  }
  env->DeleteLocalRef(cls);
  return changing == JNI_TRUE;
}

HostState* find_recreated_session(JNIEnv* env, jobject token, const char* launch_pkg,
                                  const char* launch_cls) {
  for (auto& st : g_hosts) {
    if (token && st.token && env->IsSameObject(st.token, token) &&
        st.used && st.created && st.host && st.activity && launch_pkg[0] &&
        strcmp(st.pkg, launch_pkg) == 0 && launch_cls[0] &&
        strcmp(st.cls, launch_cls) == 0 &&
        !engine_stub_host_registered(env, st.host) &&
        host_is_changing_configurations(env, st.host)) {
      return &st;
    }
  }
  return nullptr;
}

void prune_closed_sessions(JNIEnv* env) {
  if (!env)
    return;
  for (auto& st : g_hosts) {
    if (!st.used || !st.host)
      continue;
    if (engine_stub_host_registered(env, st.host))
      continue;
    if (!host_is_changing_configurations(env, st.host))
      destroy_session(env, &st);
  }
}

void update_record_paused(JNIEnv* env, HostState* state, jboolean paused) {
  if (!env || !state || !state->record)
    return;
  jfieldID fid = framework_get_field(
      env, "android/app/ActivityThread$ActivityClientRecord", "paused", "Z",
      false);
  if (!fid)
    return;
  env->SetBooleanField(state->record, fid, paused);
  if (env->ExceptionCheck())
    clear_exception(env, "ActivityClientRecord.paused");
}

bool adopt_target_window(JNIEnv* env, HostState* st, jobject new_host) {
  if (!env || !st || !st->activity || !new_host)
    return false;
  jclass act_cls = env->FindClass("android/app/Activity");
  jobject aw = act_cls ? call_obj(env, st->activity, act_cls, "getWindow",
                                  "()Landroid/view/Window;")
                       : nullptr;
  jobject decor = nullptr;
  if (aw) {
    jclass wcls = env->FindClass("android/view/Window");
    if (wcls) {
      decor = call_obj(env, aw, wcls, "getDecorView",
                       "()Landroid/view/View;");
      env->DeleteLocalRef(wcls);
    }
    env->DeleteLocalRef(aw);
  }
  if (decor) {
    jclass view_cls = env->FindClass("android/view/View");
    jobject parent = call_obj(env, decor, view_cls, "getParent",
                              "()Landroid/view/ViewParent;");
    if (view_cls)
      env->DeleteLocalRef(view_cls);
    if (parent) {
      jclass vg = env->FindClass("android/view/ViewGroup");
      if (vg) {
        jvalue a[1];
        a[0].l = decor;
        call_void(env, parent, vg, "removeView", "(Landroid/view/View;)V", a);
        env->DeleteLocalRef(vg);
      }
      env->DeleteLocalRef(parent);
    }
    jvalue sc[1];
    sc[0].l = decor;
    if (act_cls)
      call_void(env, new_host, act_cls, "setContentView",
                "(Landroid/view/View;)V", sc);
    env->DeleteLocalRef(decor);
  }
  if (act_cls)
    env->DeleteLocalRef(act_cls);
  install_window_callback(env, new_host, st->activity);
  delete_global(env, st->host);
  st->host = env->NewGlobalRef(new_host);
  {
    jclass tok_cls = env->FindClass("android/app/Activity");
    if (tok_cls) {
      jobject new_token = get_obj_field(env, new_host, tok_cls, "mToken",
                                        "Landroid/os/IBinder;");
      if (new_token) {
        delete_global(env, st->token);
        st->token = env->NewGlobalRef(new_token);
        jfieldID mtf = env->GetFieldID(tok_cls, "mToken",
                                       "Landroid/os/IBinder;");
        if (mtf) {
          if (st->activity)
            env->SetObjectField(st->activity, mtf, new_token);
          for (int i = 0; i < st->prev_count; i++) {
            if (st->prev_activity[i])
              env->SetObjectField(st->prev_activity[i], mtf, new_token);
          }
          if (env->ExceptionCheck())
            clear_exception(env, "adopt mToken");
        } else {
          clear_exception(env, "adopt mToken lookup");
        }
        env->DeleteLocalRef(new_token);
      }
      env->DeleteLocalRef(tok_cls);
    }
  }
  st->resumed = false;
  touch_session(st);
  return true;
}

}  // namespace desk::host
