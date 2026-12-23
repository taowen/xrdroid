// WebView renderer initialization and Framework binding.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "xr_art.h"
#include "library_path.h"
#include <cstdio>
#include <cerrno>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/stat.h>

namespace desk {

namespace {
std::mutex renderer_mutex;

bool valid_component(const char* value, size_t capacity) {
  return strlen(value) < capacity && !strpbrk(value, "/:") &&
         strcmp(value, ".") != 0 && strcmp(value, "..") != 0;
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

// 0x1bccf4 uses a profile-specific data root but a package-wide image.
int engine_renderer_init(JNIEnv* env, jobject view, const char* package,
                         const char* profile, const char* process_name) {
  // NC15 and NC16 share process globals with NC1. Only a renderer
  // process owns those globals for WebView initialization.
  if (!env || !view || !package || !*package || !host_probe())
    return -1;
  if (!profile) profile = "";
  if (!valid_component(package, sizeof(g_target_package)) ||
      !valid_component(profile, sizeof(g_target_profile))) return -1;
  char data[sizeof(g_data_dir)] = {};
  if (!renderer_data_dir(env, view, data, sizeof(data)) || !data[0]) return -1;
  venture::xr_art::report_capabilities("renderer");
  std::lock_guard lock(renderer_mutex);
  try {
    const std::string base = std::string(data) + "/virtual";
    const std::string root = *profile ? base + "/" + profile : base;
    const std::string image = std::string(data) + "/files/target_apk/" + package;
    const std::string apk = image + "/base.apk";
    const std::string lib = image + "/lib";
    if (root.size() >= sizeof(g_engine_root) || apk.size() >= sizeof(g_target_apk) ||
        lib.size() >= sizeof(g_target_lib)) return -1;
    if (!prepare_image_paths(lib, [&] {
          return renderer_directory(base.c_str()) && (!*profile || renderer_directory(root.c_str()));
        })) return -1;
    // Only publish after directory creation and path installation both succeed.
    snprintf(g_data_dir, sizeof(g_data_dir), "%s", data);
    snprintf(g_engine_root, sizeof(g_engine_root), "%s", root.c_str());
    snprintf(g_target_package, sizeof(g_target_package), "%s", package);
    snprintf(g_target_profile, sizeof(g_target_profile), "%s", profile);
    snprintf(g_target_apk, sizeof(g_target_apk), "%s", apk.c_str());
    snprintf(g_target_lib, sizeof(g_target_lib), "%s", lib.c_str());
  } catch (const std::exception&) {
    return -1;
  }

  // 0x2bd2a4 timestamp + 0x2bd2ec `.cmdline` marker in the private dir.
  if (process_name && *process_name)
    write_cmdline_marker(process_name);
  write_selinux_context("u:r:isolated_app:s0:c512,c768");
  init_host_features();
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
      "(Ljava/lang/String;Landroid/content/Intent;)Landroid/os/IBinder;");
  if (!bind) return nullptr;
  auto intent_type = env->FindClass("android/content/Intent");
  if (!intent_type || !env->IsInstanceOf(intent, intent_type)) return nullptr;
  // Preserve an overflow byte so NC16 cannot silently select a truncated name.
  char package[sizeof(g_target_package) + 1] = {};
  char profile[sizeof(g_target_profile) + 1] = {};
  char wv_service[256 + 1] = {};
  intent_get_string_extra(env, intent, "TARGET_PACKAGE", package,
                          sizeof(package));
  intent_get_string_extra(env, intent, "TARGET_PROFILE", profile,
                          sizeof(profile));
  intent_get_string_extra(env, intent, "TARGET_WV_SERVICE", wv_service,
                          sizeof(wv_service));
  if (!package[0])
    return nullptr;
  if (!wv_service[0])
    snprintf(wv_service, sizeof(wv_service),
             "org.chromium.content.app.SandboxedProcessService0");
  // Validate the entire request before NC16 publishes the NC15 image.
  constexpr std::string_view prefix = "org.chromium.content.app.SandboxedProcessService";
  std::string_view child(wv_service);
  if (child.size() >= 256 || !child.starts_with(prefix)) return nullptr;
  child.remove_prefix(prefix.size());
  if (child.empty() || child.find_first_not_of("0123456789") != child.npos) return nullptr;
  auto name = env->NewStringUTF(wv_service);
  if (!name) return nullptr;
  char process_name[512];
  snprintf(process_name, sizeof(process_name),
           "com.google.android.webview:sandboxed_process0:%s:0", wv_service);
  if (engine_renderer_init(env, service, package, profile, process_name) != 0)
    return nullptr;
  // Return the provider's published Binder. Android owns creation and
  // teardown of the isolated service, including its external-service UID.
  return env->CallObjectMethod(service, bind, name, intent);
}

}  // namespace desk
