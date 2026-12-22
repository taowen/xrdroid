// Internal interface shared by the engine runtime translation units.
//
// The implementation was originally one file (engine_runtime.cpp).  It is now
// split by responsibility into the modules under ../src:
//   engine_state.cpp      shared state, JNI/path helpers, launch configuration
//   process_env.cpp       cmdline/sandbox paths, role probes, runtime bootstrap
//   symbol_locator.cpp    ELF/zip symbol locator for Chromium/boringssl exports
//   seccomp_guard.cpp     seccomp-bpf syscall guard and PLT shield
//   engine_hooks.cpp      JNI registration hooks and property bridge
//   process_policy.cpp    UNIXProcess bridge, signal guard, conscrypt hooks
//   host_runtime.cpp      stub registry, compat state, crash log, host attach
//   framework_cache.cpp   Android Framework class/field/method cache (0x1816dc/0x182460)
//   capture_runtime.cpp   capture wait/notify state and ring counters
//   zygote_bridge.cpp     zygote preload helpers, credentials and SELinux label
//   stub_activity.cpp     VApp engine delegates and stub activity registry
//   renderer_proxy.cpp    WebView renderer init and AIBinder proxy
//   device_profile.cpp    debug.vdesk device profiles, WebJS/WebSummary and target Service dispatch
//   target_host.cpp       in-process target Application / Activity hosting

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
extern char g_target_apk[700];
extern char g_target_lib[700];
extern char g_app_class[256];
extern char g_svc_service_class[256];
extern int g_svc_start_id;
extern int g_renderer_ready;
extern jclass g_svc_args_class;
extern jmethodID g_svc_args_method;
extern bool g_target_apk_explicit;
extern bool g_target_lib_explicit;
extern bool g_target_app_class_explicit;

// --- engine_state.cpp: JNI / path helpers -----------------------------------
void jni_clear(JNIEnv* env);
bool jni_copy_string(JNIEnv* env, jstring str, char* out, size_t size);
jobject jni_call_object(JNIEnv* env, jobject obj, const char* name,
                        const char* sig, jvalue* args = nullptr);
jstring jni_call_string(JNIEnv* env, jobject obj, const char* name,
                        const char* sig);
bool context_get_data_dir(JNIEnv* env, jobject ctx, char* out, size_t size);
bool intent_get_string_extra(JNIEnv* env, jobject intent, const char* key,
                             char* out, size_t size);
void refresh_target_paths();
void ensure_dir(const char* path);
bool discover_target_apk_by_scan();
const char* activity_index_path();
void ensure_default_data_dir();
bool current_launch_intent(JNIEnv* env, jobject* out);
void apply_target_library_path();
bool engine_configure_from_intent(JNIEnv* env, jobject intent);
bool engine_configure_target(const char* package, const char* apk,
                             const char* lib_dir, const char* app_class,
                             const char* guest_data_dir,
                             const char* host_package,
                             const char* host_data_dir,
                             const char* profile);
bool engine_prepare_stub_reentry(JNIEnv* env);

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
bool engine_set_process_cmdline(const char* value);
bool raw_path_exists(const char* path);
void engine_publish_cmdline_marker(const char* fallback);
const char* sandbox_root();
const char* rewrite_data_path(const char* path, char* out, size_t out_size);
int parse_stub_pid_from_cmdline();
const char* stub_role_from_cmdline();
int is_host_process();
int host_probe();
void init_runtime();
void init_runtime_second();
void register_path_filter(bool (*filter)(const char*, char*, size_t));
bool data_path_filter(const char* path, char* out, size_t out_size);

// --- seccomp_guard.cpp ------------------------------------------------------
extern thread_local int tls_virtual_uid;
extern thread_local int tls_virtual_gid;
int init_seccomp_arm();
int arm_plt_shield(int bits, int mode);

// --- engine_hooks.cpp -------------------------------------------------------
void init_engine_tables();
void bind_env(JavaVM* vm);
int init_capture_decoder(JNIEnv* env);
int init_capture_recorder(JNIEnv* env);
int init_host_hooks(JNIEnv* env);
int init_art_bridge(JNIEnv* env);
const char* jni_registration_error();
void property_bridge_publish_pid(int pid);
void init_property_bridge(JNIEnv* env);

// --- process_policy.cpp -----------------------------------------------------
void init_signal_guard(JNIEnv* env);
void init_process_policy(JNIEnv* env);

// --- framework_cache.cpp ----------------------------------------------------
// Android Framework class/field/method cache (0x1816dc / 0x182460).
void framework_cache_init(JNIEnv* env);
jclass framework_find_class(JNIEnv* env, const char* name);
jmethodID framework_get_dynamic_method(JNIEnv* env, const char* class_name,
                                       const char* method_name,
                                       bool* out_static, char* out_descriptor,
                                       size_t out_size);
jmethodID framework_get_method(JNIEnv* env, const char* class_name,
                               const char* name, const char* sig,
                               bool is_static, bool seed_only = false);
jfieldID framework_get_field(JNIEnv* env, const char* class_name,
                             const char* name, const char* sig,
                             bool is_static);

// --- host_runtime.cpp -------------------------------------------------------
void set_stub_registry_enabled(bool enabled);
int stub_registry_ready();
int alloc_stub_slot();
void select_stub_slot(int slot);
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
void restore_zygote_state();
int write_selinux_context(const char* context);

// --- stub_activity.cpp ------------------------------------------------------
int unbox_int(JNIEnv* env, jobject obj);
int engine_lookup_act_idx(const char* group, const char* component, int pid,
                          char* out, size_t size);
int engine_read_cmdline(char* out, size_t size);
void engine_stub_reentry();
int engine_stub_register_current(JNIEnv* env);
jobject engine_app_init(JNIEnv* env, jobject app);
void engine_stub_attach_current(JNIEnv* env);
int engine_stub_register_activity(JNIEnv* env, jobject activity, int hint);
int engine_stub_activity_index(JNIEnv* env, jobject activity);
int engine_stub_unregister_activity(JNIEnv* env, jobject activity);
int engine_stub_set_current_activity(JNIEnv* env, jobject activity);
void engine_stub_set_pending_root_slot(int slot);
jobjectArray engine_stub_registered_activities(JNIEnv* env);
void engine_stub_activity_result(JNIEnv* env, int request_code,
                                 int result_code, jobject data, int* flags);
void engine_stub_permission_result(JNIEnv* env, int request_code,
                                   jobject permissions, jobject grants);
int engine_stub_lifecycle_index();
void engine_stub_permission_record(int activity_index, int request_code);
int engine_stub_permission_index(int request_code);
jobject engine_stub_find_activity(JNIEnv* env, int index);
int engine_stub_slot_of_activity(JNIEnv* env, jobject activity);
int engine_stub_slot_of_token(JNIEnv* env, jobject token);
jobject engine_stub_token_for_index(JNIEnv* env, int index);
void engine_stub_permission_discard(int request_code);
jobject current_stub_activity(JNIEnv* env);
bool target_host_deliver_pending_result(JNIEnv* env, int request_code,
                                        int result_code, jobject data);
bool target_host_deliver_pending_result_for(JNIEnv* env, jobject host,
                                            int request_code, int result_code,
                                            jobject data);
void target_host_clear_pending_results(JNIEnv* env, jobject host);
int stub_activity_index_from_instance(JNIEnv* env, jobject activity);
bool engine_stub_host_registered(JNIEnv* env, jobject host);
void engine_stub_lifecycle_one(JNIEnv* env, jobject activity);
void engine_stub_lifecycle_two(JNIEnv* env, jobject activity);
int engine_renderer_init(JNIEnv* env, jobject view, const char* package,
                         const char* profile, const char* process_name);

// --- renderer_proxy.cpp -----------------------------------------------------
jobject engine_renderer_bind(JNIEnv* env, jobject service, jobject intent);

// --- target_host.cpp --------------------------------------------------------
bool target_host_launch(JNIEnv* env);
bool target_host_last_launch_ok();
bool target_host_dispatch_receiver(JNIEnv* env, jobject host_context,
                                   jstring receiver_name, jobject original_intent,
                                   jobject envelope);
void target_host_on_resume(JNIEnv* env, jobject host);
void target_host_on_pause(JNIEnv* env, jobject host);
bool target_host_on_activity_result(JNIEnv* env, jobject host, int request_code,
                                    int result_code, jobject data);
bool target_host_on_permission_result(JNIEnv* env, jobject host,
                                      int request_code, jobject permissions,
                                      jobject grants);
jobject target_host_on_touch(JNIEnv* env, jobject host, jobject event);
jobject target_host_on_back(JNIEnv* env, jobject host);

// --- device_profile.cpp -----------------------------------------------------
int engine_profile_metrics(const char* name, int* width, int* height,
                           int* density);
int engine_profile_summary(const char* name, char* out, size_t size);
int engine_profile_user_agent(const char* name, char* out, size_t size);
int engine_profile_webjs(const char* name, char* out, size_t size);
int engine_profile_websummary(const char* name, char* out, size_t size);
void engine_stub_svc_args(JNIEnv* env, jobject args, int code,
                          jobject service_obj);
bool engine_stub_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                              const char* cls, int start_id);
bool engine_stub_stop_service_instance(JNIEnv* env, jobject service);
bool engine_stub_stop_service_by_name(JNIEnv* env, const char* cls,
                                      int start_id);
void engine_stub_service_complete(JNIEnv* env, int start_id,
                                  jobject completion_obj = nullptr);
int engine_stub_service_ref_count(const char* cls);
jclass target_load_helper_class(JNIEnv* env, jobject host,
                                const char* dotted_name);

// --- symbol_locator.cpp -----------------------------------------------------
int engine_locate_symbols(const char* library, uint64_t out[6], char* error,
                          size_t error_size);
int engine_locate_symbols_from_apk(const char* apk, const char* entry,
                                   uint64_t out[6], char* error,
                                   size_t error_size);

}  // namespace desk
