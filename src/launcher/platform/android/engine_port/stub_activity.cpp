// VApp.nativeExc engine delegates and stub activity registry.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "service/process_slots.h"
#include "host/activity_requests.h"
#include "host/attach.h"
#include <android/log.h>
#include "host/receiver.h"
#include <utility>
#include "host/context.h"

namespace desk {

// ===========================================================================
// VApp.nativeExc engine delegates
// ===========================================================================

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
  service::ReceiverRows rows;
  auto package = activity ? service::claim_activity(dir, slot)
      : service::claim_startup(dir, slot, receiver ? service::Worker::receiver
                                                  : service::Worker::service, rows);
  if (!package.empty()) {
    auto primary = service::startup_receivers(env, app, package, activity ? slot : 0);
    if (activity) rows = std::move(primary);
    host::register_process_receivers(env, app, slot, role, std::move(rows));
  }
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "nativeExc(1) %s slot=%d claimed=%d",
                      activity ? "activity" : receiver ? "receiver" : "service",
                      slot, int(!package.empty()));
  return package.empty() ? nullptr : env->NewStringUTF(package.c_str());
}

static void observe_worker(JNIEnv* env, jobject app) {
  auto observer = env->FindClass("com/xrdroid/venture/XrActivityManager");
  auto install = observer ? env->GetStaticMethodID(
      observer, "observeWorker", "(Landroid/app/Application;)Z") : nullptr;
  bool ready = install && env->CallStaticBooleanMethod(observer, install, app);
  if (observer) env->DeleteLocalRef(observer);
  __android_log_print(ready ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "XrGame",
                      "nativeExc(1) worker publication observer=%d", int(ready));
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
  if (strcmp(role, "wvr") != 0) {
    static const bool published = host::publish_package_manager(env, app);
    if (env->ExceptionCheck()) env->ExceptionClear();
    __android_log_print(published ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, "XrGame",
                        "nativeExc(1) package manager verified=%d", int(published));
  }
  if (strcmp(role, "svc") == 0 || strcmp(role, "rcv") == 0) {
    observe_worker(env, app);
    if (env->ExceptionCheck()) return nullptr;
  }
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
  int page;  // Monotonic guest identity, distinct from the reusable stub slot.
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
    slot->page = 0;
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

bool engine_bind_launch_page(JNIEnv* env, jobject activity, int page) {
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = find_activity_slot_locked(activity_index_of_object_locked(env, activity));
  if (slot) slot->page = page;
  bool bound = slot != nullptr;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return bound;
}

static jint JNICALL page_for_token(JNIEnv* env, jclass, jobject token) {
  if (!token) return 0;
  int page = 0;
  pthread_mutex_lock(&g_stub_activity_mutex);
  for (int i = 0; i < g_stub_activity_count; ++i) {
    const auto& slot = g_stub_activities[i];
    if (slot.used && slot.page && slot.token && env->IsSameObject(slot.token, token)) {
      page = slot.page;
      break;
    }
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return page;
}

static StubActivitySlot* launch_page_locked(int page) {
  if (page <= 0) return nullptr;
  for (int i = 0; i < g_stub_activity_count; ++i) {
    auto& slot = g_stub_activities[i];
    if (slot.used && slot.page == page && slot.ref) return &slot;
  }
  return nullptr;
}

static jobject JNICALL resolve_launch_host(JNIEnv* env, jclass, jint page) {
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = launch_page_locked(page);
  jobject host = slot ? env->NewLocalRef(slot->ref) : nullptr;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return host;
}

// Record before forwarding, as in 0x1c6204. The system may return a
// negative start status or throw. Do not resurrect a consumed generation.
static jobject JNICALL forward_launch(JNIEnv* env, jclass, jobject system, jobject method,
                                      jobjectArray args, jobject token, jint page, jint request) {
  auto cls = env->GetObjectClass(method);
  if (!cls) return nullptr;
  auto invoke = env->GetMethodID(cls, "invoke",
      "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
  if (!invoke) return nullptr;
  auto integer = env->FindClass("java/lang/Integer");
  if (!integer) return nullptr;
  auto value = env->GetMethodID(integer, "intValue", "()I");
  if (!value) return nullptr;
  // The host may have been recreated while the Intent was being packed.
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = launch_page_locked(page);
  if (!slot || !env->IsSameObject(slot->token, token)) {
    pthread_mutex_unlock(&g_stub_activity_mutex);
    auto error = env->FindClass("java/lang/IllegalStateException");
    if (error) env->ThrowNew(error, "Activity no longer owns the launch token");
    return nullptr;
  }
  host::ActivityRequests::Change change;
  host::activity_requests.begin(change, page, request);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  auto result = env->CallObjectMethod(method, invoke, system, args);
  bool failed = env->ExceptionCheck() || !result || env->CallIntMethod(result, value) < 0;
  pthread_mutex_lock(&g_stub_activity_mutex);
  bool owner_live = failed && launch_page_locked(change.displaced.owner);
  host::activity_requests.finish(change, failed, owner_live);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return result;
}

bool host::install_activity_launch(JNIEnv* env, jclass cls) {
  JNINativeMethod methods[] = {
      {const_cast<char*>("pageForToken"), const_cast<char*>("(Landroid/os/IBinder;)I"),
       reinterpret_cast<void*>(page_for_token)},
      {const_cast<char*>("resolveHost"), const_cast<char*>("(I)Landroid/app/Activity;"),
       reinterpret_cast<void*>(resolve_launch_host)},
      {const_cast<char*>("forward"), const_cast<char*>(
          "(Ljava/lang/Object;Ljava/lang/reflect/Method;[Ljava/lang/Object;Landroid/os/IBinder;II)Ljava/lang/Object;"),
       reinterpret_cast<void*>(forward_launch)}};
  if (!cls || env->RegisterNatives(cls, methods, 3) != JNI_OK) return false;
  auto install = env->GetStaticMethodID(cls, "install", "()V");
  if (!install) return false;
  env->CallStaticVoidMethod(cls, install);
  return !env->ExceptionCheck();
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

// The helper records a guest page index, not a reusable system stub number.
// Both result types consume the original eight-entry request table once.
void engine_stub_activity_result(JNIEnv* env, int request_code,
                                 int result_code, jobject data) {
  if (!env)
    return;
  const int index = host::activity_requests.take(request_code);
  if (index > 0)
    target_host_on_activity_result(env, index, request_code, result_code, data);
}

void engine_stub_permission_result(JNIEnv* env, int request_code,
                                   jobject permissions, jobject grants) {
  if (!env)
    return;
  const int index = host::activity_requests.take(request_code);
  if (index < 1)
    return;
  target_host_on_permission_result(env, index, request_code, permissions, grants);
}

// 0x18ad70 - current stub lifecycle index (0 = none bound).
int engine_stub_lifecycle_index() {
  return current_lifecycle_index();
}

void engine_retire_page_requests(int index) {
  host::activity_requests.retire(index);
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

}  // namespace desk
