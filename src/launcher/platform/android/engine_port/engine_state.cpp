// Shared engine state, JNI/path helpers and target launch configuration.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "library_path.h"
#include "xr_guest_dirs.h"
#include <mutex>
#include <optional>

namespace desk {

int32_t g_engine_armed = 0;  // 0x16c7478 (shared with vapp_jni.cpp)
void property_bridge_publish_pid(int pid);

// DecoderSlot / CaptureDecoder / FeedOutput are declared in capture_parser.h
// (shared with capture_parser.cpp and capture_jni.cpp).

// JNI references cached by the host attach stage (0x357b48 / 0x3585d8):
// java.lang.Integer and Integer.valueOf(int) for NC_STUB_SVC_ARGS.
jclass g_svc_args_class = nullptr;
jmethodID g_svc_args_method = nullptr;

// Sandbox path/package state populated by engine_app_init (0x2a6728) and
// engine_renderer_bind (0x2bbff4).  These correspond to the globals
// DAT_017cae44 (target package), DAT_017caf44 (target APK), DAT_017cb344
// (target lib dir) and DAT_017cb544 (application class) in libnative.
char g_data_dir[512] = {};
char g_host_package[256] = {};
char g_host_data_dir[512] = {};
char g_engine_root[600] = {};  // <dataDir>/virtual[/<profile>]
char g_target_package[256] = {};
char g_target_profile[128] = {};
char g_target_apk[1024] = {};
char g_target_lib[700] = {};
char g_app_class[256] = "android.app.Application";
// 0x2958cc: target service class cached from the slot record (getTarget). The
// original copies the string into a 0x200-byte global (DAT_017ca784). The
// getProcName() buffer (0x2952b4) is 0x100 bytes.
char g_slot_target[512] = {};
// 0x2952b4: process name cached from the slot record (getProcName).
char g_slot_process[256] = {};
jobject g_agent_controller = nullptr;
namespace {
std::mutex g_app_ref_mutex;
jobject g_app_global = nullptr;
}  // namespace

// True once TARGET_APK / TARGET_NATIVE_DIR / TARGET_APP_CLASS were supplied by
// the launch Intent (0x197b0c).  Explicit values are not overwritten by the
// directory-scan fallback or by recomputed default paths.
bool g_target_apk_explicit = false;
bool g_target_app_class_explicit = false;

// ---------------------------------------------------------------------------
// JNI helpers for the engine init / zygote / renderer / stub paths
// ---------------------------------------------------------------------------
void jni_clear(JNIEnv* env) {
  if (env && env->ExceptionCheck())
    env->ExceptionClear();
}

bool jni_copy_string(JNIEnv* env, jstring str, char* out, size_t size) {
  if (!out || size == 0)
    return false;
  out[0] = 0;
  if (!env || !str)
    return false;
  const char* utf = env->GetStringUTFChars(str, nullptr);
  if (!utf) {
    jni_clear(env);
    return false;
  }
  snprintf(out, size, "%s", utf);
  env->ReleaseStringUTFChars(str, utf);
  return true;
}

// Call an instance method returning an object; deletes the temporary class ref.
jobject jni_call_object(JNIEnv* env, jobject obj, const char* name,
                        const char* sig, jvalue* args) {
  if (!env || !obj)
    return nullptr;
  jclass cls = env->GetObjectClass(obj);
  if (!cls) {
    jni_clear(env);
    return nullptr;
  }
  jmethodID mid = env->GetMethodID(cls, name, sig);
  jobject result = nullptr;
  if (mid)
    result = env->CallObjectMethodA(obj, mid, args);
  jni_clear(env);
  env->DeleteLocalRef(cls);
  return result;
}

jstring jni_call_string(JNIEnv* env, jobject obj, const char* name,
                        const char* sig) {
  jobject r = jni_call_object(env, obj, name, sig);
  if (r)
    return static_cast<jstring>(r);
  return nullptr;
}

// 0x1bcf38 uses the supplied Context's data directory verbatim. A
// trailing "files" can be the actual directory name, not a filesDir suffix.
static bool context_data_dir(JNIEnv* env, jobject ctx, char* out, size_t size,
                             const char* path_method) {
  if (!env || !ctx || !out || size == 0) return false;
  out[0] = 0;
  jobject dir = jni_call_object(env, ctx, "getDataDir", "()Ljava/io/File;");
  if (!dir) return false;
  jstring path = jni_call_string(env, dir, path_method, "()Ljava/lang/String;");
  env->DeleteLocalRef(dir);
  if (!path) return false;
  const bool copied = static_cast<size_t>(env->GetStringUTFLength(path)) < size &&
                      jni_copy_string(env, path, out, size);
  env->DeleteLocalRef(path);
  return copied && out[0] != 0;
}

// 0x24de8c: Intent.getStringExtra(key).
bool intent_get_string_extra(JNIEnv* env, jobject intent, const char* key,
                             char* out, size_t size) {
  if (!out || size == 0)
    return false;
  out[0] = 0;
  if (!env || !intent)
    return false;
  jclass cls = env->GetObjectClass(intent);
  if (!cls)
    return false;
  jmethodID mid = env->GetMethodID(cls, "getStringExtra",
                                   "(Ljava/lang/String;)Ljava/lang/String;");
  bool ok = false;
  if (mid) {
    jstring jkey = env->NewStringUTF(key);
    if (jkey) {
      jobject val = env->CallObjectMethod(intent, mid, jkey);
      jni_clear(env);
      if (val) {
        ok = jni_copy_string(env, static_cast<jstring>(val), out, size);
        env->DeleteLocalRef(val);
      }
      env->DeleteLocalRef(jkey);
    }
  }
  jni_clear(env);
  env->DeleteLocalRef(cls);
  return ok && out[0] != 0;
}

void refresh_target_paths() {
  if (!g_data_dir[0])
    return;
  // 0x17eab4 / 0x2bccf4: the engine root is <dataDir>/virtual[/<profile>]
  // where <dataDir> is the host application data directory.  The guest
  // package itself lives one level below in <engine root>/<package>.
  if (g_target_profile[0])
    snprintf(g_engine_root, sizeof(g_engine_root), "%s/virtual/%s", g_data_dir,
             g_target_profile);
  else
    snprintf(g_engine_root, sizeof(g_engine_root), "%s/virtual", g_data_dir);
  if (g_target_package[0] && !g_target_apk_explicit) {
    snprintf(g_target_apk, sizeof(g_target_apk), "%s/files/target_apk/%s/base.apk",
             g_data_dir, g_target_package);
    snprintf(g_target_lib, sizeof(g_target_lib), "%s/files/target_apk/%s/lib",
             g_data_dir, g_target_package);
  }
}

// 0x2a1764: retain the first Application as a process-wide global reference.
void cache_application_global(JNIEnv* env, jobject app) {
  if (!env || !app) return;
  std::lock_guard lock(g_app_ref_mutex);
  if (g_app_global) return;
  jobject ref = env->NewGlobalRef(app);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return;
  }
  g_app_global = ref;
}

jobject engine_application_global(JNIEnv* env) {
  if (!env) return nullptr;
  std::lock_guard lock(g_app_ref_mutex);
  if (!g_app_global) return nullptr;
  jobject local = env->NewLocalRef(g_app_global);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return nullptr;
  }
  return local;
}

// 0x1bcf38 variant: read Context.getPackageName().
bool context_package_name(JNIEnv* env, jobject ctx, char* out, size_t size) {
  if (!out || size == 0) return false;
  out[0] = 0;
  if (!env || !ctx) return false;
  jstring name = jni_call_string(env, ctx, "getPackageName", "()Ljava/lang/String;");
  if (!name) return false;
  const bool copied = jni_copy_string(env, name, out, size);
  env->DeleteLocalRef(name);
  return copied && out[0] != 0;
}

void ensure_dir(const char* path) {
  if (!path || !*path)
    return;
  if (mkdir(path, 0770) != 0 && errno != EEXIST) {
    // Parent directories are normally created by the app.
  }
}

// Create <dataDir>, <dataDir>/virtual and the selected profile root.
static void ensure_engine_dirs() {
  if (!g_data_dir[0])
    return;
  ensure_dir(g_data_dir);
  char virtual_root[700];
  int n = snprintf(virtual_root, sizeof(virtual_root), "%s/virtual", g_data_dir);
  if (n > 0 && static_cast<size_t>(n) < sizeof(virtual_root))
    ensure_dir(virtual_root);
  if (g_engine_root[0])
    ensure_dir(g_engine_root);
}

// ---------------------------------------------------------------------------
// Target application launch parameters (0x197b0c / 0x17eab4 / 0x198838)
// ---------------------------------------------------------------------------
namespace {
std::mutex target_mutex;
std::optional<GuestTarget> selected_target;
bool target_bound = false;
}  // namespace

// NC1 uses Context.getDataDir().getAbsolutePath() (0x1a70bc/0x1a724c).
// The Application root is only a bootstrap value. In particular a repeated
// NC1 must not replace storage already published by configure_guest_target.
void initialize_application_paths(JNIEnv* env, jobject app) {
  char data[sizeof(g_data_dir)] = {};
  if (!context_data_dir(env, app, data, sizeof(data), "getAbsolutePath")) return;
  std::lock_guard lock(target_mutex);
  if (target_bound || selected_target || g_data_dir[0]) return;
  snprintf(g_data_dir, sizeof(g_data_dir), "%s", data);
  refresh_target_paths();
  ensure_engine_dirs();
}

bool renderer_data_dir(JNIEnv* env, jobject ctx, char* out, size_t size) {
  return context_data_dir(env, ctx, out, size, "getPath");
}

// Once binding starts, even failed Application code may retain the loader.
// Never hold this lock across Application, provider or other Java callbacks.
void bind_guest_target() {
  std::lock_guard lock(target_mutex);
  target_bound = true;
}

bool configure_guest_target(GuestTarget target) {
  if (host_probe()) return false;
  std::lock_guard lock(target_mutex);
  // A successful selection already published process-wide paths. Do not
  // let another selector replace them while the first builds its LoadedApk.
  if (selected_target) return *selected_target == target;
  if (target_bound || !publish_guest_paths(target)) return false;
  selected_target.emplace(std::move(target));
  return true;
}

bool engine_target_selected() {
  std::lock_guard lock(target_mutex);
  return selected_target.has_value();
}

const venture::xr_guest_dirs::Layout* selected_layout_for(const char* package, const char* apk) {
  std::lock_guard lock(target_mutex);
  if (!selected_target || !package || !apk || selected_target->layout.package != package ||
      selected_target->apk != apk) return nullptr;
  return &selected_target->layout;
}

// Publish the APK and its library directory together. 0x7eab4 resolves
// an absent directory beside the selected image, even for a private APK.
static bool select_image(const char* package, const char* apk, const char* directory,
                         const venture::xr_guest_dirs::Layout* layout = nullptr) {
  if (!package || !*package || strlen(package) >= sizeof(g_target_package) ||
      !apk || !*apk || strlen(apk) >= sizeof(g_target_apk)) return false;
  char sibling[sizeof(g_target_lib)];
  if (!directory || !*directory) {
    const auto* slash = strrchr(apk, '/');
    if (!slash) return false;
    const auto prefix = static_cast<size_t>(slash - apk + 1);
    if (prefix + sizeof("lib") > sizeof(sibling)) return false;
    memcpy(sibling, apk, prefix);
    memcpy(sibling + prefix, "lib", sizeof("lib"));
    directory = sibling;
  }
  if (strlen(directory) >= sizeof(g_target_lib) || strchr(directory, ':')) return false;
  if (!prepare_runtime_image(ImageRole::worker, directory, [layout] {
        if (layout) venture::xr_guest_dirs::prepare(*layout);
        return true;
      })) return false;
  snprintf(g_target_package, sizeof(g_target_package), "%s", package);
  snprintf(g_target_apk, sizeof(g_target_apk), "%s", apk);
  snprintf(g_target_lib, sizeof(g_target_lib), "%s", directory);
  g_target_apk_explicit = true;
  return true;
}

// XRDroid Session -> engine target state.  The Java launcher knows the
// private package image (<pkg>/.runtime/game.apk and .runtime/lib), the host
// application data directory and the guest package root
// (<hostData>/virtual/<profile>/<package>); publish them with explicit flags
// so refresh_target_paths() never falls back to the target_apk/base.apk layout.
bool engine_configure_target(const GuestTarget& target) {
  const auto& layout = target.layout;
  if (layout.data_root.size() >= sizeof(g_data_dir) ||
      target.application.size() >= sizeof(g_app_class) ||
      target.profile.size() >= sizeof(g_target_profile) ||
      target.host_package.size() >= sizeof(g_host_package) ||
      target.host_data.size() >= sizeof(g_host_data_dir)) return false;
  if (!select_image(layout.package.c_str(), target.apk.c_str(), target.library.c_str(), &layout))
    return false;
  const auto* app_class = target.application.c_str();
  const auto* profile = target.profile.c_str();
  const auto* host_package = target.host_package.c_str();
  const auto* host_data_dir = target.host_data.c_str();
  cache_self_cmdline();
  if (app_class && *app_class) {
    snprintf(g_app_class, sizeof(g_app_class), "%s", app_class);
    g_target_app_class_explicit = true;
  } else {
    snprintf(g_app_class, sizeof(g_app_class), "android.app.Application");
    g_target_app_class_explicit = false;
  }
  if (profile && *profile)
    snprintf(g_target_profile, sizeof(g_target_profile), "%s", profile);
  else
    g_target_profile[0] = '\0';
  if (host_package && *host_package)
    snprintf(g_host_package, sizeof(g_host_package), "%s", host_package);
  if (host_data_dir && *host_data_dir)
    snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%s", host_data_dir);
  // g_data_dir is the host application data directory (<dataDir>); the guest
  // package root (layout.data_root) is <dataDir>/virtual/<profile>/<package>.
  if (host_data_dir && *host_data_dir)
    snprintf(g_data_dir, sizeof(g_data_dir), "%s", host_data_dir);
  else
    ensure_default_data_dir();
  refresh_target_paths();
  ensure_engine_dirs();
  if (g_engine_root[0]) {
    // Guest /proc/<pid>/cmdline reads are redirected to the sandbox
    // .cmdline marker; publish the identity before publishing the guest path table.
    engine_publish_cmdline_marker(g_target_package);
  }
  return true;
}

void ensure_default_data_dir() {
  if (g_data_dir[0])
    return;
  if (g_host_data_dir[0]) {
    snprintf(g_data_dir, sizeof(g_data_dir), "%s", g_host_data_dir);
    return;
  }
  int user = static_cast<int>(real_uid() / 100000);
  if (g_host_package[0])
    snprintf(g_data_dir, sizeof(g_data_dir), "/data/user/%d/%s", user,
             g_host_package);
  else
    snprintf(g_data_dir, sizeof(g_data_dir), "/data/user/%d", user);
}

// Reads StubActivity.sLaunchIntent.  The field is assigned in
// StubActivity.onCreate right before nativeStubReentry() is invoked.
bool current_launch_intent(JNIEnv* env, jobject* out) {
  *out = nullptr;
  if (!env)
    return false;
  jclass cls = env->FindClass("com/sanbuff/stub/StubActivity");
  if (!cls) {
    jni_clear(env);
    return false;
  }
  jfieldID fid = env->GetStaticFieldID(cls, "sLaunchIntent",
                                       "Landroid/content/Intent;");
  if (env->ExceptionCheck()) {
    jni_clear(env);
    fid = nullptr;
  }
  jobject intent = nullptr;
  if (fid)
    intent = env->GetStaticObjectField(cls, fid);
  if (env->ExceptionCheck()) {
    jni_clear(env);
    intent = nullptr;
  }
  env->DeleteLocalRef(cls);
  *out = intent;
  return intent != nullptr;
}

// 0x197b0c / 0x17eab4 - consume the target launch parameters carried by the
// StubActivity Intent:
//   TARGET_PACKAGE, TARGET_APK, TARGET_APP_CLASS, TARGET_NATIVE_DIR,
//   TARGET_PROFILE.
// TARGET_PACKAGE and TARGET_APK are mandatory.  The native library directory
// defaults to <dirname(TARGET_APK)>/lib. Profile selection is metadata.
bool engine_configure_from_intent(JNIEnv* env, jobject intent) {
  if (!env || !intent || host_probe())
    return false;
  ensure_default_data_dir();
  char package[256] = {};
  char apk[1024] = {};
  char app_class[256] = {};
  char native_dir[sizeof(g_target_lib) + 1] = {};
  char profile[128] = {};
  bool has_package = intent_get_string_extra(env, intent, "TARGET_PACKAGE",
                                             package, sizeof(package));
  bool has_apk = intent_get_string_extra(env, intent, "TARGET_APK", apk,
                                         sizeof(apk));
  bool has_class = intent_get_string_extra(env, intent, "TARGET_APP_CLASS",
                                           app_class, sizeof(app_class));
  bool has_native = intent_get_string_extra(env, intent, "TARGET_NATIVE_DIR",
                                            native_dir, sizeof(native_dir));
  bool has_profile = intent_get_string_extra(env, intent, "TARGET_PROFILE",
                                             profile, sizeof(profile));
  // An Intent is a bootstrap hint only. It cannot replace the complete
  // target without also replacing its process-owned storage mapping.
  std::lock_guard lock(target_mutex);
  if (target_bound || selected_target) return false;
  if (!has_package || !has_apk || !select_image(package, apk, has_native ? native_dir : nullptr))
    return false;
  if (has_class && app_class[0]) {
    snprintf(g_app_class, sizeof(g_app_class), "%s", app_class);
    g_target_app_class_explicit = true;
  }
  if (has_profile && profile[0])
    snprintf(g_target_profile, sizeof(g_target_profile), "%s", profile);
  else
    g_target_profile[0] = '\0';

  refresh_target_paths();
  ensure_engine_dirs();
  if (g_engine_root[0])
    engine_publish_cmdline_marker(g_target_package);

  return true;
}

// 0x197fa4 / 0x198838 / 0x198a44 - arm the stub engine and publish the target
// binding.  Called from the VApp native init path and from the StubActivity
// re-entry entry point before the stub activity is attached.
bool engine_prepare_stub_reentry(JNIEnv* env) {
  ensure_default_data_dir();
  static bool hidden_api_exempted = false;
  if (!hidden_api_exempted) {
    hidden_api_exempted = true;
    engine_exempt_hidden_api(env);
  }
  // StubActivity supplies its launch Intent after Application.onCreate.
  jobject intent = nullptr;
  if (current_launch_intent(env, &intent)) {
    char pkg[256] = {};
    char apk[1024] = {};
    char native_dir[sizeof(g_target_lib) + 1] = {};
    char profile[128] = {};
    char app_class[256] = {};
    bool has_pkg =
        intent_get_string_extra(env, intent, "TARGET_PACKAGE", pkg, sizeof(pkg));
    intent_get_string_extra(env, intent, "TARGET_APK", apk, sizeof(apk));
    intent_get_string_extra(env, intent, "TARGET_NATIVE_DIR", native_dir,
                            sizeof(native_dir));
    intent_get_string_extra(env, intent, "TARGET_PROFILE", profile,
                            sizeof(profile));
    intent_get_string_extra(env, intent, "TARGET_APP_CLASS", app_class,
                            sizeof(app_class));
    if (has_pkg && pkg[0] &&
        (strcmp(pkg, g_target_package) != 0 || !g_target_apk_explicit ||
         (apk[0] && strcmp(apk, g_target_apk) != 0) ||
         (native_dir[0] && strcmp(native_dir, g_target_lib) != 0) ||
         (profile[0] && strcmp(profile, g_target_profile) != 0) ||
         (app_class[0] && strcmp(app_class, g_app_class) != 0))) {
      if (!engine_configure_from_intent(env, intent)) {
        env->DeleteLocalRef(intent);
        return false;
      }
    }
    env->DeleteLocalRef(intent);
  }
  if (!g_target_package[0])
    return false;
  if (g_engine_armed == 0) {
    g_engine_armed = 1;
    property_bridge_publish_pid(static_cast<int>(getpid()));
  }
  return true;
}

}  // namespace desk
