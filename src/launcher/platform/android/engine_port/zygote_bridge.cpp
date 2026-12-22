// Zygote preload helpers, credential switching and SELinux label.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

// ===========================================================================
// ProxyApplyTask zygote preload helpers (libnative 0x13a740..0x1ee2b4)
// ===========================================================================

namespace {
char g_selinux_context[64] = "u:r:isolated_app:s0:c512,c768";
char g_selinux_context_path[600] = {};  // DAT_0125cb18
void* g_zygote_policy_snapshot = nullptr;  // DAT_0180f240
size_t g_zygote_policy_snapshot_len = 0;   // DAT_0180f248
int g_zygote_helper_armed = 1;
}  // namespace

// 0x23a740 - zygote helper task preparation flag (DAT_0125c8c8).
bool zygote_preload_allowed() {
  return g_zygote_helper_armed != 0;
}

// 0x19a7e8 / 0x19ca40 - read android:zygotePreloadName from the target
// APK's AndroidManifest.xml.  Path resolution mirrors engine_app_init:
// DAT_017caf44 = <dataDir>/files/target_apk/<package>/base.apk; when the
// package has not been announced yet, scan target_apk/ for the single
// installed base.apk.
bool zygote_preload_class_name(char* out, size_t size) {
  if (!out || size == 0)
    return false;
  out[0] = 0;
  if (!g_target_apk[0] || access(g_target_apk, R_OK) != 0) {
    if (!discover_target_apk_by_scan())
      return false;
  }
  if (!g_target_apk[0] || access(g_target_apk, R_OK) != 0)
    return false;
  if (!apex_manifest_application_attr(g_target_apk, "zygotePreloadName", out,
                                      size))
    return false;
  return out[0] != '\0';
}

// Resolve the current ActivityThread and its Application object.
jobject zygote_current_application(JNIEnv* env) {
  if (!env)
    return nullptr;
  jclass at = env->FindClass("android/app/ActivityThread");
  if (!at) {
    jni_clear(env);
    return nullptr;
  }
  jmethodID current = env->GetStaticMethodID(
      at, "currentActivityThread", "()Landroid/app/ActivityThread;");
  jobject thread = nullptr;
  if (current)
    thread = env->CallStaticObjectMethod(at, current);
  jni_clear(env);
  env->DeleteLocalRef(at);
  if (!thread)
    return nullptr;
  jobject app = jni_call_object(env, thread, "getApplication",
                                "()Landroid/app/Application;");
  env->DeleteLocalRef(thread);
  return app;
}

// 0x19ac8c chain: resolve the target ApplicationInfo via ActivityThread ->
// Application.getPackageManager().getApplicationInfo(package, 0).
jobject zygote_application_info(JNIEnv* env) {
  if (!env || !g_target_package[0])
    return nullptr;
  jobject app = zygote_current_application(env);
  if (!app)
    return nullptr;
  jobject pm = jni_call_object(env, app, "getPackageManager",
                               "()Landroid/content/pm/PackageManager;");
  env->DeleteLocalRef(app);
  if (!pm)
    return nullptr;
  jclass pm_cls = env->GetObjectClass(pm);
  jobject info = nullptr;
  if (pm_cls) {
    jmethodID m = env->GetMethodID(
        pm_cls, "getApplicationInfo",
        "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;");
    if (m) {
      jstring pkg = env->NewStringUTF(g_target_package);
      info = env->CallObjectMethod(pm, m, pkg, jint(0));
      if (pkg)
        env->DeleteLocalRef(pkg);
      jni_clear(env);
    }
    env->DeleteLocalRef(pm_cls);
  }
  env->DeleteLocalRef(pm);
  return info;
}

// 0x195b34 chain: resolve the target ClassLoader via ActivityThread ->
// Application.getClassLoader(), falling back to ClassLoader.getSystemClassLoader.
jobject zygote_class_loader(JNIEnv* env) {
  if (!env)
    return nullptr;
  jobject app = zygote_current_application(env);
  if (app) {
    jobject loader = jni_call_object(env, app, "getClassLoader",
                                     "()Ljava/lang/ClassLoader;");
    env->DeleteLocalRef(app);
    if (loader)
      return loader;
  }
  jclass cl = env->FindClass("java/lang/ClassLoader");
  if (!cl) {
    jni_clear(env);
    return nullptr;
  }
  jmethodID get_system =
      env->GetStaticMethodID(cl, "getSystemClassLoader",
                             "()Ljava/lang/ClassLoader;");
  jobject loader = nullptr;
  if (get_system)
    loader = env->CallStaticObjectMethod(cl, get_system);
  jni_clear(env);
  env->DeleteLocalRef(cl);
  return loader;
}

// 0x23bc20 / 0x2a8f2c - per-thread virtual uid/gid (emulated TLS).
void set_virtual_uid(int uid) {
  tls_virtual_uid = uid;
}

void set_virtual_gid(int gid) {
  tls_virtual_gid = gid;
}

// 0x2ee2b4 - restore the preload helper state after switching labels: load
// the SELinux policy snippets into one NUL-terminated snapshot buffer
// (initial capacity 4 MiB, doubling as needed, newline between files).
void restore_zygote_state() {
  if (g_zygote_policy_snapshot)
    return;
  static const char* const kPolicyFiles[] = {
      "/vendor/etc/selinux/precompiled_sepolicy",
      "/vendor/etc/selinux/plat_pub_versioned.cil",
      "/vendor/etc/selinux/vendor_sepolicy.cil",
      "/system_ext/etc/selinux/system_ext_sepolicy.cil",
      "/product/etc/selinux/product_sepolicy.cil",
      "/system/etc/selinux/plat_pub_versioned.cil",
      "/system/etc/selinux/plat_sepolicy.cil",
  };
  size_t cap = 0x400000;
  char* buffer = static_cast<char*>(malloc(cap));
  if (!buffer)
    return;
  size_t used = 0;
  for (const char* path : kPolicyFiles) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
      continue;
    bool read_any = false;
    for (;;) {
      if (used == cap) {
        char* grown = static_cast<char*>(realloc(buffer, cap << 1));
        if (!grown) {
          close(fd);
          free(buffer);
          return;
        }
        buffer = grown;
        cap <<= 1;
      }
      ssize_t got = read(fd, buffer + used, cap - used);
      if (got < 1) {
        close(fd);
        if (read_any && used < cap) {
          buffer[used++] = '\n';
        }
        break;
      }
      used += static_cast<size_t>(got);
      read_any = true;
    }
  }
  if (used == 0) {
    free(buffer);
    return;
  }
  size_t term = used < cap ? used : cap - 1;
  buffer[term] = '\0';
  g_zygote_policy_snapshot = buffer;
  g_zygote_policy_snapshot_len = used;
}

// 0x23a9f8 - switch the bookkeeping label to `context`; when an attr path
// has been registered by the zygote helper, atomically rewrite it
// (`<path>.tmp` then rename).
int write_selinux_context(const char* context) {
  const char* kIsolated = "u:r:isolated_app:s0:c512,c768";
  if (!context || !*context || strlen(context) > 0x3f)
    return -1;
  if (strcmp(context, kIsolated) == 0)
    return 0;
  size_t n = strlen(context);
  memcpy(g_selinux_context, context, n + 1);
  if (g_selinux_context_path[0] == '\0')
    return 0;
  char tmp[640];
  snprintf(tmp, sizeof(tmp), "%s.tmp", g_selinux_context_path);
  FILE* fp = fopen(tmp, "w");
  if (!fp)
    return -1;
  fputs(g_selinux_context, fp);
  fflush(fp);
  fclose(fp);
  if (rename(tmp, g_selinux_context_path) == 0)
    return 0;
  unlink(tmp);
  return -1;
}

}  // namespace desk
