// WebView renderer initialization and Framework binding.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "library_path.h"
#include "xr_guest_dirs.h"
#include <algorithm>
#include <android/log.h>
#include <cstdio>
#include <cerrno>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/stat.h>

namespace desk {

namespace {
std::mutex renderer_mutex;
constexpr size_t kBindProfileSize = 64;  // NC16 at 0x1bbff4

// 0x1bbee8 maps numbered Chromium services onto four manifest slots.
int renderer_slot(std::string_view name) {
  constexpr std::string_view prefix = "org.chromium.content.app.SandboxedProcessService";
  if (name.size() >= 256 || !name.starts_with(prefix)) return -1;
  name.remove_prefix(prefix.size());
  if (name.empty()) return -1;
  int slot = 0;
  for (char c : name) {
    if (c < '0' || c > '9') return -1;
    slot = std::min(3, slot * 10 + (c - '0'));
  }
  return slot;
}

// 0x1bca38: Context.getPackageManager().getApplicationInfo(
// "com.google.android.webview", 0). Returns null when the provider package is
// absent or lookup throws (the original clears the exception and returns 0).
jobject renderer_provider(JNIEnv* env, jobject context) {
  if (!env || !context) return nullptr;
  auto context_cls = env->FindClass("android/content/Context");
  auto get_pm = context_cls
      ? env->GetMethodID(context_cls, "getPackageManager",
                         "()Landroid/content/pm/PackageManager;")
      : nullptr;
  auto pm = get_pm ? env->CallObjectMethod(context, get_pm) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); pm = nullptr; }
  if (context_cls) env->DeleteLocalRef(context_cls);
  if (!pm) return nullptr;
  auto pm_cls = env->FindClass("android/content/pm/PackageManager");
  auto get_app = pm_cls
      ? env->GetMethodID(pm_cls, "getApplicationInfo",
                         "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;")
      : nullptr;
  auto name = get_app ? env->NewStringUTF("com.google.android.webview") : nullptr;
  auto info = name ? env->CallObjectMethod(pm, get_app, name, jint(0)) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); info = nullptr; }
  if (name) env->DeleteLocalRef(name);
  if (pm_cls) env->DeleteLocalRef(pm_cls);
  env->DeleteLocalRef(pm);
  return info;
}

bool valid_component(const char* value, size_t capacity) {
  return value && strlen(value) < capacity && !strpbrk(value, "/:\\") &&
         strcmp(value, ".") != 0 && strcmp(value, "..") != 0;
}

bool renderer_directory(const char* path) {
  if (mkdir(path, 0770) == 0) return true;
  struct stat info {};
  return errno == EEXIST && lstat(path, &info) == 0 && S_ISDIR(info.st_mode);
}
}  // namespace

namespace {
struct RendererImage {
  char data[sizeof(g_data_dir)] = {};
  std::string base, root, apk, lib;

  bool prepare(JNIEnv* env, jobject view, const char* package, const char* profile) {
    // 0x2bcf38: Context.getDataDir().getPath() on the passed context.
    if (!env || !view || !package || !*package ||
        !valid_component(package, sizeof(g_target_package)) ||
        !valid_component(profile, sizeof(g_target_profile)) ||
        !renderer_data_dir(env, view, data, sizeof(data)) || !data[0]) return false;
    try {
      // 0x2bccf4: <dataDir>/virtual[/<profile>] and the package-wide image.
      base = std::string(data) + "/virtual";
      root = *profile ? base + "/" + profile : base;
      const std::string image = std::string(data) + "/files/target_apk/" + package;
      apk = image + "/base.apk";
      lib = image + "/lib";
      return root.size() < sizeof(g_engine_root) && apk.size() < sizeof(g_target_apk) &&
             lib.size() < sizeof(g_target_lib) && lib.find(':') == lib.npos;
    } catch (const std::exception&) {
      return false;
    }
  }

  // Reject profiles whose path component already exists as a non-directory
  // before the external renderer bind has any side effects. Creation of
  // missing directories stays in publish(), after the bind succeeds.
  bool preflight() const {
    struct stat info {};
    if (lstat(base.c_str(), &info) == 0 && !S_ISDIR(info.st_mode)) return false;
    if (root != base && lstat(root.c_str(), &info) == 0 && !S_ISDIR(info.st_mode)) return false;
    return true;
  }

  bool publish(const char* package, const char* profile, const char* process_name) const {
    std::lock_guard lock(renderer_mutex);
    // Original 0x294a9c keeps renderer paths separate from the NC1 worker
    // target (DAT_017c6e6c vs DAT_017cae44). A renderer init in a worker
    // process must not replace the selected worker target returned by NC1.
    const bool preserve = engine_target_selected();
    char saved_data[sizeof(g_data_dir)] = {};
    char saved_root[sizeof(g_engine_root)] = {};
    char saved_package[sizeof(g_target_package)] = {};
    char saved_profile[sizeof(g_target_profile)] = {};
    char saved_apk[sizeof(g_target_apk)] = {};
    char saved_lib[sizeof(g_target_lib)] = {};
    if (preserve) {
      memcpy(saved_data, g_data_dir, sizeof(saved_data));
      memcpy(saved_root, g_engine_root, sizeof(saved_root));
      memcpy(saved_package, g_target_package, sizeof(saved_package));
      memcpy(saved_profile, g_target_profile, sizeof(saved_profile));
      memcpy(saved_apk, g_target_apk, sizeof(saved_apk));
      memcpy(saved_lib, g_target_lib, sizeof(saved_lib));
    }
    struct Restore {
      bool preserve;
      const char* data; const char* root; const char* package;
      const char* profile; const char* apk; const char* lib;
      ~Restore() {
        if (!preserve) return;
        snprintf(g_data_dir, sizeof(g_data_dir), "%s", data);
        snprintf(g_engine_root, sizeof(g_engine_root), "%s", root);
        snprintf(g_target_package, sizeof(g_target_package), "%s", package);
        snprintf(g_target_profile, sizeof(g_target_profile), "%s", profile);
        snprintf(g_target_apk, sizeof(g_target_apk), "%s", apk);
        snprintf(g_target_lib, sizeof(g_target_lib), "%s", lib);
      }
    } restore{preserve, saved_data, saved_root, saved_package,
              saved_profile, saved_apk, saved_lib};
    try {
      if (!prepare_runtime_image(ImageRole::renderer, lib, [&] {
            return renderer_directory(base.c_str()) && (!*profile || renderer_directory(root.c_str()));
          })) return false;
      // Only publish after directory creation and path installation both succeed.
      snprintf(g_data_dir, sizeof(g_data_dir), "%s", data);
      snprintf(g_engine_root, sizeof(g_engine_root), "%s", root.c_str());
      snprintf(g_target_package, sizeof(g_target_package), "%s", package);
      snprintf(g_target_profile, sizeof(g_target_profile), "%s", profile);
      snprintf(g_target_apk, sizeof(g_target_apk), "%s", apk.c_str());
      snprintf(g_target_lib, sizeof(g_target_lib), "%s", lib.c_str());
    } catch (const std::exception&) {
      return false;
    }

    // 0x17eab4 -> 0x17e238: create the guest package tree under the profile
    // root (cache/files/code_cache/no_backup + f_tmp_f marker).
    {
      venture::xr_guest_dirs::Layout layout;
      layout.package = package;
      layout.data_root = root + "/" + package;
      try {
        venture::xr_guest_dirs::prepare(layout);
      } catch (const std::exception&) {
        // The original ignores most mkdir failures and keeps binding.
      }
    }
    // 0x1bd2ec writes <root>/<pkg>/f_tmp_f/.cmdline, then the XRDroid
    // sandbox marker used by the /proc/<pid>/cmdline rewriter.
    if (process_name && *process_name) {
      const std::string marker = root + "/" + package + "/f_tmp_f/.cmdline";
      write_text_file(marker.c_str(), process_name);
      write_cmdline_marker(process_name);
    }
    write_selinux_context("u:r:isolated_app:s0:c512,c768");
    return true;
  }
};
}  // namespace

// 0x1bccf4 uses a profile-specific data root but a package-wide image.
int engine_renderer_init(JNIEnv* env, jobject view, const char* package,
                         const char* profile, const char* process_name) {
  if (!profile) profile = "";
  RendererImage image;
  if (!image.prepare(env, view, package, profile) ||
      !image.publish(package, profile, process_name))
    return -1;
  // 0x2bccf4 tail -> 0x19446c applies DisplayMetrics to the passed context.
  target_profile_apply_display(env, view);
  return 0;
}

// 0x1bbff4 - bind the renderer: read TARGET_PACKAGE / TARGET_PROFILE /
// TARGET_WV_SERVICE via Intent.getStringExtra (0x24de8c), run 0x2bccf4
// (prepare the renderer image, publish paths and the sandboxed process name,
// apply the display profile), resolve the WebView provider ApplicationInfo
// through 0x2bca38, construct ServiceInfo + CreateServiceData, let
// ActivityThread.handleCreateService instantiate the provider Service, then
// retrieve it from mServices and return Service.onBind(intent).
jobject engine_renderer_bind(JNIEnv* env, jobject service, jobject intent) {
  if (!env || !service || !intent) return nullptr;
  auto intent_type = env->FindClass("android/content/Intent");
  if (!intent_type || !env->IsInstanceOf(intent, intent_type)) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return nullptr;
  }
  // 0x2bbff4 reads into fixed 0x100/0x40/0x100 buffers. Keep one extra
  // byte so oversized extras are rejected instead of silently truncated.
  char package[sizeof(g_target_package) + 1] = {};
  char profile[kBindProfileSize + 1] = {};
  char wv_service[256 + 1] = {};
  intent_get_string_extra(env, intent, "TARGET_PACKAGE", package,
                          sizeof(package));
  intent_get_string_extra(env, intent, "TARGET_PROFILE", profile,
                          sizeof(profile));
  intent_get_string_extra(env, intent, "TARGET_WV_SERVICE", wv_service,
                          sizeof(wv_service));
  if (!wv_service[0])
    snprintf(wv_service, sizeof(wv_service),
             "org.chromium.content.app.SandboxedProcessService0");
  char process_name[400];
  snprintf(process_name, sizeof(process_name),
           "com.google.android.webview:sandboxed_process0:%s:0", wv_service);

  // 0x2bccf4: prepare/publish the renderer image and display profile. The
  // original ignores the return value and still attempts the provider bind.
  {
    RendererImage image;
    const bool image_ok = image.prepare(env, service, package, profile) &&
                          image.publish(package, profile, process_name);
    if (!image_ok)
      __android_log_print(ANDROID_LOG_WARN, "XrGame",
                          "NC16 renderer image preparation failed package=%s", package);
    target_profile_apply_display(env, service);
  }

  // 0x2bca38
  auto provider = renderer_provider(env, service);
  if (!provider) return nullptr;

  // 0x2bbff4: ServiceInfo(name=wv_service, processName=..., applicationInfo=
  // provider, packageName="com.google.android.webview").
  auto info_cls = env->FindClass("android/content/pm/ServiceInfo");
  auto info_ctor = info_cls ? env->GetMethodID(info_cls, "<init>", "()V") : nullptr;
  auto info = info_ctor ? env->NewObject(info_cls, info_ctor) : nullptr;
  auto binder_cls = env->FindClass("android/os/Binder");
  auto binder_ctor = binder_cls ? env->GetMethodID(binder_cls, "<init>", "()V") : nullptr;
  auto token = binder_ctor ? env->NewObject(binder_cls, binder_ctor) : nullptr;
  auto data_cls = env->FindClass("android/app/ActivityThread$CreateServiceData");
  auto data_ctor = data_cls ? env->GetMethodID(data_cls, "<init>", "()V") : nullptr;
  auto data = data_ctor ? env->NewObject(data_cls, data_ctor) : nullptr;
  if (!info || !token || !data) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return nullptr;
  }
  auto set_info_string = [&](const char* field, jobject value) -> bool {
    auto fid = env->GetFieldID(info_cls, field, "Ljava/lang/String;");
    if (!fid) { env->ExceptionClear(); return false; }
    env->SetObjectField(info, fid, value);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    return true;
  };
  auto wv_name = env->NewStringUTF(wv_service);
  auto wv_process = env->NewStringUTF("com.google.android.webview:sandboxed_process0");
  auto wv_package = env->NewStringUTF("com.google.android.webview");
  bool info_ok = wv_name && wv_process && wv_package &&
                 set_info_string("name", wv_name) &&
                 set_info_string("processName", wv_process) &&
                 set_info_string("packageName", wv_package);
  if (info_ok) {
    auto app_field = env->GetFieldID(info_cls, "applicationInfo",
                                     "Landroid/content/pm/ApplicationInfo;");
    if (app_field) {
      env->SetObjectField(info, app_field, provider);
      if (env->ExceptionCheck()) { env->ExceptionClear(); info_ok = false; }
    } else {
      env->ExceptionClear();
      info_ok = false;
    }
  }
  auto set_data = [&](const char* field, const char* sig, jobject value) -> bool {
    auto fid = env->GetFieldID(data_cls, field, sig);
    if (!fid) { env->ExceptionClear(); return false; }
    env->SetObjectField(data, fid, value);
    if (env->ExceptionCheck()) { env->ExceptionClear(); return false; }
    return true;
  };
  bool data_ok = info_ok &&
                 set_data("token", "Landroid/os/IBinder;", token) &&
                 set_data("info", "Landroid/content/pm/ServiceInfo;", info);
  if (data_ok) {
    // Optional field on newer releases; ignore when the class lacks it.
    auto intent_field = env->GetFieldID(data_cls, "intent", "Landroid/content/Intent;");
    if (intent_field) {
      env->SetObjectField(data, intent_field, intent);
      if (env->ExceptionCheck()) { env->ExceptionClear(); data_ok = false; }
    } else {
      env->ExceptionClear();
    }
  }
  auto compat_cls = env->FindClass("android/content/res/CompatibilityInfo");
  auto compat_field = compat_cls
      ? env->GetStaticFieldID(compat_cls, "DEFAULT_COMPATIBILITY_INFO",
                              "Landroid/content/res/CompatibilityInfo;")
      : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); compat_field = nullptr; }
  if (compat_field) {
    auto compat = env->GetStaticObjectField(compat_cls, compat_field);
    if (compat && data_ok) {
      if (!set_data("compatInfo", "Landroid/content/res/CompatibilityInfo;", compat))
        data_ok = false;
    } else if (env->ExceptionCheck()) {
      env->ExceptionClear();
    }
    if (compat) env->DeleteLocalRef(compat);
  }

  jobject result = nullptr;
  auto at_cls = env->FindClass("android/app/ActivityThread");
  auto current = at_cls
      ? env->GetStaticMethodID(at_cls, "currentActivityThread",
                               "()Landroid/app/ActivityThread;")
      : nullptr;
  auto thread = current ? env->CallStaticObjectMethod(at_cls, current) : nullptr;
  if (env->ExceptionCheck()) { env->ExceptionClear(); thread = nullptr; }
  bool created = false;
  if (thread && data_ok) {
    auto handle = env->GetMethodID(at_cls, "handleCreateService",
                                   "(Landroid/app/ActivityThread$CreateServiceData;)V");
    if (handle) {
      env->CallVoidMethod(thread, handle, data);
      created = !env->ExceptionCheck();
      if (!created) env->ExceptionClear();
    } else if (env->ExceptionCheck()) {
      env->ExceptionClear();
    }
  }
  if (created) {
    auto services_field = env->GetFieldID(at_cls, "mServices", "Landroid/util/ArrayMap;");
    auto services = services_field ? env->GetObjectField(thread, services_field) : nullptr;
    if (env->ExceptionCheck()) { env->ExceptionClear(); services = nullptr; }
    if (services) {
      auto map_cls = env->FindClass("android/util/ArrayMap");
      auto get = map_cls ? env->GetMethodID(map_cls, "get",
                                           "(Ljava/lang/Object;)Ljava/lang/Object;") : nullptr;
      auto instance = get ? env->CallObjectMethod(services, get, token) : nullptr;
      if (env->ExceptionCheck()) { env->ExceptionClear(); instance = nullptr; }
      if (instance) {
        auto service_cls = env->FindClass("android/app/Service");
        auto on_bind = service_cls
            ? env->GetMethodID(service_cls, "onBind",
                               "(Landroid/content/Intent;)Landroid/os/IBinder;")
            : nullptr;
        if (on_bind) {
          result = env->CallObjectMethod(instance, on_bind, intent);
          if (env->ExceptionCheck()) { env->ExceptionClear(); result = nullptr; }
        }
      }
    }
  }
  return result;
}

}  // namespace desk

extern "C" JNIEXPORT jint JNICALL Java_com_xrdroid_venture_XrRuntime_rendererSlot(
    JNIEnv* env, jclass, jstring service) {
  if (!service) return -1;
  const char* name = env->GetStringUTFChars(service, nullptr);
  if (!name) return -1;
  int slot = desk::renderer_slot(name);
  env->ReleaseStringUTFChars(service, name);
  return slot;
}
