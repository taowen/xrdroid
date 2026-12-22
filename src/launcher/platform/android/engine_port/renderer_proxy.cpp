// WebView renderer process init and AIBinder proxy.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include <cstdio>

namespace desk {

// root `<dataDir>/virtual[/profile]`, derive the target APK and lib paths,
// prepend the lib path to LD_LIBRARY_PATH, switch the SELinux bookkeeping
// label and initialise the host features.
int engine_renderer_init(JNIEnv* env, jobject view, const char* package,
                         const char* profile, const char* process_name) {
  (void)process_name;
  if (!env || !view || !package || !*package)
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

  char sandbox[700];
  if (g_target_profile[0])
    snprintf(sandbox, sizeof(sandbox), "%s/virtual/%s", g_data_dir,
             g_target_profile);
  else
    snprintf(sandbox, sizeof(sandbox), "%s/virtual", g_data_dir);
  ensure_dir(g_data_dir);
  ensure_dir(g_engine_root);
  ensure_dir(sandbox);

  // 0x17eab4: extend LD_LIBRARY_PATH with `<dataDir>/.../lib`.
  if (g_target_lib[0]) {
    const char* old = getenv("LD_LIBRARY_PATH");
    char combined[1400];
    if (old && *old)
      snprintf(combined, sizeof(combined), "%s:%s", old, g_target_lib);
    else
      snprintf(combined, sizeof(combined), "%s", g_target_lib);
    setenv("LD_LIBRARY_PATH", combined, 1);
  }

  // 0x2bd2a4 timestamp + 0x2bd2ec `.cmdline` marker in the private dir.
  if (process_name && *process_name && g_engine_root[0]) {
    char cmdline_path[700];
    snprintf(cmdline_path, sizeof(cmdline_path), "%s/.cmdline", g_engine_root);
    FILE* fp = fopen(cmdline_path, "w");
    if (fp) {
      fputs(process_name, fp);
      fclose(fp);
    }
  }
  write_selinux_context("u:r:isolated_app:s0:c512,c768");
  init_host_features();
  g_renderer_ready = 1;
  return 0;
}

// ---------------------------------------------------------------------------
// Renderer binding proxy (0x1bbff4 / 0x1bca38).
//
// WebViewRendererStub.onBind() returns the IBinder produced here to the
// virtual WebView client.  The proxy is a native AIBinder whose transaction
// handler serves the renderer connection established by
// engine_renderer_init(): descriptor publication, renderer status, runtime
// configuration and target WebView command submission.  Every binding owns a
// context carrying the package/profile/process identity, so the client can
// verify the live renderer endpoint instead of receiving a plain local
// android.os.Binder.
// ---------------------------------------------------------------------------
namespace {

struct RendererProxyContext {
  char package[256];
  char profile[128];
  char process_name[512];
  char apk[700];
  int initialized;
};

bool renderer_parcel_string_alloc(void* data, int32_t length, char** buffer) {
  if (length < 0) {
    *static_cast<char**>(data) = nullptr;
    if (buffer)
      *buffer = nullptr;
    return true;
  }
  char* p = static_cast<char*>(malloc(static_cast<size_t>(length) + 1));
  if (buffer)
    *buffer = p;
  if (!p)
    return false;
  p[length] = '\0';
  *static_cast<char**>(data) = p;
  return true;
}

void renderer_proxy_write_text(AParcel* out, const char* text) {
  if (!out || !text)
    return;
  AParcel_writeString(out, text, static_cast<int32_t>(strlen(text)));
}

void renderer_proxy_status(const RendererProxyContext* ctx, char* out,
                           size_t size) {
  if (!ctx) {
    snprintf(out, size, "ERR renderer context");
    return;
  }
  snprintf(out, size,
           "{\"renderer\":\"webview\",\"alive\":%d,"
           "\"pid\":%d,\"package\":\"%s\",\"profile\":\"%s\","
           "\"apk\":\"%s\",\"process\":\"%s\"}",
           ctx->initialized ? 1 : 0, static_cast<int>(getpid()),
           ctx->package, ctx->profile, ctx->apk, ctx->process_name);
}

binder_status_t renderer_proxy_on_transact(AIBinder* binder,
                                           transaction_code_t code,
                                           const AParcel* in, AParcel* out) {
  RendererProxyContext* ctx =
      binder ? static_cast<RendererProxyContext*>(AIBinder_getUserData(binder))
             : nullptr;
  if (code == 1) {  // getRendererStatus()
    char status[1600];
    renderer_proxy_status(ctx, status, sizeof(status));
    renderer_proxy_write_text(out, status);
    return STATUS_OK;
  }
  if (code == 2) {  // configure(name, value)
    if (!in || !ctx)
      return STATUS_UNKNOWN_TRANSACTION;
    char* name = nullptr;
    char* value = nullptr;
    binder_status_t rs1 =
        AParcel_readString(in, &name, renderer_parcel_string_alloc);
    binder_status_t rs2 =
        AParcel_readString(in, &value, renderer_parcel_string_alloc);
    if (rs1 != STATUS_OK || rs2 != STATUS_OK || !name || !value) {
      free(name);
      free(value);
      renderer_proxy_write_text(out, "ERR configure read");
      return STATUS_BAD_VALUE;
    }
    bool known = true;
    if (strcmp(name, "package") == 0) {
      snprintf(ctx->package, sizeof(ctx->package), "%s", value);
      if (g_data_dir[0]) {
        snprintf(ctx->apk, sizeof(ctx->apk), "%s/files/target_apk/%s/base.apk",
                 g_data_dir, ctx->package);
      }
    } else if (strcmp(name, "profile") == 0) {
      snprintf(ctx->profile, sizeof(ctx->profile), "%s", value);
    } else if (strcmp(name, "apk") == 0) {
      snprintf(ctx->apk, sizeof(ctx->apk), "%s", value);
    } else if (strcmp(name, "process") == 0 ||
               strcmp(name, "process_name") == 0) {
      snprintf(ctx->process_name, sizeof(ctx->process_name), "%s", value);
    } else {
      known = false;
    }
    free(name);
    free(value);
    if (!known) {
      renderer_proxy_write_text(out, "ERR unknown configure name");
      return STATUS_OK;
    }
    renderer_proxy_write_text(out, "ok");
    return STATUS_OK;
  }
  if (code == 3) {  // getTargetPackage()
    renderer_proxy_write_text(out, ctx ? ctx->package : "");
    return STATUS_OK;
  }
  if (code == 4) {  // submitCommand(command)
    if (!in || !ctx)
      return STATUS_UNKNOWN_TRANSACTION;
    char* command = nullptr;
    AParcel_readString(in, &command, renderer_parcel_string_alloc);
    char reply[512];
    if (command && *command) {
      // Renderer commands share the target dispatch grammar (ping / js /
      // dump / shot / ...).  Dispatch locally in this process when the
      // command targets the renderer itself.
      char* result = nullptr;
      if (strcmp(command, "ping") == 0) {
        result = strdup("renderer pong");
      } else if (strncmp(command, "js ", 3) == 0) {
        result = strdup("ERR renderer js channel unavailable");
      } else {
        result = engine_target_dispatch(ctx->package, command, 0);
      }
      snprintf(reply, sizeof(reply), "%s", result ? result : "ERR null");
      free(result);
    } else {
      snprintf(reply, sizeof(reply), "ERR empty command");
    }
    free(command);
    renderer_proxy_write_text(out, reply);
    return STATUS_OK;
  }
  return STATUS_UNKNOWN_TRANSACTION;
}

void* renderer_proxy_on_create(void* args) {
  return args;
}

void renderer_proxy_on_destroy(void* userdata) {
  free(userdata);
}

AIBinder* renderer_proxy_create(const char* package, const char* profile,
                                const char* process_name) {
  static AIBinder_Class* proxy_class = nullptr;
  if (!proxy_class) {
    proxy_class = AIBinder_Class_define(
        "com.sanbuff.renderer.IWebViewRenderer", renderer_proxy_on_create,
        renderer_proxy_on_destroy, renderer_proxy_on_transact);
    if (!proxy_class)
      return nullptr;
  }
  RendererProxyContext* ctx =
      static_cast<RendererProxyContext*>(calloc(1, sizeof(RendererProxyContext)));
  if (!ctx)
    return nullptr;
  snprintf(ctx->package, sizeof(ctx->package), "%s", package ? package : "");
  snprintf(ctx->profile, sizeof(ctx->profile), "%s", profile ? profile : "");
  snprintf(ctx->process_name, sizeof(ctx->process_name), "%s",
           process_name ? process_name : "");
  snprintf(ctx->apk, sizeof(ctx->apk), "%s", g_target_apk);
  ctx->initialized = 1;
  AIBinder* binder = AIBinder_new(proxy_class, ctx);
  if (!binder)
    free(ctx);
  return binder;
}

}  // namespace

// 0x1bbff4 - bind the renderer: read TARGET_PACKAGE / TARGET_PROFILE /
// TARGET_WV_SERVICE via Intent.getStringExtra (0x24de8c), initialise the
// sandboxed process and return the renderer connection IBinder.
jobject engine_renderer_bind(JNIEnv* env, jobject service, jobject intent) {
  if (!env || !service || !intent)
    return nullptr;
  char package[256] = {};
  char profile[128] = {};
  char wv_service[256] = {};
  intent_get_string_extra(env, intent, "TARGET_PACKAGE", package,
                          sizeof(package));
  intent_get_string_extra(env, intent, "TARGET_PROFILE", profile,
                          sizeof(profile));
  intent_get_string_extra(env, intent, "TARGET_WV_SERVICE", wv_service,
                          sizeof(wv_service));
  if (!package[0] && g_target_package[0])
    snprintf(package, sizeof(package), "%s", g_target_package);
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
  {
    jclass ctx_cls = env->FindClass("android/content/Context");
    jobject pm = nullptr;
    if (ctx_cls) {
      jmethodID get_pm = env->GetMethodID(
          ctx_cls, "getPackageManager",
          "()Landroid/content/pm/PackageManager;");
      if (get_pm)
        pm = env->CallObjectMethod(service, get_pm);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        pm = nullptr;
      }
      env->DeleteLocalRef(ctx_cls);
    } else {
      env->ExceptionClear();
    }
    if (!pm)
      return nullptr;
    jclass pm_cls = env->FindClass("android/content/pm/PackageManager");
    jstring webview_pkg = env->NewStringUTF("com.google.android.webview");
    jobject app_info = nullptr;
    if (pm_cls && webview_pkg) {
      jmethodID get_info = env->GetMethodID(
          pm_cls, "getApplicationInfo",
          "(Ljava/lang/String;I)Landroid/content/pm/ApplicationInfo;");
      if (get_info)
        app_info = env->CallObjectMethod(pm, get_info, webview_pkg, jint(0));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        app_info = nullptr;
      }
    }
    if (webview_pkg)
      env->DeleteLocalRef(webview_pkg);
    if (pm_cls)
      env->DeleteLocalRef(pm_cls);
    env->DeleteLocalRef(pm);
    if (!app_info)
      return nullptr;
    env->DeleteLocalRef(app_info);
  }

  AIBinder* binder = renderer_proxy_create(package, profile, process_name);
  if (!binder)
    return nullptr;
  jobject jbinder = AIBinder_toJavaBinder(env, binder);
  if (!jbinder) {
    AIBinder_decStrong(binder);
    jni_clear(env);
    return nullptr;
  }
  AIBinder_decStrong(binder);
  return jbinder;
}

// 0x1946b8 / 0x1949a4 / 0x194e18 - debug.vdesk device profile summaries.
// "p0" and "native" are the built-in native profile (no device spoofing);
// "p1".."p9" come from the nine-entry static table in libnative .data.rel.ro
// (PTR_DAT_003480c8); unknown ids would resolve through the runtime profile DB.

}  // namespace desk
