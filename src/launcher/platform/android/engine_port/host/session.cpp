#include <atomic>
#include <list>
#include "context.h"
#include "engine_internal.h"
#include "jni_support.h"
#include "session.h"

namespace desk::host {

namespace {
// Android owns ordering and task membership. Keep stable addresses only
// for bindings between live system Activity objects and guest callbacks.
std::list<HostState> g_hosts;
}  // namespace

int allocate_page_index() {
  static std::atomic<unsigned> next{1};
  unsigned index;
  do {
    index = next.fetch_add(1, std::memory_order_relaxed) & 0x7fffffffU;
  } while (!index);
  return static_cast<int>(index);
}

HostState* page_owner(int index, jobject* recipient) {
  if (recipient) *recipient = nullptr;
  if (index <= 0) return nullptr;
  for (auto& st : g_hosts) {
    if (st.used && st.host && st.activity && st.page_index == index) {
      if (recipient) *recipient = st.activity;
      return &st;
    }
  }
  return nullptr;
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

void clear_host_state(JNIEnv* env, HostState* st) {
  if (!st)
    return;
  engine_retire_page_requests(st->page_index);
  delete_global(env, st->activity);
  delete_global(env, st->instr);
  delete_global(env, st->token);
  delete_global(env, st->host);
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
    env->DeleteLocalRef(icls);
  }
  target_host_clear_pending_results(env, st->host);
  clear_host_state(env, st);
}

HostState* alloc_host_state(JNIEnv*) {
  for (auto& st : g_hosts) {
    if (!st.used) {
      st.used = true;
      return &st;
    }
  }
  auto& st = g_hosts.emplace_back();
  st.used = true;
  return &st;
}

void prepare_result_methods(JNIEnv* env, HostState* state) {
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
  return true;
}

}  // namespace desk::host
