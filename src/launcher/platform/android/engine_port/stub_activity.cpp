// VApp.nativeExc engine delegates and stub activity registry.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "service/process_slots.h"
#include <android/log.h>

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

// 0x1a4674 helper - read /proc/self/cmdline into `out`.
int engine_read_cmdline(char* out, size_t size) {
  if (!out || size < 2)
    return -1;
  return read_cmdline_raw(out, size);
}

// 0x27dadc - stub re-entry status flag (DAT_01460258) cleared on re-entry.
// Also gives the engine entry hook a stable observable state.
int g_stub_reentry_pending = 0;

namespace {
void set_lifecycle_current(int index);
int stub_register_activity(JNIEnv* env, jobject activity, int hint);
}

// 0x17dadc - stub re-entry post-processing.
void engine_stub_reentry() {
  g_stub_reentry_pending = 0;  // 0x27dadc: DAT_01460258 = 0
}

// Register the live StubActivity instance created by Android in this stub
// process.  The root slot number comes from the concrete stub class
// (StubActivityActN -> N); the base StubActivity falls back to the pending
// root slot or the monotonic registry.  This keeps the native Activity table
// authoritative for lifecycle/result/permission callbacks on the stub host.
bool engine_register_stub(JNIEnv* env, jobject activity) {
  int existing = stub_activity_index_from_instance(env, activity);
  if (existing > 0) {
    set_lifecycle_current(existing);
    return true;
  }
  int hint = 0;
  jclass obj_cls = env->GetObjectClass(activity);
  jclass class_cls = env->FindClass("java/lang/Class");
  if (obj_cls && class_cls) {
    jmethodID get_name =
        env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
    jstring name = get_name
                       ? static_cast<jstring>(
                             env->CallObjectMethod(obj_cls, get_name))
                       : nullptr;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      name = nullptr;
    }
    if (name) {
      const char* utf = env->GetStringUTFChars(name, nullptr);
      if (utf) {
        const char* mark = strstr(utf, "StubActivityAct");
        if (mark) {
          int value = atoi(mark + strlen("StubActivityAct"));
          if (value > 0 && value <= 10)
            hint = value;
        }
        env->ReleaseStringUTFChars(name, utf);
      } else {
        env->ExceptionClear();
      }
      env->DeleteLocalRef(name);
    }
    env->DeleteLocalRef(class_cls);
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
  int index = stub_register_activity(env, activity, hint);
  if (index <= 0)
    return false;
  set_lifecycle_current(index);
  return true;
}

static std::string pool_directory(JNIEnv* env, jobject app) {
  jobject dir = jni_call_object(env, app, "getNoBackupFilesDir", "()Ljava/io/File;");
  if (!dir) return {};
  jstring path = jni_call_string(env, dir, "getPath", "()Ljava/lang/String;");
  env->DeleteLocalRef(dir);
  if (!path) return {};
  const char* root = env->GetStringUTFChars(path, nullptr);
  std::string result = root ? root : "";
  if (root) env->ReleaseStringUTFChars(path, root);
  env->DeleteLocalRef(path);
  return result;
}

// 0x1a4830 -> 0x1a4334 -> 0x1a3050. The two strings are package and profile.
int allocate_activity_index(JNIEnv* env, const char* pkg, const char* profile) {
  auto app = zygote_current_application(env);
  if (!app) return 0;
  auto dir = pool_directory(env, app);
  env->DeleteLocalRef(app);
  return service::reserve_activity(dir, pkg, profile ? profile : "", false);
}

static jstring startup_package(JNIEnv* env, jobject app, const char* role) {
  const int slot = parse_stub_pid_from_cmdline();
  if (slot <= 0) return nullptr;
  auto dir = pool_directory(env, app);
  const bool activity = strcmp(role, "act") == 0;
  const bool receiver = strcmp(role, "rcv") == 0;
  auto package = activity ? service::claim_activity(dir, slot)
      : service::claim_startup(dir, slot, receiver ? service::Worker::receiver
                                                  : service::Worker::service);
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "nativeExc(1) %s slot=%d claimed=%d",
                      activity ? "activity" : receiver ? "receiver" : "service",
                      slot, int(!package.empty()));
  return package.empty() ? nullptr : env->NewStringUTF(package.c_str());
}

jobject engine_app_init(JNIEnv* env, jobject app) {
  if (!env || !app)
    return nullptr;
  {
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
  // The library and launcher have no guest. Scanning their private
  // directories here could select an unrelated installed application.
  // libvhost 0xb7a10 always returns null, including after successful setup.
  const char* role = stub_role_from_cmdline();
  if (strcmp(role, "host") == 0) return nullptr;
  if (!g_target_package[0] && (strcmp(role, "act") == 0 || strcmp(role, "svc") == 0 ||
                               strcmp(role, "rcv") == 0)) {
    // Only take the process lease here. APK paths and guest code still
    // require the separately validated private launch envelope.
    auto assigned = startup_package(env, app, role);
    if (assigned || env->ExceptionCheck()) return assigned;
  }
  if (!g_target_package[0]) {
    jobject intent = nullptr;
    if (current_launch_intent(env, &intent)) {
      engine_configure_from_intent(env, intent);
      env->DeleteLocalRef(intent);
    }
  }
  // The original getAppPkg query is scoped to the process. Until the
  // launcher supplies a target, a directory entry cannot identify this
  // worker. Leave it unarmed for configureTarget / nativeStubReentry.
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

// Original stub activity object table (0x256134 / 0x255940 / 0x255ad0):
// a growable vector with an initial capacity of 8 that doubles when full.
// Freed entries stay as holes and are reused by later registrations; the
// count is a high-water mark rather than a hard limit.
StubActivitySlot* g_stub_activities = nullptr;
int g_stub_activity_count = 0;
int g_stub_activity_capacity = 0;
pthread_mutex_t g_stub_activity_mutex = PTHREAD_MUTEX_INITIALIZER;
int g_stub_lifecycle_current = 0;
// Activity identity is owned here: root slots come from nativeAllocateActIdx
// (1..10) and every other hosted Activity receives a monotonic index from 16.
int g_next_activity_index = 16;

struct StubPermRequest {
  int activity_index;
  int request_code;
};
// Original request table (0x1580c0 / 0x157bf8): eight slots, matched by
// request_code, newest owner replaces an existing code, oldest evicted when
// full.  There is no secondary consumed table.
StubPermRequest g_stub_perm_requests[8] = {};
int g_stub_perm_count = 0;
pthread_mutex_t g_stub_perm_mutex = PTHREAD_MUTEX_INITIALIZER;

// --- g_stub_activities helpers (callers hold g_stub_activity_mutex) --------

StubActivitySlot* find_activity_slot_locked(int index) {
  if (index < 1)
    return nullptr;
  for (int i = 0; i < g_stub_activity_count; i++) {
    StubActivitySlot& slot = g_stub_activities[i];
    if (slot.used && slot.index == index)
      return &slot;
  }
  return nullptr;
}

int activity_index_of_object_locked(JNIEnv* env, jobject object) {
  for (int i = 0; i < g_stub_activity_count; i++) {
    const StubActivitySlot& slot = g_stub_activities[i];
    if (!slot.used || !slot.ref)
      continue;
    if (env->IsSameObject(slot.ref, object) == JNI_TRUE)
      return slot.index;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return 0;
    }
  }
  return 0;
}

void refresh_activity_token_locked(JNIEnv* env, StubActivitySlot& slot) {
  if (slot.token || !slot.ref)
    return;
  jobject local = read_activity_token(env, slot.ref);
  if (!local)
    return;
  slot.token = env->NewGlobalRef(local);
  env->DeleteLocalRef(local);
}

bool reserve_activity_capacity_locked(int needed) {
  if (needed <= g_stub_activity_capacity)
    return true;
  int capacity = g_stub_activity_capacity > 0 ? g_stub_activity_capacity : 8;
  while (capacity < needed) {
    if (capacity > 0x3fffffff) {
      capacity = needed;
      break;
    }
    capacity *= 2;
  }
  StubActivitySlot* grown = static_cast<StubActivitySlot*>(
      realloc(g_stub_activities,
              sizeof(StubActivitySlot) * static_cast<size_t>(capacity)));
  if (!grown)
    return false;
  memset(grown + g_stub_activity_capacity, 0,
         sizeof(StubActivitySlot) *
             static_cast<size_t>(capacity - g_stub_activity_capacity));
  g_stub_activities = grown;
  g_stub_activity_capacity = capacity;
  return true;
}

// Reuse the first freed hole; otherwise append past the high-water mark.
int alloc_activity_slot_locked() {
  for (int i = 0; i < g_stub_activity_count; i++)
    if (!g_stub_activities[i].used)
      return i;
  if (!reserve_activity_capacity_locked(g_stub_activity_count + 1))
    return -1;
  return g_stub_activity_count++;
}

void set_lifecycle_current(int index) {
  pthread_mutex_lock(&g_stub_activity_mutex);
  g_stub_lifecycle_current = index;
  pthread_mutex_unlock(&g_stub_activity_mutex);
}

int current_lifecycle_index() {
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = g_stub_lifecycle_current;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return index;
}

bool activity_slot_in_use_locked(int index) {
  for (int i = 0; i < g_stub_activity_count; i++) {
    const StubActivitySlot& slot = g_stub_activities[i];
    if (slot.used && slot.index == index)
      return true;
  }
  return false;
}

int allocate_next_activity_index_locked() {
  int candidate = g_next_activity_index > 15 ? g_next_activity_index : 16;
  while (candidate > 0 && activity_slot_in_use_locked(candidate))
    candidate++;
  if (candidate <= 0)
    candidate = 16;
  g_next_activity_index = candidate + 1;
  return candidate;
}

// Register (or re-bind) an Activity instance. The hint is the concrete
// StubActivityActN slot number parsed from the component class; the native
// table validates it and otherwise falls back to the next monotonic index.
// Returns the index actually owned by this instance.
int stub_register_activity(JNIEnv* env, jobject activity, int hint) {
  if (!env || !activity)
    return 0;
  jobject global = env->NewGlobalRef(activity);
  if (!global)
    return 0;
  jobject token_local = read_activity_token(env, activity);
  jobject token_global = token_local ? env->NewGlobalRef(token_local) : nullptr;
  if (token_local)
    env->DeleteLocalRef(token_local);

  pthread_mutex_lock(&g_stub_activity_mutex);
  // Repeated attach/register for the same live instance returns its existing
  // identity instead of allocating a second slot.
  for (int i = 0; i < g_stub_activity_count; i++) {
    StubActivitySlot& slot = g_stub_activities[i];
    if (!slot.used || !slot.ref)
      continue;
    if (env->IsSameObject(slot.ref, activity) == JNI_TRUE) {
      if (token_global && !slot.token) {
        slot.token = token_global;
        token_global = nullptr;
      }
      int index = slot.index;
      g_stub_lifecycle_current = index;
      pthread_mutex_unlock(&g_stub_activity_mutex);
      if (token_global)
        env->DeleteGlobalRef(token_global);
      env->DeleteGlobalRef(global);
      if (env->ExceptionCheck())
        env->ExceptionClear();
      return index;
    }
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      pthread_mutex_unlock(&g_stub_activity_mutex);
      if (token_global)
        env->DeleteGlobalRef(token_global);
      env->DeleteGlobalRef(global);
      return 0;
    }
  }

  int index = 0;
  if (hint > 0 && !activity_slot_in_use_locked(hint)) {
    index = hint;
  } else {
    index = allocate_next_activity_index_locked();
  }

  StubActivitySlot* slot = find_activity_slot_locked(index);
  if (slot) {
    // Replacing the object invalidates the old token even when the new
    // Activity does not expose mToken yet; it is refreshed lazily later.
    if (slot->ref)
      env->DeleteGlobalRef(slot->ref);
    if (slot->token)
      env->DeleteGlobalRef(slot->token);
    slot->token = token_global;
  } else {
    int target = alloc_activity_slot_locked();
    if (target < 0) {
      pthread_mutex_unlock(&g_stub_activity_mutex);
      if (token_global)
        env->DeleteGlobalRef(token_global);
      env->DeleteGlobalRef(global);
      return 0;
    }
    slot = &g_stub_activities[target];
    *slot = StubActivitySlot{};
    slot->used = true;
    slot->index = index;
    slot->token = token_global;
  }
  slot->ref = global;
  g_stub_lifecycle_current = index;
  if (index >= g_next_activity_index)
    g_next_activity_index = index + 1;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return index;
}
}  // namespace

// Resolve a live stub Activity instance to its unified index.  Only the
// explicit registry mapping is authoritative; an unregistered instance
// returns 0 instead of guessing slot 1 and overwriting an existing entry.
int stub_activity_index_from_instance(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return 0;
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = activity_index_of_object_locked(env, activity);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return index;
}

bool engine_select_stub(JNIEnv* env, jobject activity) {
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = activity_index_of_object_locked(env, activity);
  if (index > 0) g_stub_lifecycle_current = index;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return index > 0;
}

// Retire by object identity, never by a reusable ActN number. Remove pending
// requests before another host can acquire this slot. No guest calls in locks.
int engine_unregister_stub(JNIEnv* env, jobject activity) {
  StubActivitySlot retired{};
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = activity_index_of_object_locked(env, activity);
  if (auto* slot = find_activity_slot_locked(index)) {
    retired = *slot;
    *slot = {};
    if (g_stub_lifecycle_current == index) g_stub_lifecycle_current = 0;
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  if (retired.ref) env->DeleteGlobalRef(retired.ref);
  if (retired.token) env->DeleteGlobalRef(retired.token);
  return retired.index;
}

jobject engine_stub_find_activity(JNIEnv* env, int index);

// Re-entrancy latch for callbacks delivered into StubActivity: StubActivity
// calls back into VApp.nativeExc from onPause/onResume/onActivityResult/
// onRequestPermissionsResult, so the outer delivery must not recurse.
int g_stub_callback_depth = 0;

// The helper records a guest page index, not a reusable system stub number.
// Both result types consume the original eight-entry request table once.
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
  target_host_on_activity_result(env, index, request_code, result_code, data);
}

void engine_stub_permission_result(JNIEnv* env, int request_code,
                                   jobject permissions, jobject grants) {
  if (!env)
    return;
  int index = engine_stub_permission_index(request_code);
  if (index < 1)
    return;
  target_host_on_permission_result(env, index, request_code, permissions, grants);
}

// 0x18ad70 - current stub lifecycle index (0 = none bound).
int engine_stub_lifecycle_index() {
  return current_lifecycle_index();
}

// 0x1580c0 - record a pending request {activity_index, request_code}.  A code
// already present updates that entry's activity index in place; only a new
// code appends, evicting the oldest entry when the eight slots are full.
void engine_stub_permission_record(int activity_index, int request_code) {
  if (activity_index < 1)
    return;
  pthread_mutex_lock(&g_stub_perm_mutex);
  for (int i = 0; i < g_stub_perm_count; i++) {
    if (g_stub_perm_requests[i].request_code == request_code) {
      g_stub_perm_requests[i].activity_index = activity_index;
      pthread_mutex_unlock(&g_stub_perm_mutex);
      return;
    }
  }
  if (g_stub_perm_count >= 8) {
    for (int i = 1; i < g_stub_perm_count; i++)
      g_stub_perm_requests[i - 1] = g_stub_perm_requests[i];
    g_stub_perm_count = 7;
  }
  g_stub_perm_requests[g_stub_perm_count].activity_index = activity_index;
  g_stub_perm_requests[g_stub_perm_count].request_code = request_code;
  g_stub_perm_count++;
  pthread_mutex_unlock(&g_stub_perm_mutex);
}

// 0x157bf8 / 0x18adb0 - take the first entry matching request_code, remove it
// and return its activity index, or -1 when none exists.
int engine_stub_permission_index(int request_code) {
  pthread_mutex_lock(&g_stub_perm_mutex);
  for (int i = 0; i < g_stub_perm_count; i++) {
    if (g_stub_perm_requests[i].request_code == request_code) {
      const int index = g_stub_perm_requests[i].activity_index;
      for (int j = i; j + 1 < g_stub_perm_count; j++)
        g_stub_perm_requests[j] = g_stub_perm_requests[j + 1];
      g_stub_perm_count--;
      pthread_mutex_unlock(&g_stub_perm_mutex);
      return index;
    }
  }
  pthread_mutex_unlock(&g_stub_perm_mutex);
  return -1;
}

// Removing an internal navigation request must not consume a newer
// registration of the same code by a different page.
void engine_discard_page_request(int index, int request_code) {
  if (index < 1 || request_code < 0) return;
  pthread_mutex_lock(&g_stub_perm_mutex);
  for (int i = 0; i < g_stub_perm_count; ++i) {
    const auto& entry = g_stub_perm_requests[i];
    if (entry.activity_index != index || entry.request_code != request_code) continue;
    for (int j = i; j + 1 < g_stub_perm_count; ++j)
      g_stub_perm_requests[j] = g_stub_perm_requests[j + 1];
    --g_stub_perm_count;
    break;
  }
  pthread_mutex_unlock(&g_stub_perm_mutex);
}

void engine_retire_page_requests(int index) {
  if (index < 1) return;
  pthread_mutex_lock(&g_stub_perm_mutex);
  int kept = 0;
  for (int n = 0; n < g_stub_perm_count; ++n)
    if (g_stub_perm_requests[n].activity_index != index)
      g_stub_perm_requests[kept++] = g_stub_perm_requests[n];
  g_stub_perm_count = kept;
  pthread_mutex_unlock(&g_stub_perm_mutex);
}

// 0x158c30 - resolve a stub activity object by index.
jobject engine_stub_find_activity(JNIEnv* env, int index) {
  if (!env || index < 1)
    return nullptr;
  pthread_mutex_lock(&g_stub_activity_mutex);
  StubActivitySlot* slot = find_activity_slot_locked(index);
  jobject local = slot && slot->ref ? env->NewLocalRef(slot->ref) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    local = nullptr;
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return local;
}

// Maps a live StubActivity instance back to its registry slot, mirroring the
// token-aware lookup the original uses when walking ActivityThread records.
int engine_stub_slot_of_activity(JNIEnv* env, jobject activity) {
  if (!env || !activity)
    return 0;
  pthread_mutex_lock(&g_stub_activity_mutex);
  int slot = activity_index_of_object_locked(env, activity);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return slot;
}

// Resolve the registry slot owning `token` (ActivityClientRecord.token), the
// original token-based lookup used when walking ActivityThread.mActivities.
int engine_stub_slot_of_token(JNIEnv* env, jobject token) {
  if (!env || !token)
    return 0;
  pthread_mutex_lock(&g_stub_activity_mutex);
  int found = 0;
  for (int i = 0; i < g_stub_activity_count; i++) {
    StubActivitySlot& slot = g_stub_activities[i];
    if (!slot.used || !slot.ref)
      continue;
    refresh_activity_token_locked(env, slot);
    if (!slot.token)
      continue;
    jboolean same = env->IsSameObject(slot.token, token);
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      continue;
    }
    if (same == JNI_TRUE) {
      found = slot.index;
      break;
    }
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return found;
}

jobject engine_stub_token_for_index(JNIEnv* env, int index) {
  if (!env || index < 1)
    return nullptr;
  pthread_mutex_lock(&g_stub_activity_mutex);
  StubActivitySlot* slot = find_activity_slot_locked(index);
  if (slot)
    refresh_activity_token_locked(env, *slot);
  jobject local = slot && slot->token ? env->NewLocalRef(slot->token) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    local = nullptr;
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return local;
}

bool engine_stub_host_registered(JNIEnv* env, jobject host) {
  if (!env || !host)
    return false;
  pthread_mutex_lock(&g_stub_activity_mutex);
  bool found = activity_index_of_object_locked(env, host) > 0;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return found;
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
