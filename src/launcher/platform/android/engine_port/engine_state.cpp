// Shared engine state, JNI/path helpers and target launch configuration.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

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
char g_engine_root[600] = {};  // <dataDir>/virtual
char g_target_package[256] = {};
char g_target_profile[128] = {};
char g_target_apk[700] = {};
char g_target_lib[700] = {};
char g_app_class[256] = "android.app.Application";
char g_svc_service_class[256] = {};
int g_svc_start_id = 0;
int g_renderer_ready = 0;
jobject g_agent_controller = nullptr;

// True once TARGET_APK / TARGET_NATIVE_DIR / TARGET_APP_CLASS were supplied by
// the launch Intent (0x197b0c).  Explicit values are not overwritten by the
// directory-scan fallback or by recomputed default paths.
bool g_target_apk_explicit = false;
bool g_target_lib_explicit = false;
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

// 0x2bcf38: Context.getDataDir().getPath(), falling back to
// getFilesDir().getAbsolutePath() with the trailing "/files" stripped.
bool context_get_data_dir(JNIEnv* env, jobject ctx, char* out, size_t size) {
  if (!env || !ctx || !out || size == 0)
    return false;
  out[0] = 0;
  jobject dir = jni_call_object(env, ctx, "getDataDir", "()Ljava/io/File;");
  if (!dir) {
    // Try application context (views/services are ContextWrappers).
    jobject app_ctx = jni_call_object(env, ctx, "getApplicationContext",
                                      "()Landroid/content/Context;");
    if (app_ctx) {
      dir = jni_call_object(env, app_ctx, "getDataDir", "()Ljava/io/File;");
      if (!dir)
        dir = jni_call_object(env, app_ctx, "getFilesDir",
                              "()Ljava/io/File;");
      env->DeleteLocalRef(app_ctx);
    } else {
      dir = jni_call_object(env, ctx, "getFilesDir", "()Ljava/io/File;");
    }
  }
  if (!dir)
    return false;
  jstring jpath = jni_call_string(env, dir, "getAbsolutePath",
                                  "()Ljava/lang/String;");
  if (!jpath) {
    env->DeleteLocalRef(dir);
    return false;
  }
  jni_copy_string(env, jpath, out, size);
  env->DeleteLocalRef(jpath);
  env->DeleteLocalRef(dir);
  size_t len = strlen(out);
  if (len > 6 && strcmp(out + len - 6, "/files") == 0)
    out[len - 6] = 0;
  return out[0] != 0;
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
  // XRDroid isolates each guest package under its own layout root
  // (<host data>/app_xrdroid/<pkg>); the profile id is session metadata for
  // profile lookups and slot keys rather than a second path segment, so the
  // existing guest data directory stays stable across profile-capable builds.
  snprintf(g_engine_root, sizeof(g_engine_root), "%s/virtual", g_data_dir);
  if (g_target_package[0]) {
    if (!g_target_apk_explicit) {
      snprintf(g_target_apk, sizeof(g_target_apk),
               "%s/files/target_apk/%s/base.apk", g_data_dir,
               g_target_package);
    }
    if (!g_target_lib_explicit) {
      snprintf(g_target_lib, sizeof(g_target_lib),
               "%s/files/target_apk/%s/lib", g_data_dir, g_target_package);
    }
  }
}

void ensure_dir(const char* path) {
  if (!path || !*path)
    return;
  if (mkdir(path, 0770) != 0 && errno != EEXIST) {
    // Parent directories are normally created by the app.
  }
}

// Find <dataDir>/files/target_apk/<pkg>/base.apk if the package was not
// announced through the renderer Intent yet.
bool discover_target_apk_by_scan() {
  if (!g_data_dir[0] || g_target_apk_explicit)
    return false;
  char dir[700];
  snprintf(dir, sizeof(dir), "%s/files/target_apk", g_data_dir);
  DIR* d = opendir(dir);
  if (!d)
    return false;
  bool found = false;
  for (dirent* e; (e = readdir(d)) != nullptr;) {
    if (e->d_name[0] == '.')
      continue;
    char apk[700];
    snprintf(apk, sizeof(apk), "%s/%s/base.apk", dir, e->d_name);
    if (access(apk, R_OK) == 0) {
      snprintf(g_target_package, sizeof(g_target_package), "%s", e->d_name);
      refresh_target_paths();
      found = true;
      break;
    }
  }
  closedir(d);
  return found;
}

char g_actidx_path[700] = {};

const char* activity_index_path() {
  if (g_actidx_path[0])
    return g_actidx_path;
  if (g_engine_root[0]) {
    snprintf(g_actidx_path, sizeof(g_actidx_path), "%s/actidx.bin",
             g_engine_root);
  } else if (g_host_data_dir[0]) {
    snprintf(g_actidx_path, sizeof(g_actidx_path),
             "%s/files/virtual/actidx.bin", g_host_data_dir);
  } else if (g_host_package[0]) {
    int user = static_cast<int>(getuid() / 100000);
    snprintf(g_actidx_path, sizeof(g_actidx_path),
             "/data/user/%d/%s/files/virtual/actidx.bin", user,
             g_host_package);
  } else {
    g_actidx_path[0] = '\0';
  }
  return g_actidx_path;
}

// ---------------------------------------------------------------------------
// Target application launch parameters (0x197b0c / 0x17eab4 / 0x198838)
// ---------------------------------------------------------------------------
// XRDroid Session -> engine target state.  The Java launcher knows the
// private package image (<pkg>/.runtime/game.apk and .runtime/lib) and the
// guest data root; publish them with explicit flags so refresh_target_paths()
// never falls back to the original Sanbuff target_apk/base.apk layout.
bool engine_configure_target(const char* package, const char* apk,
                             const char* lib_dir, const char* app_class,
                             const char* guest_data_dir,
                             const char* host_package,
                             const char* host_data_dir,
                             const char* profile) {
  if (!package || !*package || !apk || !*apk)
    return false;
  cache_self_cmdline();
  snprintf(g_target_package, sizeof(g_target_package), "%s", package);
  snprintf(g_target_apk, sizeof(g_target_apk), "%s", apk);
  g_target_apk_explicit = true;
  if (lib_dir && *lib_dir) {
    snprintf(g_target_lib, sizeof(g_target_lib), "%s", lib_dir);
    g_target_lib_explicit = true;
  } else {
    g_target_lib[0] = '\0';
    g_target_lib_explicit = false;
  }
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
  if (guest_data_dir && *guest_data_dir)
    snprintf(g_data_dir, sizeof(g_data_dir), "%s", guest_data_dir);
  if (host_package && *host_package)
    snprintf(g_host_package, sizeof(g_host_package), "%s", host_package);
  if (host_data_dir && *host_data_dir)
    snprintf(g_host_data_dir, sizeof(g_host_data_dir), "%s", host_data_dir);
  refresh_target_paths();
  if (g_data_dir[0])
    ensure_dir(g_data_dir);
  if (g_engine_root[0]) {
    ensure_dir(g_engine_root);
    // Guest /proc/<pid>/cmdline reads are redirected to the sandbox
    // .cmdline marker; publish the identity before seccomp is armed.
    engine_publish_cmdline_marker(g_target_package);
  }
  // Original 0x197b0c path: the target native library directory is added to
  // LD_LIBRARY_PATH before any guest/preload library is loaded.
  apply_target_library_path();
  return true;
}

void ensure_default_data_dir() {
  if (g_data_dir[0])
    return;
  if (g_host_data_dir[0]) {
    snprintf(g_data_dir, sizeof(g_data_dir), "%s", g_host_data_dir);
    return;
  }
  int user = static_cast<int>(getuid() / 100000);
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

void apply_target_library_path() {
  if (!g_target_lib[0])
    return;
  const char* old = getenv("LD_LIBRARY_PATH");
  if (old && *old) {
    const char* begin = old;
    for (const char* p = old;; ++p) {
      if (*p == ':' || *p == '\0') {
        if (static_cast<size_t>(p - begin) == strlen(g_target_lib) &&
            memcmp(begin, g_target_lib, static_cast<size_t>(p - begin)) == 0)
          return;
        if (*p == '\0') break;
        begin = p + 1;
      }
    }
  }
  char combined[1400];
  if (old && *old)
    snprintf(combined, sizeof(combined), "%s:%s", old, g_target_lib);
  else
    snprintf(combined, sizeof(combined), "%s", g_target_lib);
  setenv("LD_LIBRARY_PATH", combined, 1);
}

// 0x197b0c / 0x17eab4 - consume the target launch parameters carried by the
// StubActivity Intent:
//   TARGET_PACKAGE, TARGET_APK, TARGET_APP_CLASS, TARGET_NATIVE_DIR,
//   TARGET_PROFILE.
// TARGET_PACKAGE and TARGET_APK are mandatory.  The native library directory
// defaults to <dirname(TARGET_APK)>/lib, the profile directory appends the
// profile segment to <dataDir>/virtual and LD_LIBRARY_PATH is extended with
// the native library directory before any preload library is loaded.
bool engine_configure_from_intent(JNIEnv* env, jobject intent) {
  if (!env || !intent)
    return false;
  ensure_default_data_dir();
  char package[256] = {};
  char apk[1024] = {};
  char app_class[256] = {};
  char native_dir[512] = {};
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
  if (!has_package || !package[0] || !has_apk || !apk[0])
    return false;

  snprintf(g_target_package, sizeof(g_target_package), "%s", package);
  snprintf(g_target_apk, sizeof(g_target_apk), "%s", apk);
  g_target_apk_explicit = true;
  if (has_native && native_dir[0]) {
    snprintf(g_target_lib, sizeof(g_target_lib), "%s", native_dir);
    g_target_lib_explicit = true;
  } else {
    char apk_dir[1024];
    snprintf(apk_dir, sizeof(apk_dir), "%s", apk);
    char* slash = strrchr(apk_dir, '/');
    if (slash)
      *slash = '\0';
    snprintf(g_target_lib, sizeof(g_target_lib), "%s/lib", apk_dir);
    g_target_lib_explicit = false;
  }
  if (has_class && app_class[0]) {
    snprintf(g_app_class, sizeof(g_app_class), "%s", app_class);
    g_target_app_class_explicit = true;
  }
  if (has_profile && profile[0])
    snprintf(g_target_profile, sizeof(g_target_profile), "%s", profile);
  else
    g_target_profile[0] = '\0';

  refresh_target_paths();
  ensure_dir(g_data_dir);
  ensure_dir(g_engine_root);
  if (g_target_profile[0]) {
    char virtual_root[700];
    snprintf(virtual_root, sizeof(virtual_root), "%s/virtual", g_data_dir);
    ensure_dir(virtual_root);
  }
  if (g_engine_root[0])
    engine_publish_cmdline_marker(g_target_package);
  apply_target_library_path();

  // debug.vdesk.preload may name an extra library placed in TARGET_NATIVE_DIR.
  char preload[PROP_VALUE_MAX] = {};
  int plen = __system_property_get("debug.vdesk.preload", preload);
  if (plen > 0 && preload[0]) {
    char lib_path[1024];
    if (strchr(preload, '/'))
      snprintf(lib_path, sizeof(lib_path), "%s", preload);
    else
      snprintf(lib_path, sizeof(lib_path), "%s/lib%s.so", g_target_lib,
               preload);
    (void)dlopen(lib_path, RTLD_NOW | RTLD_GLOBAL);
  }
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
  // The launch Intent published by StubActivity is authoritative; the
  // directory scan in engine_app_init is a fallback used only before any
  // launch parameters are available.
  jobject intent = nullptr;
  if (current_launch_intent(env, &intent)) {
    char pkg[256] = {};
    char apk[1024] = {};
    char native_dir[512] = {};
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
         (app_class[0] && strcmp(app_class, g_app_class) != 0)))
      engine_configure_from_intent(env, intent);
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
