// VApp.nativeExc engine delegates and stub activity registry.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "vapp_native.h"
#include "binder_identity.h"
#include "service/process_slots.h"
#include "host/activity_owners.h"
#include "host/transaction.h"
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

// 0x2a2d04: Context.getFilesDir().getAbsolutePath() is the directory that
// contains pool.ipc.
static bool application_files_dir(JNIEnv* env, jobject app, char* out, size_t size) {
  if (!out || size < 2) return false;
  out[0] = '\0';
  jobject dir = jni_call_object(env, app, "getFilesDir", "()Ljava/io/File;");
  if (!dir) return false;
  jstring path = jni_call_string(env, dir, "getAbsolutePath", "()Ljava/lang/String;");
  env->DeleteLocalRef(dir);
  if (!path) return false;
  const bool copied = jni_copy_string(env, path, out, size);
  env->DeleteLocalRef(path);
  return copied && out[0] != '\0';
}

static std::string pool_directory(JNIEnv* env, jobject app) {
  char dir[600] = {};
  return application_files_dir(env, app, dir, sizeof(dir)) ? std::string(dir) : std::string();
}

// 0x1a4830 -> 0x1a4334 -> 0x1a3050. The two strings are package and profile.
int allocate_activity_index(JNIEnv* env, const char* pkg, const char* profile) {
  auto app = zygote_current_application(env);
  if (!app) return 0;
  auto dir = pool_directory(env, app);
  env->DeleteLocalRef(app);
  return service::reserve_activity(dir, pkg, profile ? profile : "", false);
}

static void register_panel(JNIEnv* env, jobject app, const std::string& package, int slot) {
  auto rows = service::startup_receivers(env, app, package, slot);
  service::stage_registrations(host::register_process_receivers(env, app, slot, "act", std::move(rows)));
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_confirmActivitySlot(JNIEnv* env, jclass, jstring root,
                                                      jint slot, jstring package, jstring profile,
                                                      jstring session, jboolean panel) {
  std::string late_package;
  if (!service::confirm_activity(env, root, slot, package, profile, session, panel, late_package))
    return false;
  // Task restoration has no fresh reservation at NC1. Only a newly
  // acquired, validated panel needs registration. All pool locks are gone.
  if (!late_package.empty()) {
    auto app = zygote_current_application(env);
    if (!app) return false;
    register_panel(env, app, late_package, slot);
    env->DeleteLocalRef(app);
  }
  return !env->ExceptionCheck();
}

void service::register_worker(JNIEnv* env, jobject app, int slot, Worker role, WorkerStartup startup) {
  if (!app) app = zygote_current_application(env);
  if (!app) return;
  startup_receivers(env, app, startup.package, 0, startup.session.c_str());
  const bool receiver = role == Worker::receiver;
  auto registered = host::register_process_receivers(env, app, slot, receiver ? "rcv" : "svc",
                                                      std::move(startup.rows));
  if (!receiver) stage_registrations(std::move(registered));
}

static jstring startup_package(JNIEnv* env, jobject app, const char* role) {
  const int slot = parse_stub_pid_from_cmdline();
  if (slot <= 0) return nullptr;
  auto dir = pool_directory(env, app);
  const bool activity = strcmp(role, "act") == 0;
  const bool receiver = strcmp(role, "rcv") == 0;
  std::string package;
  if (activity) {
    package = service::claim_activity(dir, slot);
    if (!package.empty()) register_panel(env, app, package, slot);
  } else {
    const auto worker = receiver ? service::Worker::receiver : service::Worker::service;
    auto startup = service::claim_startup(dir, slot, worker);
    package = startup.package;
    if (!package.empty()) service::register_worker(env, app, slot, worker, std::move(startup));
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

static bool worker_pool_dir(JNIEnv* env, jobject app, char* out, size_t size) {
  return application_files_dir(env, app, out, size);
}

// 0x2e0a5c: install the native hook groups in the original order.
bool install_engine_hooks(JNIEnv* env, jobject app, const char* role, int slot,
                          const char* guest) {
  (void)slot;
  // 0x2e0a5c runs for every non-host process, even before a slot record or
  // target package is known (for example the :stub1 fixture process).
  bool ok = host::install_hook_groups(env, app, role, guest ? guest : "");
  if (env->ExceptionCheck()) env->ExceptionClear();
  return ok;
}

jobject engine_app_init(JNIEnv* env, jobject app) {
  // 0x2a6728: NC1 mirrors the original non-host call chain.
  if (!env || !app)
    return nullptr;
  // 0x2a70bc / 0x2a1764 / 0x2a6198 / 0x2a724c: cache method ids, retain the
  // Application, probe :wvr, then read Context.getDataDir().
  cache_application_global(env, app);  // 0x2a1764
  (void)is_wvr_process();               // 0x2a6198
  initialize_application_paths(env, app);  // 0x2a70bc / 0x2a724c
  const int slot = engine_native_slot();    // 0x2a66b4 / 0x2a632c
  if (is_host_process()) {
    // 0x2a5ffc host branch: 0x2ab9b8 / 0x2a5620 only register the native
    // service Binder and remember <dataDir>/files/pool.ipc.
    ensure_native_service();             // 0x2ab9b8
    if (g_data_dir[0]) {
      char pool[sizeof(g_data_dir) + 32] = {};
      snprintf(pool, sizeof(pool), "%s/files/pool.ipc", g_data_dir);
      remember_pool_path(pool);          // 0x2a5620
    }
    return nullptr;
  }

  // 0x23bfd8 / 0x23c1b4: rewrite loaded .so names to the installed layout
  // before any slot record is examined.
  alias_loaded_libraries();

  const char* role = engine_native_role();  // 0x2a66f8 / 0x2a6588

  // 0x2a3b50 .. 0x2a3e70: read the claimed slot record (proc name, target
  // service class, profile, guest package). The record is already written by
  // the launcher before the stub process starts.
  service::SlotRecord record{};
  char pool_dir[600] = {};
  if (slot > 0 && worker_pool_dir(env, app, pool_dir, sizeof(pool_dir)) &&
      service::query_slot_record(pool_dir, slot, role, record)) {
    if (record.process[0]) snprintf(g_slot_process, sizeof(g_slot_process), "%s", record.process);
    if (record.target[0]) snprintf(g_slot_target, sizeof(g_slot_target), "%s", record.target);
    if (record.profile[0])
      snprintf(g_target_profile, sizeof(g_target_profile), "%s", record.profile);
    if (record.package[0]) {
      snprintf(g_target_package, sizeof(g_target_package), "%s", record.package);
      refresh_target_paths();
      ensure_dir(g_data_dir);
      ensure_dir(g_engine_root);
      // 0x29a7e8 / 0x29c138: parse AndroidManifest.xml for the Application
      // class, falling back to android.app.Application.
      char app_class[sizeof(g_app_class)] = {};
      if (apex_manifest_application_attr(g_target_apk, "name", app_class, sizeof(app_class)) &&
          app_class[0]) {
        if (app_class[0] == '.')
          snprintf(g_app_class, sizeof(g_app_class), "%s%s", g_target_package, app_class);
        else
          snprintf(g_app_class, sizeof(g_app_class), "%s", app_class);
      } else {
        snprintf(g_app_class, sizeof(g_app_class), "android.app.Application");
      }
    }
  }

  // 0x2a5e04("app_init", 30000).
  wait_app_init("app_init", 30000);

  // 0x17f4ac: apply the target device profile, then 0x19446c: display pass.
  target_profile_apply(env, app);
  if (env->ExceptionCheck()) env->ExceptionClear();
  target_profile_apply_display(env, app);
  if (env->ExceptionCheck()) env->ExceptionClear();

  // 0x2e0a5c: install the hook groups after both profile passes. A panel
  // activity process publishes its guest identity only when the stub
  // Activity claims its reservation and configures the target; worker
  // processes publish directly from the claimed slot record.
  install_engine_hooks(env, app, role, slot,
                       strcmp(role, "act") == 0 ? "" : g_target_package);

  if (slot > 0) {
    // 0x2af380 / 0x283e68 run only for a slot whose process-name field is
    // non-empty (0x2a3b50 getProcName copied into the local name buffer).
    if (g_slot_process[0]) {
      auto assigned = startup_package(env, app, role);
      if (assigned) env->DeleteLocalRef(assigned);
      if (env->ExceptionCheck()) env->ExceptionClear();
      if (strcmp(role, "svc") == 0 || strcmp(role, "rcv") == 0)
        observe_worker(env, app);
    }
    // 0x2a40d0(role, ":<role>stub<slot>"): 5s liveness thread.
    char suffix[32] = {};
    snprintf(suffix, sizeof(suffix), ":%sstub%d", role, slot);
    start_worker_heartbeat(role, suffix, pool_dir, slot);
  }
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  if (!g_target_package[0]) return env->NewStringUTF("");
  return env->NewStringUTF(g_target_package);
}

// libvhost 0x1b7a10: unlike libnative this entry never reads a slot record
// or publishes a target package. It prepares the data directory, then in the
// host main process registers com.vdesk.INativeService and remembers
// <dataDir>/files/pool.ipc. It always returns null.
jobject engine_vhost_app_init(JNIEnv* env, jobject app) {
  if (!env || !app)
    return nullptr;
  cache_application_global(env, app);     // 0x1b4a3c
  initialize_application_paths(env, app); // 0x1b7b30 / 0x1b7cc0
  if (is_host_process()) {                // 0x1b7448
    ensure_native_service();              // 0x1ba7b8
    if (g_data_dir[0]) {
      char pool[sizeof(g_data_dir) + 32] = {};
      snprintf(pool, sizeof(pool), "%s/files/pool.ipc", g_data_dir);
      remember_pool_path(pool);           // 0x1b6e60
    }
  }
  return nullptr;
}

namespace {
struct StubActivitySlot {
  bool bound;    // guest attached, may be waiting for host recreation
  jobject ref;   // global ref to the StubActivity instance
  AIBinder* token;  // one strong reference until the slot is released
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
// --- g_stub_activities helpers (callers hold g_stub_activity_mutex) --------

StubActivitySlot* find_activity_slot_locked(int index) {
  if (index < 1 || index > g_stub_activity_count) return nullptr;
  auto* slot = &g_stub_activities[index - 1];
  return slot->token ? slot : nullptr;
}

int token_index_locked(AIBinder* token) {
  if (!token) return 0;
  for (int i = 0; i < g_stub_activity_count; ++i) {
    auto stored = g_stub_activities[i].token;
    if (stored == token) return i + 1;
  }
  return 0;
}

int activity_index_of_object_locked(JNIEnv* env, jobject object) {
  for (int i = 0; i < g_stub_activity_count; i++) {
    const StubActivitySlot& slot = g_stub_activities[i];
    if (!slot.ref)
      continue;
    if (env->IsSameObject(slot.ref, object) == JNI_TRUE)
      return i + 1;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return 0;
    }
  }
  return 0;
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
    if (!g_stub_activities[i].token)
      return i;
  if (!reserve_activity_capacity_locked(g_stub_activity_count + 1))
    return -1;
  return g_stub_activity_count++;
}

StubActivitySlot* bound_slot_locked(int index) {
  auto* slot = find_activity_slot_locked(index);
  return slot && slot->bound && slot->ref ? slot : nullptr;
}
}  // namespace

// 0x291c1c -> 0x29493c: read Activity.mToken (DAT_00358ab8) for the stub
// lifecycle transaction. Returns a local reference, or null when the field or
// value is absent.
jobject engine_stub_activity_token(JNIEnv* env, jobject activity) {
  return read_activity_token(env, activity);
}

// ELF 0x155940 uses the first free token position, one-based. ActN names
// select manifest components and do not participate in this lookup.
static bool register_stub(JNIEnv* env, jobject activity) {
  auto token = read_activity_token(env, activity);
  if (!token) return false;
  auto saved = pin_binder(env, token);
  env->DeleteLocalRef(token);
  if (!saved) return false;
  auto global = env->NewGlobalRef(activity);
  if (!global) return false;
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = token_index_locked(saved.get());
  auto* slot = find_activity_slot_locked(index);
  bool ok = false;
  if (slot) {
    // Only a detached host can hand its token to a different instance.
    if (!slot->ref) {
      slot->ref = global;
      global = nullptr;
      ok = true;
    } else {
      ok = env->IsSameObject(slot->ref, activity);
    }
  } else if (!activity_index_of_object_locked(env, activity)) {
    int pos = alloc_activity_slot_locked();
    if (pos >= 0) {
      g_stub_activities[pos] = {false, global, saved.release()};
      global = nullptr;
      ok = true;
    }
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  if (global) env->DeleteGlobalRef(global);
  return ok;
}

// Main looper only. A matching publication is consumed before entering
// guest code, so a nested launch cannot inherit the outer completion.
bool engine_dispatch_activity(JNIEnv* env, jobject stub) {
  if (!stub || !g_vapp.reentry_active || g_vapp.reentry_flag) return false;
  auto type = env->FindClass("com/sanbuff/stub/StubActivity");
  auto owner = type ? env->GetStaticFieldID(type, "sInstance", "Lcom/sanbuff/stub/StubActivity;") : nullptr;
  if (!owner) return false;
  auto published = [&] {
    auto current = env->GetStaticObjectField(type, owner);
    return current && !env->ExceptionCheck() && env->IsSameObject(current, stub);
  };
  if (!published()) return false;
  jobject intent = nullptr;
  if (!current_launch_intent(env, &intent)) return false;
  g_vapp.reentry_flag = 1;
  g_vapp.reentry_active = 0;
  if (!register_stub(env, stub)) return false;
  if (!target_host_launch(env, stub, intent)) {
    engine_unregister_stub(env, stub);
    return false;
  }
  if (!engine_select_stub(env, stub)) return false;
  // 0x198a44 -> 0x17dab8 -> 0x17d94c. A newer window owns its own timer.
  if (published()) {
    auto hide = env->GetStaticMethodID(type, "engineHideLater", "(J)V");
    if (hide) env->CallStaticVoidMethod(type, hide, jlong{300});
  }
  if (env->ExceptionCheck()) jni_clear(env);
  return true;
}

bool engine_bind_activity(JNIEnv* env, jobject activity, jobject token, int index) {
  auto binder = pin_binder(env, token);
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = find_activity_slot_locked(index);
  bool match = slot && slot->ref && env->IsSameObject(slot->ref, activity) &&
               slot->token == binder.get();
  if (match) {
    slot->bound = true;
    host::activity_owners.rebind(index, slot->token);
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return match;
}

void engine_retire_activity(JNIEnv* env, jobject activity, jobject token, int index) {
  BinderRef released;
  auto binder = pin_binder(env, token);
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = find_activity_slot_locked(index);
  if (slot && slot->token == binder.get() &&
      (!slot->ref || env->IsSameObject(slot->ref, activity))) {
    host::activity_owners.retire(index);
    slot->bound = false;
    if (!slot->ref) {
      released.reset(slot->token);
      *slot = {};
    }
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
}

static jint JNICALL slot_for_token(JNIEnv* env, jclass, jobject token) {
  auto binder = pin_binder(env, token);
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = token_index_locked(binder.get());
  if (!bound_slot_locked(index)) index = 0;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return index;
}

static jobject JNICALL resolve_launch_host(JNIEnv* env, jclass, jint index) {
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = bound_slot_locked(index);
  jobject host = slot ? env->NewLocalRef(slot->ref) : nullptr;
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return host;
}

static bool matches_name(JNIEnv* env, jstring name, const char* expected) {
  if (!name) return false;
  const char* text = env->GetStringUTFChars(name, nullptr);
  if (!text) return false;
  const bool equal = strcmp(text, expected) == 0;
  env->ReleaseStringUTFChars(name, text);
  return equal;
}

// Main looper only. The reference checks modes 2/3 or SINGLE_TOP before
// dispatching the original Intent to the current owner (ELF 0x18c324).
static jboolean JNICALL reuse_top(JNIEnv* env, jclass, jobject token, jint slot,
                                 jstring pkg, jstring cls, jboolean single_top, jobject intent) {
  if (!intent || slot <= 0 || host::activity_owners.current() != slot) return false;
  auto* state = host::activity_owner(slot, nullptr);
  if (!state || !state->started || !state->resumed ||
      (!single_top && state->launch_mode != 2 && state->launch_mode != 3) ||
      !same_binder(env, state->token, token) ||
      !matches_name(env, pkg, state->pkg) || !matches_name(env, cls, state->cls)) return false;
  return host::schedule_new_intent(env, state, intent);
}

// Record before forwarding, as in 0x1c6204. The system may return a
// negative start status or throw. Do not resurrect a consumed request.
static jobject JNICALL forward_launch(JNIEnv* env, jclass, jobject system, jobject method,
                                      jobjectArray args, jobject token, jint index, jint request) {
  auto cls = env->GetObjectClass(method);
  if (!cls) return nullptr;
  auto invoke = env->GetMethodID(cls, "invoke",
      "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
  if (!invoke) return nullptr;
  auto integer = env->FindClass("java/lang/Integer");
  if (!integer) return nullptr;
  auto value = env->GetMethodID(integer, "intValue", "()I");
  if (!value) return nullptr;
  auto binder = pin_binder(env, token);
  if (env->ExceptionCheck()) return nullptr;
  // The host may have been recreated while the Intent was being packed.
  pthread_mutex_lock(&g_stub_activity_mutex);
  auto* slot = bound_slot_locked(index);
  if (!slot || slot->token != binder.get()) {
    pthread_mutex_unlock(&g_stub_activity_mutex);
    auto error = env->FindClass("java/lang/IllegalStateException");
    if (error) env->ThrowNew(error, "Activity no longer owns the launch token");
    return nullptr;
  }
  const auto change = host::activity_owners.begin(index, request);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  auto result = env->CallObjectMethod(method, invoke, system, args);
  bool failed = env->ExceptionCheck() || !result || env->CallIntMethod(result, value) < 0;
  pthread_mutex_lock(&g_stub_activity_mutex);
  host::activity_owners.finish(change, failed);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return result;
}

bool host::install_activity_launch(JNIEnv* env, jclass cls) {
  // StubActivity.onCreate serializes launch on the main looper. The host
  // class and task manager live for the process, including guest recreation.
  // A guest may install a forwarding delegate above us after the first page.
  static bool installed = false;
  if (!cls) return false;
  if (installed) return true;
  JNINativeMethod methods[] = {
      {const_cast<char*>("slotForToken"), const_cast<char*>("(Landroid/os/IBinder;)I"),
       reinterpret_cast<void*>(slot_for_token)},
      {const_cast<char*>("resolveHost"), const_cast<char*>("(I)Landroid/app/Activity;"),
       reinterpret_cast<void*>(resolve_launch_host)},
      {const_cast<char*>("reuseTop"), const_cast<char*>(
          "(Landroid/os/IBinder;ILjava/lang/String;Ljava/lang/String;ZLandroid/content/Intent;)Z"),
       reinterpret_cast<void*>(reuse_top)},
      {const_cast<char*>("forward"), const_cast<char*>(
          "(Ljava/lang/Object;Ljava/lang/reflect/Method;[Ljava/lang/Object;Landroid/os/IBinder;II)Ljava/lang/Object;"),
       reinterpret_cast<void*>(forward_launch)}};
  if (env->RegisterNatives(cls, methods, sizeof(methods) / sizeof(methods[0])) != JNI_OK) return false;
  auto install = env->GetStaticMethodID(cls, "install", "()V");
  if (!install) return false;
  env->CallStaticVoidMethod(cls, install);
  if (env->ExceptionCheck()) return false;
  installed = true;
  return true;
}

bool engine_select_stub(JNIEnv* env, jobject activity) {
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = activity_index_of_object_locked(env, activity);
  bool selected = bound_slot_locked(index) != nullptr;
  if (selected) host::activity_owners.select(index);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return selected;
}

// Reserve a bound token through teardown or configuration recreation.
// Retirement removes requests before making the hole available for reuse.
int engine_unregister_stub(JNIEnv* env, jobject activity, bool preserve_requests) {
  BinderRef released;
  jobject detached = nullptr;
  pthread_mutex_lock(&g_stub_activity_mutex);
  int index = activity_index_of_object_locked(env, activity);
  if (auto* slot = find_activity_slot_locked(index)) {
    detached = slot->ref;
    slot->ref = nullptr;
    host::activity_owners.detach(index, preserve_requests && slot->bound ? slot->token : nullptr);
    if (!slot->bound) {
      released.reset(slot->token);
      *slot = {};
    }
  }
  pthread_mutex_unlock(&g_stub_activity_mutex);
  if (detached) env->DeleteGlobalRef(detached);
  return index;
}

// Both result types consume the original eight-entry request table once.
void engine_stub_activity_result(JNIEnv* env, int request_code,
                                 int result_code, jobject data) {
  if (!env)
    return;
  const int index = host::activity_owners.take(request_code);
  if (index > 0)
    target_host_on_activity_result(env, index, request_code, result_code, data);
}

void engine_stub_permission_result(JNIEnv* env, int request_code,
                                   jobject permissions, jobject grants) {
  if (!env)
    return;
  const int index = host::activity_owners.take(request_code);
  if (index < 1)
    return;
  target_host_on_permission_result(env, index, request_code, permissions, grants);
}

int engine_current_stub_slot() {
  return host::activity_owners.current();
}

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
  auto binder = pin_binder(env, token);
  pthread_mutex_lock(&g_stub_activity_mutex);
  int found = token_index_locked(binder.get());
  pthread_mutex_unlock(&g_stub_activity_mutex);
  return found;
}

jobject engine_stub_token_for_index(JNIEnv* env, int index) {
  if (!env || index < 1)
    return nullptr;
  pthread_mutex_lock(&g_stub_activity_mutex);
  StubActivitySlot* slot = find_activity_slot_locked(index);
  AIBinder* token = slot ? slot->token : nullptr;
  if (token) AIBinder_incStrong(token);
  pthread_mutex_unlock(&g_stub_activity_mutex);
  BinderRef pinned(token);
  return pinned ? AIBinder_toJavaBinder(env, pinned.get()) : nullptr;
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
