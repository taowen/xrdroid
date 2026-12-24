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

// 0x1bca38 resolves the provider ApplicationInfo. Use the system-selected
// package on PICO, where com.google.android.webview is not installed.
jobject renderer_provider(JNIEnv* env) {
  auto webview = env->FindClass("android/webkit/WebView");
  if (!webview) return nullptr;
  auto current = env->GetStaticMethodID(webview, "getCurrentWebViewPackage",
                                        "()Landroid/content/pm/PackageInfo;");
  if (!current) return nullptr;
  auto provider = env->CallStaticObjectMethod(webview, current);
  if (env->ExceptionCheck() || !provider) return nullptr;
  auto info = env->GetObjectClass(provider);
  if (!info) return nullptr;
  auto app = env->GetFieldID(info, "applicationInfo", "Landroid/content/pm/ApplicationInfo;");
  return app ? env->GetObjectField(provider, app) : nullptr;
}

bool renderer_directory(const char* path) {
  if (mkdir(path, 0770) == 0) return true;
  struct stat info {};
  return errno == EEXIST && lstat(path, &info) == 0 && S_ISDIR(info.st_mode);
}
}  // namespace

// NC1 can query the renderer package but cannot adopt a worker launch Intent.
jstring renderer_package(JNIEnv* env) {
  char package[sizeof(g_target_package)];
  {
    std::lock_guard lock(renderer_mutex);
    snprintf(package, sizeof(package), "%s", g_target_package);
  }
  return env->NewStringUTF(package);
}

namespace {
struct RendererImage {
  char data[sizeof(g_data_dir)] = {};
  std::string base, root, apk, lib;

  bool prepare(JNIEnv* env, jobject view, const char* package, const char* profile) {
    // 0x2bcf38: Context.getDataDir().getPath() on the passed context.
    if (!env || !view || !package || !*package ||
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

  bool publish(const char* package, const char* profile, const char* process_name) const {
    std::lock_guard lock(renderer_mutex);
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
// TARGET_WV_SERVICE via Intent.getStringExtra (0x24de8c), initialise the
// sandboxed process and return the renderer connection IBinder.
jobject engine_renderer_bind(JNIEnv* env, jobject service, jobject intent) {
  if (!env || !service || !intent || strcmp(stub_role_from_cmdline(), "wvr") != 0)
    return nullptr;
  auto type = env->FindClass("com/sanbuff/stub/WebViewRendererStub");
  if (!type || !env->IsInstanceOf(service, type)) return nullptr;
  auto bind = env->GetMethodID(type, "bindRenderer",
      "(Landroid/content/pm/ApplicationInfo;Ljava/lang/String;Landroid/content/Intent;)Landroid/os/IBinder;");
  auto release = bind ? env->GetMethodID(type, "release", "()V") : nullptr;
  if (!release) return nullptr;
  auto intent_type = env->FindClass("android/content/Intent");
  if (!intent_type || !env->IsInstanceOf(intent, intent_type)) return nullptr;
  // 0x2bbff4 reads into fixed 0x100/0x40/0x100 buffers (truncating extras).
  char package[256] = {};
  char profile[kBindProfileSize] = {};
  char wv_service[256] = {};
  intent_get_string_extra(env, intent, "TARGET_PACKAGE", package,
                          sizeof(package));
  intent_get_string_extra(env, intent, "TARGET_PROFILE", profile,
                          sizeof(profile));
  intent_get_string_extra(env, intent, "TARGET_WV_SERVICE", wv_service,
                          sizeof(wv_service));
  if (!package[0]) return nullptr;
  if (!wv_service[0])
    snprintf(wv_service, sizeof(wv_service),
             "org.chromium.content.app.SandboxedProcessService0");
  auto name = env->NewStringUTF(wv_service);
  if (!name) return nullptr;
  char process_name[512];
  snprintf(process_name, sizeof(process_name),
           "com.google.android.webview:sandboxed_process0:%s:0", wv_service);
  RendererImage image;
  if (!image.prepare(env, service, package, profile)) return nullptr;
  auto provider = renderer_provider(env);
  if (env->ExceptionCheck() || !provider) return nullptr;
  // Android starts the external child in its own process. Never hold the
  // renderer lock across the bind or publish a failed request to NC1.
  auto binder = env->CallObjectMethod(service, bind, provider, name, intent);
  if (env->ExceptionCheck() || !binder) return nullptr;
  if (image.publish(package, profile, process_name)) {
    __android_log_print(ANDROID_LOG_INFO, "XrGame", "NC16 bound package=%s service=%s", package, wv_service);
    return binder;
  }
  env->CallVoidMethod(service, release);
  return nullptr;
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
