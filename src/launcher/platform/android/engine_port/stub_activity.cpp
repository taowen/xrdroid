// VApp.nativeExc engine delegates and stub activity registry.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

// ===========================================================================
// VApp.nativeExc engine delegates
// ===========================================================================

// 0x7e0c4 - Integer.intValue().
int unbox_int(JNIEnv* env, jobject obj) {
  if (!env || !obj)
    return 0;
  jclass cls = env->GetObjectClass(obj);
  if (!cls) {
    env->ExceptionClear();
    return 0;
  }
  jmethodID method = env->GetMethodID(cls, "intValue", "()I");
  jint value = 0;
  if (method)
    value = env->CallIntMethod(obj, method);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  env->DeleteLocalRef(cls);
  return static_cast<int>(value);
}

// 0x1a4334 -> 0x2a3050: query/allocate the cross-process activity index for
// (group, component, pid).  The original keeps a 10-entry shared table
// (`table + i*0xdc0`) visible to every virtual process with state/lease
// timestamps and process liveness checks; this implementation keeps the same
// ten-slot state machine in a compact record persisted to actidx.bin under an
// exclusive file lock.
namespace {
struct ActivityIndexRecord {
  int32_t state;  // 0 free, 1 transitioning, 2 active
  int32_t pid;
  int32_t index;
  int32_t reserved;
  int64_t timestamp_ms;
  char group[256];
  char component[256];
};
constexpr int kMaxActivityIndex = 10;
constexpr int64_t kActiveLeaseMs = 0x7531;   // 30001 ms
constexpr int64_t kBusyLeaseMs = 5000;
constexpr int64_t kFreeGuardMs = 0x7531;

struct LegacyActivityIndexRecord {
  int32_t used;
  int32_t pid;
  int32_t index;
  char group[256];
  char component[256];
};

int64_t monotonic_ms() {
  struct timespec ts;
  if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
    return 0;
  return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool process_exists(int pid) {
  if (pid <= 0)
    return false;
  char path[64];
  snprintf(path, sizeof(path), "/proc/%d", pid);
  return access(path, F_OK) == 0;
}

// Mirrors the signed lease comparison in the original table code:
// (now - stamp) < window, so a clock that moves backwards keeps the entry
// appearing fresh instead of triggering reclamation.
bool lease_fresh(int64_t now, int64_t stamp, int64_t window) {
  return (now - stamp) < window;
}

bool can_reclaim_slot(ActivityIndexRecord& rec, int64_t now) {
  if (rec.state == 2) {
    if (lease_fresh(now, rec.timestamp_ms, kActiveLeaseMs))
      return false;
    rec.state = 1;
    return true;
  }
  if (rec.state == 0) {
    if (rec.timestamp_ms > 0 &&
        lease_fresh(now, rec.timestamp_ms, kFreeGuardMs) &&
        (rec.pid < 1 || process_exists(rec.pid))) {
      return false;
    }
    rec.state = 1;
    return true;
  }
  if (rec.state == 1) {
    if (rec.pid > 0 && rec.pid != static_cast<int32_t>(getpid()) &&
        process_exists(rec.pid) &&
        lease_fresh(now, rec.timestamp_ms, kBusyLeaseMs)) {
      return false;
    }
    rec.state = 1;
    return true;
  }
  return false;
}

int allocate_in_table(ActivityIndexRecord* recs, const char* group,
                      const char* component, int pid, int64_t now) {
  const char* comp = component ? component : "";
  // Active matching only reuses entries whose lease is still fresh.
  for (int i = 0; i < kMaxActivityIndex; i++) {
    ActivityIndexRecord& rec = recs[i];
    if (rec.state != 2)
      continue;
    if (!lease_fresh(now, rec.timestamp_ms, kActiveLeaseMs))
      continue;
    if (strcmp(rec.group, group) != 0)
      continue;
    bool match = false;
    if (comp[0] == '\0') {
      // An empty component acts as a wildcard over the recorded component.
      match = rec.reserved == 0;
    } else {
      match = strcmp(rec.component, comp) == 0;
    }
    if (!match)
      continue;
    rec.state = 2;
    rec.pid = pid;
    rec.index = i + 1;
    rec.timestamp_ms = now;
    if (comp[0] != '\0') {
      snprintf(rec.group, sizeof(rec.group), "%s", group);
      snprintf(rec.component, sizeof(rec.component), "%s", comp);
    }
    return rec.index;
  }
  for (int i = 0; i < kMaxActivityIndex; i++) {
    ActivityIndexRecord& rec = recs[i];
    if (!can_reclaim_slot(rec, now))
      continue;
    rec.state = 1;
    rec.pid = pid;
    rec.index = i + 1;
    rec.reserved = 0;
    rec.timestamp_ms = now;
    snprintf(rec.group, sizeof(rec.group), "%s", group);
    snprintf(rec.component, sizeof(rec.component), "%s", comp);
    rec.state = 2;
    return rec.index;
  }
  return 0;
}
}  // namespace

int engine_lookup_act_idx(const char* group, const char* component, int pid,
                          char* out, size_t size) {
  if (!group || !out || size == 0)
    return 0;
  out[0] = 0;
  const char* comp = component ? component : "";
  const char* path = activity_index_path();
  int fd = open(path, O_RDWR | O_CREAT, 0600);
  if (fd < 0)
    return 0;
  if (flock(fd, LOCK_EX) != 0) {
    close(fd);
    return 0;
  }
  ActivityIndexRecord recs[kMaxActivityIndex];
  memset(recs, 0, sizeof(recs));
  ssize_t got = pread(fd, recs, sizeof(recs), 0);
  if (got < 0) {
    flock(fd, LOCK_UN);
    close(fd);
    return 0;
  }
  if (got == 0) {
    // Freshly created table.
  } else if (got == static_cast<ssize_t>(sizeof(recs))) {
    // Current record layout.
  } else if (got == static_cast<ssize_t>(
                       sizeof(LegacyActivityIndexRecord) * kMaxActivityIndex)) {
    LegacyActivityIndexRecord old[kMaxActivityIndex];
    memcpy(old, recs, sizeof(old));
    memset(recs, 0, sizeof(recs));
    int64_t now = monotonic_ms();
    for (int i = 0; i < kMaxActivityIndex; i++) {
      if (!old[i].used)
        continue;
      recs[i].state = 2;
      recs[i].pid = old[i].pid;
      recs[i].index = old[i].index > 0 ? old[i].index : i + 1;
      recs[i].timestamp_ms = now;
      snprintf(recs[i].group, sizeof(recs[i].group), "%s", old[i].group);
      snprintf(recs[i].component, sizeof(recs[i].component), "%s",
               old[i].component);
    }
  } else {
    flock(fd, LOCK_UN);
    close(fd);
    return 0;
  }
  int64_t now = monotonic_ms();
  int index = allocate_in_table(recs, group, comp, pid, now);
  if (index < 1) {
    flock(fd, LOCK_UN);
    close(fd);
    return 0;
  }
  ssize_t put = pwrite(fd, recs, sizeof(recs), 0);
  if (put != static_cast<ssize_t>(sizeof(recs))) {
    flock(fd, LOCK_UN);
    close(fd);
    return 0;
  }
  if (flock(fd, LOCK_UN) != 0) {
    close(fd);
    return 0;
  }
  close(fd);
  snprintf(out, size, "act%d", index);
  return 1;
}

// 0x1a4674 helper - read /proc/self/cmdline into `out`.
int engine_read_cmdline(char* out, size_t size) {
  if (!out || size < 2)
    return -1;
  return read_cmdline_raw(out, size);
}

// 0x27dadc - stub re-entry status flag (DAT_01460258) cleared on re-entry.
// Also gives the engine entry hook a stable observable state.
int g_stub_reentry_pending = 0;

// 0x17dadc - stub re-entry post-processing.
void engine_stub_reentry() {
  g_stub_reentry_pending = 0;  // 0x27dadc: DAT_01460258 = 0
}


jobject engine_app_init(JNIEnv* env, jobject app) {
  if (!env)
    return nullptr;
  if (app) {
    char data_dir[512] = {};
    if (context_get_data_dir(env, app, data_dir, sizeof(data_dir)) &&
        data_dir[0]) {
      snprintf(g_data_dir, sizeof(g_data_dir), "%s", data_dir);
      refresh_target_paths();
      if (g_engine_root[0])
        ensure_dir(g_engine_root);
      if (g_data_dir[0]) {
        char virt_dir[700];
        snprintf(virt_dir, sizeof(virt_dir), "%s/virtual", g_data_dir);
        ensure_dir(virt_dir);
      }
    }
  }
  if (!g_target_package[0]) {
    jobject intent = nullptr;
    if (current_launch_intent(env, &intent)) {
      engine_configure_from_intent(env, intent);
      env->DeleteLocalRef(intent);
    }
  }
  if (!g_target_package[0])
    discover_target_apk_by_scan();
  if (g_target_package[0])
    engine_prepare_stub_reentry(env);
  if (!g_target_package[0])
    return env->NewStringUTF("");
  return env->NewStringUTF(g_target_package);
}

namespace {
struct StubActivitySlot {
  bool used;
  int index;
  jobject ref;   // global ref to the StubActivity instance
  jobject token; // global ref to Activity.mToken (ActivityClientRecord.token)
};

jobject read_activity_token(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return nullptr;
  jclass cls = env->GetObjectClass(activity);
  if (!cls) {
    env->ExceptionClear();
    return nullptr;
  }
  jfieldID fid = env->GetFieldID(cls, "mToken", "Landroid/os/IBinder;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  jobject token = fid ? env->GetObjectField(activity, fid) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    token = nullptr;
  }
  env->DeleteLocalRef(cls);
  return token;
}
StubActivitySlot g_stub_activities[8] = {};
int g_stub_lifecycle_current = 0;
struct StubPermRequest {
  int request_code;
  int activity_index;
};
StubPermRequest g_stub_perm_requests[16] = {};
int g_stub_perm_count = 0;
// Recently consumed (activity_index, request_code) pairs reject duplicate
// result delivery while still allowing genuinely untracked callbacks through.
StubPermRequest g_stub_perm_consumed[16] = {};
int g_stub_perm_consumed_count = 0;
int g_stub_perm_consumed_next = 0;
pthread_mutex_t g_stub_perm_mutex = PTHREAD_MUTEX_INITIALIZER;

int stub_register_activity(JNIEnv* env, jobject activity, int index) {
  if (!env || !activity || index < 1)
    return 0;
  jobject global = env->NewGlobalRef(activity);
  if (!global)
    return 0;
  jobject token_local = read_activity_token(env, activity);
  jobject token_global = token_local ? env->NewGlobalRef(token_local) : nullptr;
  if (token_local)
    env->DeleteLocalRef(token_local);
  for (auto& slot : g_stub_activities) {
    if (slot.used && slot.index == index) {
      env->DeleteGlobalRef(slot.ref);
      slot.ref = global;
      if (token_global) {
        if (slot.token)
          env->DeleteGlobalRef(slot.token);
        slot.token = token_global;
      }
      return index;
    }
  }
  for (auto& slot : g_stub_activities) {
    if (!slot.used) {
      slot.used = true;
      slot.index = index;
      slot.ref = global;
      slot.token = token_global;
      return index;
    }
  }
  if (token_global)
    env->DeleteGlobalRef(token_global);
  env->DeleteGlobalRef(global);
  return 0;
}
}  // namespace

// StubActivityAct<N> subclasses carry their activity slot in the class
// suffix (the slot chosen by VApp.nativeAllocateActIdx when the launcher
// picked the component).  The plain StubActivity fallback maps to slot 1.
int stub_activity_index_from_instance(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return 1;
  jclass obj_cls = env->GetObjectClass(activity);
  if (!obj_cls) {
    jni_clear(env);
    return 1;
  }
  jmethodID get_name =
      env->GetMethodID(obj_cls, "getName", "()Ljava/lang/String;");
  int index = 1;
  if (get_name) {
    jstring jname = static_cast<jstring>(
        env->CallObjectMethod(obj_cls, get_name));
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      jname = nullptr;
    }
    char name[256] = {};
    if (jname && jni_copy_string(env, jname, name, sizeof(name))) {
      const char* mark = strstr(name, "StubActivityAct");
      if (mark) {
        const char* digits = mark + strlen("StubActivityAct");
        if (*digits >= '0' && *digits <= '9') {
          int value = 0;
          while (*digits >= '0' && *digits <= '9') {
            value = value * 10 + (*digits - '0');
            ++digits;
          }
          if (value > 0)
            index = value;
        }
      }
    }
    if (jname)
      env->DeleteLocalRef(jname);
  }
  jni_clear(env);
  env->DeleteLocalRef(obj_cls);
  return index;
}

// Bind the currently running stub Activity (StubActivity.sInstance) to the
// stub registry so lifecycle / activity-result / permission callbacks can be
// delivered through engine_stub_find_activity.
void engine_stub_attach_current(JNIEnv* env) {
  if (!env)
    return;
  jclass cls = env->FindClass("com/sanbuff/stub/StubActivity");
  if (!cls) {
    jni_clear(env);
    return;
  }
  jfieldID fid = env->GetStaticFieldID(cls, "sInstance",
                                       "Lcom/sanbuff/stub/StubActivity;");
  jobject activity = nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    fid = nullptr;
  }
  if (fid)
    activity = env->GetStaticObjectField(cls, fid);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    activity = nullptr;
  }
  if (activity) {
    int index = stub_activity_index_from_instance(env, activity);
    if (index < 1)
      index = 1;
    g_stub_lifecycle_current = index;
    stub_register_activity(env, activity, index);
    env->DeleteLocalRef(activity);
  }
  env->DeleteLocalRef(cls);
}

jobject engine_stub_find_activity(JNIEnv* env, int index);

// Re-entrancy latch for callbacks delivered into StubActivity: StubActivity
// calls back into VApp.nativeExc from onPause/onResume/onActivityResult/
// onRequestPermissionsResult, so the outer delivery must not recurse.
int g_stub_callback_depth = 0;

// Deliver an Activity result to the Java host that owns the target activity.
// The Java host keeps the instantiated target Activity; native keeps the
// request-code -> activity-slot registry, so the result reaches the activity
// that issued the matching request instead of whatever stub slot happens to
// be current.
bool deliver_activity_result_to_host(JNIEnv* env, jobject host,
                                     int request_code, int result_code,
                                     jobject data) {
  if (!env || !host)
    return false;
  return target_host_on_activity_result(env, host, request_code, result_code,
                                        data);
}

// 0x15892c -> 0x25892c -> 0x257a98 -> 0x257bf8: consume the pending request
// entry for `request_code`; the stored activity slot selects the recipient.
// Requests are registered by HostInstrumentation when they are issued; the
// original stops without delivery when no matching record exists.
void engine_stub_activity_result(JNIEnv* env, int request_code,
                                 int result_code, jobject data, int* flags) {
  if (flags)
    *flags = -1;
  if (!env || g_stub_callback_depth > 0)
    return;
  {
    jobject current = current_stub_activity(env);
    bool pending = current
                       ? target_host_deliver_pending_result_for(
                             env, current, request_code, result_code, data)
                       : target_host_deliver_pending_result(
                             env, request_code, result_code, data);
    if (current)
      env->DeleteLocalRef(current);
    if (pending)
      return;
  }
  int index = engine_stub_permission_index(request_code);
  if (flags)
    *flags = index;
  if (index < 1)
    return;
  jobject activity = engine_stub_find_activity(env, index);
  if (!activity)
    return;
  (void)deliver_activity_result_to_host(env, activity, request_code,
                                        result_code, data);
  env->DeleteLocalRef(activity);
}

// NC_STUB_PERMISSION_RESULT (VApp.nativeExc code 20): same request-code table
// as activity results (original 0x18adb0 -> 0x25872c), then forward to the
// Java host bound to that slot.
void engine_stub_permission_result(JNIEnv* env, int request_code,
                                   jobject permissions, jobject grants) {
  if (!env)
    return;
  int index = engine_stub_permission_index(request_code);
  if (index < 1)
    return;
  jobject activity = engine_stub_find_activity(env, index);
  if (!activity)
    return;
  target_host_on_permission_result(env, activity, request_code, permissions,
                                   grants);
  env->DeleteLocalRef(activity);
}

// 0x18ad70 - current stub lifecycle index (0 = none bound).
int engine_stub_lifecycle_index() {
  return g_stub_lifecycle_current;
}

// 0x2580c0 - record a pending request {activity_index, request_code}.  The
// single table accepts the same request code for different activities, while
// a repeated registration of the same pair is idempotent so one logical
// request never leaves a residual entry after its result is delivered.
void engine_stub_permission_record(int activity_index, int request_code) {
  if (activity_index < 1)
    return;
  pthread_mutex_lock(&g_stub_perm_mutex);
  for (int i = 0; i < g_stub_perm_count; i++) {
    if (g_stub_perm_requests[i].activity_index == activity_index &&
        g_stub_perm_requests[i].request_code == request_code) {
      pthread_mutex_unlock(&g_stub_perm_mutex);
      return;
    }
  }
  for (int i = 0; i < g_stub_perm_consumed_count; i++) {
    if (g_stub_perm_consumed[i].activity_index == activity_index &&
        g_stub_perm_consumed[i].request_code == request_code) {
      g_stub_perm_consumed[i] =
          g_stub_perm_consumed[--g_stub_perm_consumed_count];
      break;
    }
  }
  if (g_stub_perm_count >= 16) {
    for (int i = 1; i < g_stub_perm_count; i++)
      g_stub_perm_requests[i - 1] = g_stub_perm_requests[i];
    g_stub_perm_count = 15;
  }
  g_stub_perm_requests[g_stub_perm_count].activity_index = activity_index;
  g_stub_perm_requests[g_stub_perm_count].request_code = request_code;
  g_stub_perm_count++;
  pthread_mutex_unlock(&g_stub_perm_mutex);
}

// 0x18adb0 -> 0x25872c -> 0x257bf8 - consume a pending permission request and
// return the activity index that issued `request_code`, or -1 when absent.
int engine_stub_permission_index(int request_code) {
  pthread_mutex_lock(&g_stub_perm_mutex);
  for (int i = 0; i < g_stub_perm_count; i++) {
    if (g_stub_perm_requests[i].request_code == request_code) {
      int index = g_stub_perm_requests[i].activity_index;
      for (int j = i; j + 1 < g_stub_perm_count; j++)
        g_stub_perm_requests[j] = g_stub_perm_requests[j + 1];
      g_stub_perm_count--;
      g_stub_perm_consumed[g_stub_perm_consumed_next].activity_index = index;
      g_stub_perm_consumed[g_stub_perm_consumed_next].request_code = request_code;
      g_stub_perm_consumed_next = (g_stub_perm_consumed_next + 1) % 16;
      if (g_stub_perm_consumed_count < 16)
        g_stub_perm_consumed_count++;
      pthread_mutex_unlock(&g_stub_perm_mutex);
      return index;
    }
  }
  pthread_mutex_unlock(&g_stub_perm_mutex);
  return -1;
}

// Owner-aware consume used by the Java callback bridge: locate the exact
// (activity_index, request_code) record before removing it.  A wrong owner or
// an unrelated pending request is never deleted.  A duplicate callback for a
// recently consumed pair is rejected; a request code with no pending or
// consumed record is delivered as an untracked callback.
bool engine_stub_permission_take(int activity_index, int request_code) {
  pthread_mutex_lock(&g_stub_perm_mutex);
  int match = -1;
  bool other_owner = false;
  for (int i = 0; i < g_stub_perm_count; i++) {
    if (g_stub_perm_requests[i].request_code != request_code)
      continue;
    if (g_stub_perm_requests[i].activity_index == activity_index) {
      match = i;
      break;
    }
    other_owner = true;
  }
  if (match >= 0) {
    for (int j = match; j + 1 < g_stub_perm_count; j++)
      g_stub_perm_requests[j] = g_stub_perm_requests[j + 1];
    g_stub_perm_count--;
    g_stub_perm_consumed[g_stub_perm_consumed_next].activity_index = activity_index;
    g_stub_perm_consumed[g_stub_perm_consumed_next].request_code = request_code;
    g_stub_perm_consumed_next = (g_stub_perm_consumed_next + 1) % 16;
    if (g_stub_perm_consumed_count < 16)
      g_stub_perm_consumed_count++;
    pthread_mutex_unlock(&g_stub_perm_mutex);
    return true;
  }
  if (other_owner) {
    pthread_mutex_unlock(&g_stub_perm_mutex);
    return false;
  }
  for (int i = 0; i < g_stub_perm_consumed_count; i++) {
    if (g_stub_perm_consumed[i].activity_index == activity_index &&
        g_stub_perm_consumed[i].request_code == request_code) {
      pthread_mutex_unlock(&g_stub_perm_mutex);
      return false;
    }
  }
  pthread_mutex_unlock(&g_stub_perm_mutex);
  return true;
}

void engine_stub_permission_discard(int request_code) {
  if (request_code < 0)
    return;
  pthread_mutex_lock(&g_stub_perm_mutex);
  for (int i = 0; i < g_stub_perm_count; i++) {
    if (g_stub_perm_requests[i].request_code == request_code) {
      for (int j = i; j + 1 < g_stub_perm_count; j++)
        g_stub_perm_requests[j] = g_stub_perm_requests[j + 1];
      g_stub_perm_count--;
      break;
    }
  }
  for (int i = 0; i < g_stub_perm_consumed_count;) {
    if (g_stub_perm_consumed[i].request_code == request_code)
      g_stub_perm_consumed[i] = g_stub_perm_consumed[--g_stub_perm_consumed_count];
    else
      ++i;
  }
  pthread_mutex_unlock(&g_stub_perm_mutex);
}

// 0x158c30 - resolve a stub activity object by index.
jobject engine_stub_find_activity(JNIEnv* env, int index) {
  if (!env || index < 1)
    return nullptr;
  for (auto& slot : g_stub_activities) {
    if (slot.used && slot.index == index && slot.ref)
      return env->NewLocalRef(slot.ref);
  }
  return nullptr;
}

// Maps a live StubActivity instance back to its registry slot, mirroring the
// token-aware lookup the original uses when walking ActivityThread records.
int engine_stub_slot_of_activity(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return 0;
  for (auto& slot : g_stub_activities) {
    if (!slot.used || !slot.ref)
      continue;
    jboolean same = env->IsSameObject(slot.ref, activity);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      continue;
    }
    if (same == JNI_TRUE)
      return slot.index;
  }
  return 0;
}

// Resolve the registry slot owning `token` (ActivityClientRecord.token), the
// original token-based lookup used when walking ActivityThread.mActivities.
int engine_stub_slot_of_token(JNIEnv* env, jobject token) {
  if (!env || !token)
    return 0;
  for (auto& slot : g_stub_activities) {
    if (!slot.used || !slot.ref)
      continue;
    if (!slot.token) {
      jobject local = read_activity_token(env, slot.ref);
      if (local) {
        slot.token = env->NewGlobalRef(local);
        env->DeleteLocalRef(local);
      }
    }
    if (!slot.token)
      continue;
    jboolean same = env->IsSameObject(slot.token, token);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      continue;
    }
    if (same == JNI_TRUE)
      return slot.index;
  }
  return 0;
}

jobject engine_stub_token_for_index(JNIEnv* env, int index) {
  if (!env || index < 1)
    return nullptr;
  for (auto& slot : g_stub_activities) {
    if (!slot.used || slot.index != index || !slot.ref)
      continue;
    if (!slot.token) {
      jobject local = read_activity_token(env, slot.ref);
      if (local) {
        slot.token = env->NewGlobalRef(local);
        env->DeleteLocalRef(local);
      }
    }
    return slot.token ? env->NewLocalRef(slot.token) : nullptr;
  }
  return nullptr;
}

bool engine_stub_host_registered(JNIEnv* env, jobject host) {
  if (!env || !host)
    return false;
  for (auto& slot : g_stub_activities) {
    if (slot.used && slot.ref &&
        env->IsSameObject(slot.ref, host) == JNI_TRUE)
      return true;
  }
  return false;
}

// Deliver a stub lifecycle event to the hosted target Activity.
// StubActivity.onResume()/onPause() call back into VApp.nativeExc(14).
// 0x19151c - resume delivery for the Activity slot.
void engine_stub_lifecycle_one(JNIEnv* env, jobject activity) {
  if (!env || !activity || g_stub_callback_depth > 0)
    return;
  target_host_on_resume(env, activity);
}

// 0x191c54 - pause delivery for the Activity slot.
void engine_stub_lifecycle_two(JNIEnv* env, jobject activity) {
  if (!env || !activity || g_stub_callback_depth > 0)
    return;
  target_host_on_pause(env, activity);
}

// 0x1bccf4 - WebView renderer sandbox process init.  Mirrors the original

}  // namespace desk
