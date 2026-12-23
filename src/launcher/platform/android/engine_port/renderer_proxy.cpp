// WebView renderer initialization and Framework binding.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "xr_art.h"
#include "library_path.h"
#include <cstdio>

namespace desk {

// root `<dataDir>/virtual`, derive the target APK and lib paths,
// append the lib path to LD_LIBRARY_PATH, switch the SELinux bookkeeping
// label and initialise the host features.
int engine_renderer_init(JNIEnv* env, jobject view, const char* package,
                         const char* profile, const char* process_name) {
  // NC15 and NC16 share process globals with NC1. Only a renderer
  // process owns those globals for WebView initialization.
  if (!env || !view || !package || !*package || !host_probe())
    return -1;
  char data_dir[512] = {};
  if (!context_get_data_dir(env, view, data_dir, sizeof(data_dir)) ||
      !data_dir[0]) {
    if (g_data_dir[0])
      snprintf(data_dir, sizeof(data_dir), "%s", g_data_dir);
    else
      return -1;
  }
  snprintf(g_data_dir, sizeof(g_data_dir), "%s", data_dir);
  snprintf(g_target_package, sizeof(g_target_package), "%s", package);
  snprintf(g_target_profile, sizeof(g_target_profile), "%s",
           profile ? profile : "");
  refresh_target_paths();

  ensure_dir(g_data_dir);
  ensure_dir(g_engine_root);
  venture::xr_art::report_capabilities("renderer");
  if (append_library_path(g_target_lib) == PathUpdate::failed) return -1;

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
  auto intent_type = env->FindClass("android/content/Intent");
  if (!intent_type || !env->IsInstanceOf(intent, intent_type)) return nullptr;
  char package[256] = {};
  char profile[128] = {};
  char wv_service[256] = {};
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
  char process_name[512];
  snprintf(process_name, sizeof(process_name),
           "com.google.android.webview:sandboxed_process0:%s:0", wv_service);
  if (engine_renderer_init(env, service, package, profile, process_name) != 0)
    return nullptr;
  // Return the provider's published Binder. Android owns creation and
  // teardown of the isolated service, including its external-service UID.
  auto type = env->FindClass("com/sanbuff/stub/WebViewRendererStub");
  if (!type || !env->IsInstanceOf(service, type)) return nullptr;
  auto bind = env->GetMethodID(type, "bindRenderer",
      "(Ljava/lang/String;Landroid/content/Intent;)Landroid/os/IBinder;");
  auto name = bind ? env->NewStringUTF(wv_service) : nullptr;
  return name ? env->CallObjectMethod(service, bind, name, intent) : nullptr;
}

}  // namespace desk
