// Internal interface shared by the engine runtime translation units.
//
// The implementation was originally one file (engine_runtime.cpp).  It is now
// split by responsibility into the modules under ../src:
//   engine_state.cpp      shared state, JNI/path helpers, launch configuration
//   process_env.cpp       cmdline/sandbox paths, role probes, runtime bootstrap
//   symbol_locator.cpp    ELF/zip symbol locator for Chromium/boringssl exports
//   seccomp_guard.cpp     seccomp-bpf syscall guard
//   engine_hooks.cpp      JNI registration hooks and property bridge
//   process_policy.cpp    UNIXProcess bridge, signal guard, conscrypt hooks
//   host_runtime.cpp      stub registry, compat state, crash log, host attach
//   framework/cache.cpp   Android Framework class/field/method cache (0x1816dc/0x182460)
//   capture_runtime.cpp   capture wait/notify state and ring counters
//   zygote_bridge.cpp     zygote preload helpers, credentials and SELinux label
//   stub_activity.cpp     VApp engine delegates and stub activity registry
//   renderer_proxy.cpp    WebView renderer init and Framework binding
//   device_profile.cpp    debug.vdesk device profiles, WebJS/WebSummary
//   service/              target Service dispatch and framework integration
//   host/                 in-process target Application / Activity hosting

#pragma once

#include "vapp_native.h"
#include "capture_parser.h"
#include "manifest_parse.h"

#include <android/api-level.h>
#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <cstdarg>
#include <cstdint>
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/futex.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <string>
#include <sys/system_properties.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/ucontext.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace desk {

// --- engine_state.cpp: shared state -----------------------------------------
extern char g_data_dir[512];
extern char g_engine_root[600];
extern char g_target_package[256];
extern char g_target_profile[128];
extern char g_target_apk[1024];
extern char g_target_lib[700];
extern char g_app_class[256];
extern char g_slot_target[512];  // 0x2958cc stores the getTarget() string in 0x200 bytes
extern char g_slot_process[256];  // 0x2952b4 stores the getProcName() string in 0x100 bytes
extern jclass g_svc_args_class;
extern jmethodID g_svc_args_method;
extern bool g_target_apk_explicit;
extern bool g_target_app_class_explicit;

// --- engine_state.cpp: JNI / path helpers -----------------------------------
void jni_clear(JNIEnv* env);
bool jni_copy_string(JNIEnv* env, jstring str, char* out, size_t size);
jobject jni_call_object(JNIEnv* env, jobject obj, const char* name,
                        const char* sig, jvalue* args = nullptr);
jstring jni_call_string(JNIEnv* env, jobject obj, const char* name,
                        const char* sig);
void initialize_application_paths(JNIEnv* env, jobject app);
void refresh_target_paths();
jobject engine_application_global(JNIEnv* env);
void cache_application_global(JNIEnv* env, jobject app);
bool context_package_name(JNIEnv* env, jobject ctx, char* out, size_t size);
bool renderer_data_dir(JNIEnv* env, jobject ctx, char* out, size_t size);
bool intent_get_string_extra(JNIEnv* env, jobject intent, const char* key,
                             char* out, size_t size);
void ensure_dir(const char* path);
void ensure_default_data_dir();
bool current_launch_intent(JNIEnv* env, jobject* out);
bool engine_configure_from_intent(JNIEnv* env, jobject intent);
bool engine_prepare_stub_reentry(JNIEnv* env);

namespace host {
// 0x2e0a5c: build the endpoint table and run the install groups in order.
bool install_hook_groups(JNIEnv* env, jobject app, const char* role, const char* guest);
}

// --- process_env.cpp --------------------------------------------------------
extern int g_stub_registry_enabled;
extern int g_compat_initialized;
extern int g_compat_capture_enabled;
extern int g_compat_api_level;
extern int g_compat_version;
extern int g_compat_extra[4];
extern int g_stub_pid;
extern char g_stub_role[8];
extern int g_property_bridge_connected;
extern int g_property_bridge_pid;

int read_cmdline_raw(char* buf, size_t size);
void cache_self_cmdline();
int is_host_process();
bool host_data_root(char* out, size_t size);
bool host_files_root(char* out, size_t size);
bool build_private_path(const char* name, char* out, size_t size);
bool build_host_data_path(const char* name, char* out, size_t size);
bool write_cmdline_marker(const char* value);
bool write_text_file(const char* path, const char* value);
bool engine_set_process_cmdline(const char* value);
bool raw_path_exists(const char* path);
void engine_publish_cmdline_marker(const char* fallback);
const char* sandbox_root();
void guest_temp_root(char* out, size_t size);
const char* rewrite_data_path(const char* path, char* out, size_t out_size, bool read_library);
int parse_stub_pid_from_cmdline();
const char* stub_role_from_cmdline();
const char* engine_native_role();
int engine_native_slot();
bool is_wvr_process();
const char* engine_slot_target();
void notify_app_init_ready();
bool wait_app_init(const char* name, int timeout_ms);
void alias_loaded_libraries();
void start_worker_heartbeat(const char* role, const char* suffix, const char* pool_dir, int slot);
bool install_engine_hooks(JNIEnv* env, jobject app, const char* role, int slot,
                          const char* guest);
int is_host_process();
int host_probe();
void init_runtime();
void register_path_filter(bool (*filter)(const char*, char*, size_t));
bool data_path_filter(const char* path, char* out, size_t out_size);

// --- seccomp_guard.cpp ------------------------------------------------------
long raw_syscall(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
int current_virtual_uid();
int current_virtual_gid();
int real_uid();
bool init_seccomp_arm_with_diag(char* out, size_t size);

// --- engine_hooks.cpp -------------------------------------------------------
int init_capture_decoder(JNIEnv* env);
int init_capture_recorder(JNIEnv* env);
int init_host_hooks(JNIEnv* env);
const char* jni_registration_error();
void property_bridge_publish_pid(int pid);
void init_property_bridge(JNIEnv* env);

// --- process_policy.cpp -----------------------------------------------------
void init_signal_guard(JNIEnv* env);
void init_process_policy(JNIEnv* env);

// --- framework/cache.cpp ----------------------------------------------------
// Android Framework class/field/method cache (0x1816dc / 0x182460).
void framework_cache_init(JNIEnv* env);
const char* framework_cache_status();
jclass framework_find_class(JNIEnv* env, const char* name);
jmethodID framework_get_dynamic_method(JNIEnv* env, const char* class_name,
                                       const char* method_name,
                                       bool* out_static, char* out_descriptor,
                                       size_t out_size, jint* out_count = nullptr);
jmethodID framework_get_method(JNIEnv* env, const char* class_name,
                               const char* name, const char* sig,
                               bool is_static, bool seed_only = false);
jfieldID framework_get_field(JNIEnv* env, const char* class_name,
                             const char* name, const char* sig,
                             bool is_static);

// --- host_runtime.cpp -------------------------------------------------------
void set_stub_registry_enabled(bool enabled);
int stub_registry_ready();
int acquire_generation_lock();
void release_generation_lock(int fd);
void init_host_features();
void start_capture_thread();
int check_virtual_permissions(JNIEnv* env);
bool check_sandbox_stamp();
void enter_host_attach(JNIEnv* env);

// --- platform_jni_registration.cpp ---
int engine_exempt_hidden_api(JNIEnv* env);

// --- capture_runtime.cpp ----------------------------------------------------
int capture_wait_prepare(const char* name);
void capture_cond_timedwait(int op, CaptureSharedState* state, int unused,
                            uint32_t generation, const timespec* deadline,
                            int flags);
void release_slot_object(void* object);
void engine_release_capture_mappings();

// --- zygote_bridge.cpp ------------------------------------------------------
bool zygote_preload_allowed();
bool zygote_preload_class_name(char* out, size_t size);
jobject zygote_current_application(JNIEnv* env);
jobject zygote_application_info(JNIEnv* env);
jobject zygote_class_loader(JNIEnv* env);
void set_virtual_uid(int uid);
void set_virtual_gid(int gid);
void register_selinux_context_path(const char* path);
void restore_zygote_state();
int write_selinux_context(const char* context);

// Per-process virtual identity and /proc path virtualization.
bool init_process_identity();
bool virtual_identity_active();
const char* virtualize_host_path(const char* path, char* out, size_t out_size);
bool refresh_virtual_maps();
bool refresh_virtual_mountinfo();

void configure_quota(int statfs_data_mb, int statfs_system_mb, int memory_mb);

// --- stub_activity.cpp ------------------------------------------------------
int engine_read_cmdline(char* out, size_t size);
bool engine_dispatch_activity(JNIEnv* env, jobject stub);
bool engine_select_stub(JNIEnv* env, jobject activity);
int engine_unregister_stub(JNIEnv* env, jobject activity, bool preserve_requests = false);
jobject engine_app_init(JNIEnv* env, jobject app);
jobject engine_vhost_app_init(JNIEnv* env, jobject app);
void ensure_native_service();
void remember_pool_path(const char* path);
void engine_stub_activity_result(JNIEnv* env, int request_code,
                                 int result_code, jobject data);
void engine_stub_permission_result(JNIEnv* env, int request_code,
                                   jobject permissions, jobject grants);
int engine_current_stub_slot();
jobject engine_stub_find_activity(JNIEnv* env, int index);
// 0x291c1c -> 0x29493c: Activity.mToken field (DAT_00358ab8) read as a local ref.
jobject engine_stub_activity_token(JNIEnv* env, jobject activity);
int engine_stub_slot_of_activity(JNIEnv* env, jobject activity);
bool engine_bind_activity(JNIEnv* env, jobject activity, jobject token, int index);
void engine_retire_activity(JNIEnv* env, jobject activity, jobject token, int index);
int engine_stub_slot_of_token(JNIEnv* env, jobject token);
jobject engine_stub_token_for_index(JNIEnv* env, int index);
jobject current_stub_activity(JNIEnv* env);
bool engine_stub_host_registered(JNIEnv* env, jobject host);
int engine_renderer_init(JNIEnv* env, jobject view, const char* package,
                         const char* profile, const char* process_name);

// --- renderer_proxy.cpp -----------------------------------------------------
jobject engine_renderer_bind(JNIEnv* env, jobject service, jobject intent);

// --- host/ --------------------------------------------------------
bool target_host_launch(JNIEnv* env, jobject host, jobject stub_intent);
bool target_host_dispatch_receiver(JNIEnv* env, jobject host_context,
                                   jstring receiver_name, jobject original_intent,
                                   jobject envelope, jobject stub);
void schedule_host_lifecycle(JNIEnv* env, jint event);
bool target_host_on_activity_result(JNIEnv* env, int token_slot,
                                    int request_code, int result_code, jobject data);
bool target_host_on_permission_result(JNIEnv* env, int token_slot,
                                      int request_code, jobject permissions,
                                      jobject grants);

// --- device_profile.cpp -----------------------------------------------------
// Resolved device profile (static p1..p9 table or devcfg/profiles.json entry).
// Field set matches Sanbuff 1.6's packed profile struct (0x194e18 / 0x19150c).
struct TargetProfile {
  std::string id, model, brand, manufacturer, device, product, board,
      fingerprint, build_id, display_id, version_release, version_incremental,
      security_patch, gpu_vendor, gpu_renderer, timezone, locale, web_ua,
      web_platform;
  int scr_w = 0, scr_h = 0, dpi = 0, wnd_w = 0, wnd_h = 0;
  int cores = 0, mem_mb = 0, audio_rate = 0, audio_frames = 0;
  long storage_total_mb = 0, storage_free_mb = 0;
};

bool profile_is_native(const char* name);
bool resolve_target_profile(const char* name, TargetProfile* out);
int engine_profile_metrics(const char* name, int* width, int* height,
                           int* density);
int engine_profile_summary(const char* name, char* out, size_t size);
int engine_profile_user_agent(const char* name, char* out, size_t size);
int engine_profile_webjs(const char* name, char* out, size_t size);
int engine_profile_websummary(const char* name, char* out, size_t size);

// --- profile_apply.cpp (0x190ab4..0x19446c, 0x199018..0x1998c8) --------------
// Applies the active target profile to the running process: inline property
// area write, android.os.Build / Build$VERSION reflection, DisplayMetrics,
// AudioSystem native output rate/frames, cpu sysfs redirect files and the
// debug.vdesk.fp_inline-gated GL/sysconf/statfs hooks.
void target_profile_apply(JNIEnv* env, jobject app);
void target_profile_apply_display(JNIEnv* env, jobject app);
const char* target_profile_name();
bool target_profile_fp_inline();
void target_profile_write_cpu_files();
void target_profile_install_hooks(bool allow_gl);

// --- profile_hooks.cpp --------------------------------------------------------
void profile_install_gl_hooks(const char* vendor, const char* renderer);
void profile_install_sysconf_hook(int cores, int memory_mb);
void profile_install_statfs_hook(long total_mb, long free_mb);

// --- process_env.cpp: exact-path redirects (0x2ec31c, sysfs cpu nodes) --------
void register_redirect_path(const char* from, const char* to);

// --- symbol_locator.cpp -----------------------------------------------------
int engine_locate_symbols(const char* library, uint64_t out[6], char* error,
                          size_t error_size);
int engine_locate_symbols_from_apk(const char* apk, const char* entry,
                                   uint64_t out[6], char* error,
                                   size_t error_size);

}  // namespace desk
