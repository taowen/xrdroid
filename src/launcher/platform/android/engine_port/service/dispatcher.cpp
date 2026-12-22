#include "framework.h"
#include "registry.h"
#include "common/log.h"

namespace desk {
using namespace service;

namespace {
// Pending service start records (0026c00c appends class + startId,
// 0026c61c consumes the front matching startId when the start completes).
struct PendingServiceStart {
  char cls[256];
  int start_id;
};
PendingServiceStart* g_pending_starts = nullptr;
int g_pending_count = 0;
int g_pending_capacity = 0;

// Per-class reference counts (0026e0e4 / 0026e258 / 0026dad0).
struct ServiceRefCount {
  char cls[256];
  int count;
};
ServiceRefCount* g_service_refs = nullptr;
int g_service_ref_count = 0;
int g_service_ref_capacity = 0;

jobject g_last_completion = nullptr;  // DAT_0145f9c0
int g_last_completion_start = 0;      // DAT_003552c8

// 0027b364 / 0027bae0: per-class created-service token map (8 slots).
// The token taken from here is the payload delivered to scheduleStopService.
struct ServiceTokenEntry {
  char cls[256];
  jobject binder;
};
ServiceTokenEntry g_service_tokens[8] = {};
pthread_mutex_t g_service_create_mutex = PTHREAD_MUTEX_INITIALIZER;

void service_token_save_locked(JNIEnv* env, const char* cls, jobject binder) {
  if (!env || !cls || !*cls || !binder)
    return;
  for (int i = 0; i < 8; ++i) {
    if (g_service_tokens[i].binder &&
        strcmp(g_service_tokens[i].cls, cls) == 0) {
      env->DeleteGlobalRef(g_service_tokens[i].binder);
      g_service_tokens[i].binder = nullptr;
    }
  }
  for (int i = 0; i < 8; ++i) {
    if (!g_service_tokens[i].binder) {
      jobject global = env->NewGlobalRef(binder);
      if (!global)
        return;
      snprintf(g_service_tokens[i].cls, sizeof(g_service_tokens[i].cls),
               "%s", cls);
      g_service_tokens[i].binder = global;
      return;
    }
  }
}

jobject service_token_peek_locked(const char* cls) {
  if (!cls || !*cls)
    return nullptr;
  for (int i = 0; i < 8; ++i) {
    if (g_service_tokens[i].binder &&
        strcmp(g_service_tokens[i].cls, cls) == 0)
      return g_service_tokens[i].binder;
  }
  return nullptr;
}

void service_token_clear_locked(JNIEnv* env, const char* cls) {
  if (!env || !cls || !*cls)
    return;
  for (int i = 0; i < 8; ++i) {
    if (g_service_tokens[i].binder &&
        strcmp(g_service_tokens[i].cls, cls) == 0) {
      env->DeleteGlobalRef(g_service_tokens[i].binder);
      g_service_tokens[i].binder = nullptr;
      g_service_tokens[i].cls[0] = 0;
      return;
    }
  }
}

// 0026c4fc / 0026c57c: append a pending start record {class, startId}.
void service_pending_append_locked(const char* cls, int start_id) {
  if (!cls || !*cls)
    return;
  if (g_pending_count >= g_pending_capacity) {
    int capacity = g_pending_capacity > 0 ? g_pending_capacity : 4;
    while (capacity <= g_pending_count)
      capacity *= 2;
    PendingServiceStart* grown = static_cast<PendingServiceStart*>(
        realloc(g_pending_starts,
                sizeof(PendingServiceStart) * static_cast<size_t>(capacity)));
    if (!grown)
      return;
    g_pending_starts = grown;
    g_pending_capacity = capacity;
  }
  PendingServiceStart& entry = g_pending_starts[g_pending_count++];
  memset(&entry, 0, sizeof(entry));
  snprintf(entry.cls, sizeof(entry.cls), "%s", cls);
  entry.start_id = start_id;
}

// 0026c61c: consume a pending start by startId (front first, then scan),
// update the service record's completion reference and latest completed id.
// The pending start is consumed once the record is found (matching the
// original order before the slot lookup), preventing duplicate completion;
// NewGlobalRef failure is non-fatal and stores a null completion reference
// just like the original unchecked allocation.
bool service_pending_complete_locked(JNIEnv* env, jobject token,
                                     jobject completion_obj, int start_id,
                                     char* out_cls, size_t out_size) {
  if (out_cls && out_size)
    out_cls[0] = 0;
  if (!env)
    return false;
  // Match a pending start only when its service slot still exists.  Orphan
  // records (no slot) are discarded instead of shadowing a valid record that
  // shares the same startId.
  int found_slot = -1;
  char matched[256] = {};
  int w = 0;
  for (int i = 0; i < g_pending_count; i++) {
    PendingServiceStart& entry = g_pending_starts[i];
    int slot_idx = service_slot_find_locked(entry.cls);
    if (slot_idx < 0)
      continue;
    if (found_slot < 0 && entry.start_id == start_id) {
      snprintf(matched, sizeof(matched), "%s", entry.cls);
      found_slot = slot_idx;
      continue;
    }
    if (w != i)
      g_pending_starts[w] = entry;
    w++;
  }
  g_pending_count = w;
  if (found_slot < 0)
    return false;
  if (out_cls && out_size)
    snprintf(out_cls, out_size, "%s", matched);
  jobject completion = completion_obj ? completion_obj : token;
  ServiceSlot& slot = g_service_slots[found_slot];
  jobject slot_global = completion ? env->NewGlobalRef(completion) : nullptr;
  jobject last_global = completion ? env->NewGlobalRef(completion) : nullptr;
  if (slot.completion)
    env->DeleteGlobalRef(slot.completion);
  slot.completion = slot_global;
  if (g_last_completion)
    env->DeleteGlobalRef(g_last_completion);
  g_last_completion = last_global;
  g_last_completion_start = start_id;
  return true;
}

void service_pending_remove_class_locked(const char* cls) {
  if (!cls)
    return;
  int w = 0;
  for (int i = 0; i < g_pending_count; i++) {
    if (strcmp(g_pending_starts[i].cls, cls) == 0)
      continue;
    if (w != i)
      g_pending_starts[w] = g_pending_starts[i];
    w++;
  }
  g_pending_count = w;
}

// Remove the pending record for one exact start (used when the completion
// acknowledgement could not be scheduled and can never arrive).
void service_pending_remove_start_locked(const char* cls, int start_id) {
  if (!cls)
    return;
  int w = 0;
  for (int i = 0; i < g_pending_count; i++) {
    if (strcmp(g_pending_starts[i].cls, cls) == 0 &&
        g_pending_starts[i].start_id == start_id)
      continue;
    if (w != i)
      g_pending_starts[w] = g_pending_starts[i];
    w++;
  }
  g_pending_count = w;
}

int service_ref_find_locked(const char* cls) {
  if (!cls)
    return -1;
  for (int i = 0; i < g_service_ref_count; i++) {
    if (strcmp(g_service_refs[i].cls, cls) == 0)
      return i;
  }
  return -1;
}

int service_ref_get(const char* cls) {
  if (!cls || !*cls)
    return 0;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_ref_find_locked(cls);
  int count = idx >= 0 ? g_service_refs[idx].count : 0;
  pthread_mutex_unlock(&g_service_mutex);
  return count;
}

// 0026e0e4: increment per-class reference count.
int service_ref_inc(const char* cls) {
  if (!cls || !*cls)
    return 0;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_ref_find_locked(cls);
  if (idx < 0) {
    if (g_service_ref_count >= g_service_ref_capacity) {
      int capacity = g_service_ref_capacity > 0 ? g_service_ref_capacity : 4;
      while (capacity <= g_service_ref_count)
        capacity *= 2;
      ServiceRefCount* grown = static_cast<ServiceRefCount*>(
          realloc(g_service_refs,
                  sizeof(ServiceRefCount) * static_cast<size_t>(capacity)));
      if (!grown) {
        pthread_mutex_unlock(&g_service_mutex);
        return 0;
      }
      g_service_refs = grown;
      g_service_ref_capacity = capacity;
    }
    idx = g_service_ref_count++;
    memset(&g_service_refs[idx], 0, sizeof(g_service_refs[idx]));
    snprintf(g_service_refs[idx].cls, sizeof(g_service_refs[idx].cls), "%s",
             cls);
    g_service_refs[idx].count = 0;
  }
  int value = ++g_service_refs[idx].count;
  pthread_mutex_unlock(&g_service_mutex);
  return value;
}

// 0026e258: decrement per-class reference count, dropping zero entries.
int service_ref_dec(const char* cls) {
  if (!cls || !*cls)
    return 0;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_ref_find_locked(cls);
  if (idx < 0) {
    pthread_mutex_unlock(&g_service_mutex);
    return 0;
  }
  if (g_service_refs[idx].count > 0)
    g_service_refs[idx].count--;
  int value = g_service_refs[idx].count;
  if (value == 0) {
    for (int j = idx; j + 1 < g_service_ref_count; j++)
      g_service_refs[j] = g_service_refs[j + 1];
    g_service_ref_count--;
  }
  pthread_mutex_unlock(&g_service_mutex);
  return value;
}

bool schedule_service_start_ack(JNIEnv* env, int start_id) {
  jobject host_app = zygote_current_application(env);
  if (!host_app)
    return false;
  jclass ack_cls =
      target_load_helper_class(env, host_app, "com.sanbuff.stub.ServiceStartAck");
  env->DeleteLocalRef(host_app);
  if (!ack_cls)
    return false;
  jmethodID ctor = env->GetMethodID(ack_cls, "<init>", "(I)V");
  if (env->ExceptionCheck())
    env->ExceptionClear();
  jobject ack = ctor ? env->NewObject(ack_cls, ctor, jint(start_id)) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    ack = nullptr;
  }
  bool posted = false;
  if (ack) {
    jclass looper_cls = env->FindClass("android/os/Looper");
    jclass handler_cls = env->FindClass("android/os/Handler");
    if (looper_cls && handler_cls) {
      jmethodID get_main = env->GetStaticMethodID(
          looper_cls, "getMainLooper", "()Landroid/os/Looper;");
      jmethodID h_ctor =
          env->GetMethodID(handler_cls, "<init>", "(Landroid/os/Looper;)V");
      jmethodID post = env->GetMethodID(
          handler_cls, "post", "(Ljava/lang/Runnable;)Z");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        get_main = h_ctor = post = nullptr;
      }
      jobject looper = get_main
                           ? env->CallStaticObjectMethod(looper_cls, get_main)
                           : nullptr;
      jobject handler = (looper && h_ctor)
                            ? env->NewObject(handler_cls, h_ctor, looper)
                            : nullptr;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        handler = nullptr;
      }
      if (handler && post) {
        jboolean ok = env->CallBooleanMethod(handler, post, ack);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          ok = JNI_FALSE;
        }
        posted = ok != JNI_FALSE;
      }
      if (handler)
        env->DeleteLocalRef(handler);
      if (looper)
        env->DeleteLocalRef(looper);
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (looper_cls)
      env->DeleteLocalRef(looper_cls);
    if (handler_cls)
      env->DeleteLocalRef(handler_cls);
    env->DeleteLocalRef(ack);
  }
  env->DeleteLocalRef(ack_cls);
  return posted;
}

bool get_current_activity_thread(JNIEnv* env, jobject* out_at, jclass* out_cls) {
  if (!env || !out_at || !out_cls)
    return false;
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!at_cls) {
    env->ExceptionClear();
    return false;
  }
  jmethodID current = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current)
    current = env->GetStaticMethodID(at_cls, "currentActivityThread",
                                     "()Landroid/app/ActivityThread;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    current = nullptr;
  }
  jobject at = current ? env->CallStaticObjectMethod(at_cls, current) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    at = nullptr;
  }
  if (!at) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  *out_at = at;
  *out_cls = at_cls;
  return true;
}

// 00298548 -> 0026c61c: a started service reported completion.  Consume the
// pending start record for `start_id`, update the service completion
// reference and global latest completion, release the pending reference and
// finish a deferred stop if one was requested while the start was pending.
bool service_complete_internal(JNIEnv* env, int start_id,
                               jobject completion_obj = nullptr) {
  char cls[256] = {};
  bool completed = false;
  int remaining_refs = 0;
  bool deferred_stop = false;
  pthread_mutex_lock(&g_service_mutex);
  completed = service_pending_complete_locked(
      env, nullptr, completion_obj, start_id, cls, sizeof(cls));
  // A failed confirmation (for example NewGlobalRef failure) leaves the
  // pending start and its reference intact; the acknowledgement cannot be
  // treated as a completed start in that case.
  if (completed) {
    int slot_idx = service_slot_find_locked(cls);
    if (slot_idx >= 0) {
      ServiceSlot& slot = g_service_slots[slot_idx];
      deferred_stop = (slot.running == 0);
      int ref_idx = service_ref_find_locked(cls);
      remaining_refs = ref_idx >= 0 ? g_service_refs[ref_idx].count : 0;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (!completed)
    return false;
  if (cls[0])
    service_ref_dec(cls);
  if (cls[0] && deferred_stop && remaining_refs <= 1) {
    jobject at = nullptr;
    jclass at_cls = nullptr;
    if (get_current_activity_thread(env, &at, &at_cls)) {
      engine_stub_stop_service(env, at, at_cls, cls, -1);
      env->DeleteLocalRef(at);
      env->DeleteLocalRef(at_cls);
    }
  }
  return true;
}
}  // namespace

void engine_stub_service_complete(JNIEnv* env, int start_id,
                                  jobject completion_obj) {
  if (!env)
    return;
  service_complete_internal(env, start_id, completion_obj);
}

void engine_stub_svc_args(JNIEnv* env, jobject args, int code) {
  // 0x2981c8: check engine initialization and process role ("svc") before
  // processing the request fields.  Original 0x2981c8 also rejects a null
  // Intent payload, so a missing-Intent restart dispatches nothing and
  // StubService reports START_NOT_STICKY (2); Android will not sticky-restart
  // a service that returned 2.
  if (!env || !args)
    return;
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!g_property_bridge_connected)
    return;
  if (strcmp(stub_role_from_cmdline(), "svc") != 0)
    return;

  char cls[256] = {};
  if (!intent_get_string_extra(env, args, "TARGET_SERVICE_CLASS", cls,
                               sizeof(cls)) ||
      !cls[0]) {
    env->ExceptionClear();
    return;
  }
  if (cls[0] == '.' && g_target_package[0]) {
    char expanded[512];
    snprintf(expanded, sizeof(expanded), "%s%s", g_target_package, cls);
    snprintf(cls, sizeof(cls), "%s", expanded);
  }
  g_svc_start_id = code;
  snprintf(g_svc_service_class, sizeof(g_svc_service_class), "%s", cls);
  if (env->ExceptionCheck())
    env->ExceptionClear();

  char start_pkg[256] = {};
  char start_apk[1024] = {};
  if (intent_get_string_extra(env, args, "TARGET_PACKAGE", start_pkg,
                              sizeof(start_pkg)) &&
      intent_get_string_extra(env, args, "TARGET_APK", start_apk,
                              sizeof(start_apk)) &&
      start_pkg[0] && start_apk[0] &&
      (strcmp(start_pkg, g_target_package) != 0 ||
       strcmp(start_apk, g_target_apk) != 0)) {
    engine_configure_from_intent(env, args);
  }
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (!g_target_package[0] || !g_target_apk[0]) {
    jobject launch = nullptr;
    if (current_launch_intent(env, &launch)) {
      engine_configure_from_intent(env, launch);
      env->DeleteLocalRef(launch);
    }
  }
  if (!g_target_package[0] || !g_target_apk[0] ||
      access(g_target_apk, R_OK) != 0) {
    return;
  }

  engine_exempt_hidden_api(env);

  // 0x26c32c: VDSK_ORIG_INTENT is required; without it the service start is
  // not dispatched.
  jobject service_intent = nullptr;
  jclass intent_cls = env->FindClass("android/content/Intent");
  if (intent_cls) {
    jmethodID get_parcelable = env->GetMethodID(
        intent_cls, "getParcelableExtra",
        "(Ljava/lang/String;)Landroid/os/Parcelable;");
    if (get_parcelable) {
      jstring key = env->NewStringUTF("VDSK_ORIG_INTENT");
      jobject orig = env->CallObjectMethod(args, get_parcelable, key);
      if (key)
        env->DeleteLocalRef(key);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        orig = nullptr;
      }
      service_intent = orig;
    } else {
      env->ExceptionClear();
    }
    env->DeleteLocalRef(intent_cls);
  } else {
    env->ExceptionClear();
  }
  if (!service_intent)
    return;

  jobject at = nullptr;
  jclass at_cls = nullptr;
  if (!get_current_activity_thread(env, &at, &at_cls)) {
    env->DeleteLocalRef(service_intent);
    return;
  }

  // 0x26c00c: find an existing service record by class, otherwise create it.
  jobject token_local = nullptr;
  int existing_idx = -1;
  pthread_mutex_lock(&g_service_mutex);
  existing_idx = service_slot_find_locked(cls);
  if (existing_idx >= 0 && g_service_slots[existing_idx].target) {
    pthread_mutex_unlock(&g_service_mutex);
    env->DeleteLocalRef(at_cls);
    env->DeleteLocalRef(at);
    env->DeleteLocalRef(service_intent);
    return;
  }
  if (existing_idx >= 0) {
    service_slot_touch_locked(existing_idx);
    ServiceSlot& slot = g_service_slots[existing_idx];
    slot.start_id = code;
    if (!slot.running)
      slot.running = 1;
    if (slot.token)
      token_local = env->NewLocalRef(slot.token);
  }
  pthread_mutex_unlock(&g_service_mutex);

  if (!token_local) {
    // Serialize first-time creation of the same service: find/create/register
    // stays atomic with respect to other concurrent first requests.
    pthread_mutex_lock(&g_service_create_mutex);
    pthread_mutex_lock(&g_service_mutex);
    existing_idx = service_slot_find_locked(cls);
    if (existing_idx >= 0) {
      service_slot_touch_locked(existing_idx);
      ServiceSlot& slot = g_service_slots[existing_idx];
      slot.start_id = code;
      if (!slot.running)
        slot.running = 1;
      if (slot.token)
        token_local = env->NewLocalRef(slot.token);
    }
    pthread_mutex_unlock(&g_service_mutex);

    if (!token_local) {
      jobject host_app = zygote_current_application(env);
      jobject app_info = make_target_application_info(env, host_app);
      if (host_app)
        env->DeleteLocalRef(host_app);
      jclass si_cls = env->FindClass("android/content/pm/ServiceInfo");
      jobject service_info = nullptr;
      if (si_cls) {
        jmethodID ctor = env->GetMethodID(si_cls, "<init>", "()V");
        if (ctor)
          service_info = env->NewObject(si_cls, ctor);
        if (service_info) {
          set_string_field(env, si_cls, service_info, "name", cls);
          set_string_field(env, si_cls, service_info, "packageName",
                           g_target_package);
          set_string_field(env, si_cls, service_info, "processName",
                           g_target_package);
          set_object_field(env, si_cls, service_info, "applicationInfo",
                           "Landroid/content/pm/ApplicationInfo;", app_info);
          jfieldID enabled = find_field(env, si_cls, "enabled", "Z");
          if (enabled)
            env->SetBooleanField(service_info, enabled, JNI_TRUE);
        } else if (env->ExceptionCheck()) {
          env->ExceptionClear();
        }
        env->DeleteLocalRef(si_cls);
      } else {
        env->ExceptionClear();
      }
      if (app_info)
        env->DeleteLocalRef(app_info);

      jclass binder_cls = env->FindClass("android/os/Binder");
      jobject binder = nullptr;
      if (binder_cls) {
        jmethodID ctor = env->GetMethodID(binder_cls, "<init>", "()V");
        if (ctor)
          binder = env->NewObject(binder_cls, ctor);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          binder = nullptr;
        }
        env->DeleteLocalRef(binder_cls);
      } else {
        env->ExceptionClear();
      }

      jobject compat = nullptr;
      jclass compat_cls = env->FindClass("android/content/res/CompatibilityInfo");
      if (compat_cls) {
        jfieldID def = env->GetStaticFieldID(
            compat_cls, "DEFAULT_COMPATIBILITY_INFO",
            "Landroid/content/res/CompatibilityInfo;");
        if (def)
          compat = env->GetStaticObjectField(compat_cls, def);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          compat = nullptr;
        }
        env->DeleteLocalRef(compat_cls);
      } else {
        env->ExceptionClear();
      }

      if (binder && service_info) {
        jobject token_global = env->NewGlobalRef(binder);
        bool scheduled = token_global &&
                         schedule_create_service(env, at, at_cls, binder,
                                                 service_info, compat,
                                                 service_intent);
        if (scheduled) {
          pthread_mutex_lock(&g_service_mutex);
          int idx = service_slot_find_locked(cls);
          if (idx < 0) {
            idx = service_slot_alloc_locked();
            if (idx >= 0)
              service_slot_store_locked(env, idx, cls, token_global, code);
            else
              env->DeleteGlobalRef(token_global);
          } else {
            ServiceSlot& slot = g_service_slots[idx];
            if (slot.token != token_global) {
              if (slot.token)
                env->DeleteGlobalRef(slot.token);
              slot.token = token_global;
            } else {
              env->DeleteGlobalRef(token_global);
            }
            slot.start_id = code;
            slot.running = 1;
            service_slot_touch_locked(idx);
          }
          if (idx >= 0 && g_service_slots[idx].token) {
            token_local = env->NewLocalRef(g_service_slots[idx].token);
            service_token_save_locked(env, cls, g_service_slots[idx].token);
          }
          pthread_mutex_unlock(&g_service_mutex);
        } else if (token_global) {
          env->DeleteGlobalRef(token_global);
        }
      }
      if (binder)
        env->DeleteLocalRef(binder);
      if (service_info)
        env->DeleteLocalRef(service_info);
      if (compat)
        env->DeleteLocalRef(compat);
    }
    pthread_mutex_unlock(&g_service_create_mutex);
  }

  if (token_local) {
    // 0x27bdb8 -> 0x27b564: post ServiceArgsData through ActivityThread$H
    // (SERVICE_ARGS), then record the pending start and observe completion.
    if (enqueue_service_args(env, at, at_cls, token_local, service_intent,
                             code)) {
      pthread_mutex_lock(&g_service_mutex);
      service_pending_append_locked(cls, code);
      pthread_mutex_unlock(&g_service_mutex);
      service_ref_inc(cls);
      // A completion is only recorded when the main-looper acknowledgement
      // actually runs.  If the acknowledgement cannot be posted it can never
      // arrive, so release the pending record and its reference instead of
      // leaving them behind forever.
      if (!schedule_service_start_ack(env, code)) {
        pthread_mutex_lock(&g_service_mutex);
        service_pending_remove_start_locked(cls, code);
        pthread_mutex_unlock(&g_service_mutex);
        service_ref_dec(cls);
      }
    }
    env->DeleteLocalRef(token_local);
  }

  env->DeleteLocalRef(service_intent);
  env->DeleteLocalRef(at);
  if (at_cls)
    env->DeleteLocalRef(at_cls);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// 0x26dbc8: stop a service only when it is running and (for a non-negative
// startId) the requested startId matches the latest one.  While bind-class
// references remain the record stays alive and no stop message is sent.
// With zero references the saved service token is handed to
// scheduleStopService; failure keeps the record and reports failure.
bool engine_stub_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                              const char* cls, int start_id) {
  if (!env || !at || !at_cls || !cls || !*cls)
    return false;
  pthread_mutex_lock(&g_service_mutex);
  int idx = service_slot_find_locked(cls);
  if (idx < 0 || g_service_slots[idx].target || (start_id >= 0 && start_id != g_service_slots[idx].start_id)) {
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  int saved_start = g_service_slots[idx].start_id;
  bool was_running = g_service_slots[idx].running != 0;
  int refs = 0;
  int ref_idx = service_ref_find_locked(cls);
  if (ref_idx >= 0)
    refs = g_service_refs[ref_idx].count;
  if (!was_running && refs > 0) {
    // A stop was already requested while references are still held.
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  if (was_running)
    g_service_slots[idx].running = 0;
  jobject binder_local = nullptr;
  if (refs <= 0) {
    jobject saved = service_token_peek_locked(cls);
    if (!saved)
      saved = g_service_slots[idx].token;
    if (saved)
      binder_local = env->NewLocalRef(saved);
  }
  pthread_mutex_unlock(&g_service_mutex);

  if (refs > 0)
    return true;

  bool sent = binder_local
                  ? enqueue_stop_service(env, at, at_cls, binder_local)
                  : false;
  if (!sent) {
    if (binder_local)
      env->DeleteLocalRef(binder_local);
    pthread_mutex_lock(&g_service_mutex);
    int again = service_slot_find_locked(cls);
    if (again >= 0 && g_service_slots[again].start_id == saved_start &&
        was_running)
      g_service_slots[again].running = 1;
    pthread_mutex_unlock(&g_service_mutex);
    return false;
  }

  pthread_mutex_lock(&g_service_mutex);
  service_token_clear_locked(env, cls);
  service_pending_remove_class_locked(cls);
  int again = service_slot_find_locked(cls);
  if (again >= 0)
    service_slot_release_locked(env, again);
  pthread_mutex_unlock(&g_service_mutex);
  if (binder_local)
    env->DeleteLocalRef(binder_local);
  return true;
}

int engine_stub_service_ref_count(const char* cls) {
  return service_ref_get(cls);
}

// Entry for a stop requested through VApp.nativeExc(25, cls, startId).
bool engine_stub_stop_service_by_name(JNIEnv* env, const char* cls,
                                      int start_id) {
  if (!env || !cls || !*cls)
    return false;
  jobject at = nullptr;
  jclass at_cls = nullptr;
  if (!get_current_activity_thread(env, &at, &at_cls))
    return false;
  bool ok = engine_stub_stop_service(env, at, at_cls, cls, start_id);
  env->DeleteLocalRef(at);
  env->DeleteLocalRef(at_cls);
  return ok;
}

}  // namespace desk
