// Internal interface shared by the native platform JNI translation units.
//
// The implementation was originally one file (platform_jni.cpp).  It is now
// split by responsibility into the modules under ../src:
//   platform_state.cpp            catalog tables, target registry, sessions, JSON
//   host_commands.cpp             prop/shell/logcat/dumpsys commands, auth
//   agent_mailbox.cpp             AgentMain 8-slot request mailbox
//   ui_views.cpp                  JNI env, view traversal, dump, screenshots
//   ui_actions.cpp                UI action execution for AgentMain.nativeRun
//   agent_main.cpp                AgentMain JNI methods and dump cache
//   agent_gateway.cpp             AgentGateway TCP server and JNI methods
//   native_transport.cpp          NativeTransport JNI methods and binder helpers
//   executor_core.cpp             local IExecutor binder and built-in commands
//   frida_control.cpp             Frida Gadget control commands
//   platform_jni_registration.cpp            JNI registration tables and VApp agent capture
//   target_dispatch.cpp           target executor binder dispatch

#pragma once

#include "vapp_native.h"

#include <android/binder_ibinder.h>
#include <android/binder_ibinder_jni.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/sharedmem.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <poll.h>
#include <signal.h>
#include <string>
#include <strings.h>
#include <sys/wait.h>
#include <vector>

extern "C" int __system_property_set(const char* name, const char* value);

namespace desk {

// --- shared record types ----------------------------------------------------
struct TargetSlot {
  char name[160];
  AIBinder* executor;
  int arena_size;
  int pid;
};

struct SessionRecord {
  long long seq;
  long long ts;
  long long ms;
  int depth;
  int bytes;
  int ok;
  std::string kind;
  std::string group;
  std::string target;
};

struct SessionState {
  bool used;
  std::string key;
  std::string id;
  std::string last_target;
  long long seq;
  long long created_ms;
  unsigned long long last_used;
  int head;
  int count;
  SessionRecord ring[256];
};

struct RequestSlot {
  int state;  // 0 free, 1 queued, 2 running, 3 finished, 4 abandoned
  long id;
  int code;
  int arg_a;
  int arg_b;
  int arg_c;
  char* text;
  int result_status;
  int result_code;
  int result_fd;
  char* result_text;
};

struct AuthResult {
  bool allow;
  const char* why;
};

struct ExecutorState {
  pthread_mutex_t lock;
  int binder_hook_installed;
  int binder_hook_regs;
  int crashcap_on;
  char crashcap_path[256];
  int frida_loaded;
  int frida_mode;  // 0 none, 1 listen, 2 script
  char frida_lib[512];
  int cap_recording;
};

// --- platform_state.cpp -----------------------------------------------------
extern const char* const kCaptureRoutes[24][2];
extern const char* const kEngineOnly[8];
extern const char* const kPrivilegedCommands[22];
extern const char* const kMemorySkipped[30];
extern const char kAgentLoopPrompt[];

extern pthread_mutex_t g_target_mutex;
extern TargetSlot g_targets[8];
extern char g_last_target[160];
extern pthread_mutex_t g_session_mutex;
extern SessionState g_sessions[16];

void extract_command(const char* input, char* out, size_t size);
bool in_list(const char* const* list, size_t count, const char* value);
const char* group_of(const char* command);
bool jstring_to_buf(JNIEnv* env, jstring value, char* out, size_t size);
jstring new_string(JNIEnv* env, const char* value);
TargetSlot* find_target_locked(const char* name);
TargetSlot* alloc_target_locked(const char* name);
void release_target_slot_locked(TargetSlot* slot);
SessionState* find_session_locked(const char* key);
SessionState* get_or_create_session_locked(const char* key);
void clear_session_locked(SessionState* state);
std::string session_base36(unsigned long long value);
void session_touch_id_locked(SessionState* state);
const char* route_of_token(const char* token);
bool ci_contains(const char* haystack, const char* needle);
void json_escape(std::string& out, const char* text);
void json_pair(std::string& out, bool& first, const char* key,
               const char* value);
void json_pair_int(std::string& out, bool& first, const char* key,
                   long long v);
void json_pair_bool(std::string& out, bool& first, const char* key, bool v);
std::string build_catalog_json(const char* scope);
std::string build_tools_json();
long long wall_clock_ms();
std::string build_session_json(const char* key, int limit);

// --- host_commands.cpp ------------------------------------------------------
std::string real_maps_by_target(const char* name, const char* needle);
std::string prop_command(const char* args);
std::string shell_command(const char* args);
std::string logcat_command(const char* args);
std::string dumpsys_command(const char* args);
bool host_command(const char* token, const char* command_text,
                  const char* target, const char* scope, std::string* out);
bool host_handled_token(const char* token);
int capability_class(const char* command);
bool is_engine_only_token(const char* token);
AuthResult compute_auth(const char* command, int level, bool vip,
                        bool developer, bool debug, bool verify);

// --- agent_mailbox.cpp ------------------------------------------------------
extern pthread_mutex_t g_request_mutex;
extern jclass g_agent_main_class;
extern jmethodID g_agent_main_post;

RequestSlot* find_request_locked(long id);
void clear_request_slot_locked(RequestSlot* slot);
long request_create_locked(int code, int arg_a, int arg_b, int arg_c,
                           const char* text);
void finish_request_locked(RequestSlot* slot, int status, int code, int fd,
                           const char* text);
int finish_request_by_id(long id, int status, int code, int fd,
                         const char* text);
int request_wait(long id, int timeout_ms, int* out_status, int* out_code,
                 int* out_fd, char** out_text);

// --- ui_views.cpp / ui_actions.cpp -----------------------------------------
JNIEnv* attach_current_env(bool* attached);
void detach_current_env(bool attached);
void jni_clear_exc(JNIEnv* env);
jobject p_call_object(JNIEnv* env, jobject obj, const char* name,
                      const char* sig);
std::string p_jstring(JNIEnv* env, jstring value);
std::string p_class_name(JNIEnv* env, jobject obj);
std::string p_object_string(JNIEnv* env, jobject obj);
jobject current_stub_activity(JNIEnv* env);
jobject activity_decor_view(JNIEnv* env, jobject activity);
int dump_snapshot_sequence();
int engine_stub_lifecycle_index();
jobject engine_stub_find_activity(JNIEnv* env, int index);
int engine_stub_slot_of_activity(JNIEnv* env, jobject activity);
int engine_stub_slot_of_token(JNIEnv* env, jobject token);
jobject engine_stub_token_for_index(JNIEnv* env, int index);
void engine_stub_permission_discard(int request_code);
bool target_host_deliver_pending_result(JNIEnv* env, int request_code,
                                        int result_code, jobject data);
bool target_host_deliver_pending_result_for(JNIEnv* env, jobject host,
                                            int request_code, int result_code,
                                            jobject data);
void target_host_clear_pending_results(JNIEnv* env, jobject host);
int stub_activity_index_from_instance(JNIEnv* env, jobject activity);
void collect_views(JNIEnv* env, jobject view, std::vector<jobject>* out,
                   int depth);
void free_view_list(JNIEnv* env, std::vector<jobject>* views);
std::string view_text_value(JNIEnv* env, jobject view,
                            const std::string& cls_name);
std::string build_dump_json(JNIEnv* env, bool compact);
int create_shared_result(const char* payload, size_t len, uint32_t code,
                         uint32_t nodes);
int build_dump_shared(JNIEnv* env, bool fp, int* out_code, int* out_nodes,
                      std::string* out_json, std::string* error_out);
int resolve_node_index(JNIEnv* env, int index, int snapshot, jobject* out_node,
                       std::string* error, int* out_error_code = nullptr);
int find_view_index(JNIEnv* env, int index, std::vector<jobject>* views);
int perform_shot_crop(JNIEnv* env, const char* text, std::string* out);
bool perform_ui_action(JNIEnv* env, long request_id, int code, int arg_a,
                       int arg_b, const char* text, std::string* out,
                       bool* async_out, int arg_c = 0);
int perform_ui_action_ex(JNIEnv* env, long request_id, int code, int arg_a,
                         int arg_b, const char* text, std::string* out,
                         bool* async_out, int arg_c, int* out_code,
                         int* out_fd);

// --- agent_main.cpp ---------------------------------------------------------
void dump_cache_store(const char* dump);
int dump_cache_command(const char* command, char* out, size_t size);
void agent_main_nativeRun(JNIEnv* env, jclass, jlong id);
void agent_main_nativeJsResult(JNIEnv* env, jclass, jlong id, jstring value);
void agent_main_nativeShotResult(JNIEnv* env, jclass, jlong id, jint code,
                                 jstring value);

// --- agent_gateway.cpp ------------------------------------------------------
jint gateway_nativeStart(JNIEnv* env, jclass, jstring path, jobject bridge);
void gateway_nativeStop(JNIEnv*, jclass);
jint gateway_nativeRunning(JNIEnv*, jclass);

// --- native_transport.cpp ---------------------------------------------------
void append_text(char* buf, size_t size, size_t* length, const char* text);
void* binder_class_on_create(void*);
void binder_class_on_destroy(void*);
binder_status_t binder_class_on_transact(AIBinder*, transaction_code_t,
                                         const AParcel*, AParcel*);
bool binder_parcel_string_alloc(void* data, int32_t length, char** buffer);
char* read_shared_reply(int fd, int32_t* out_meta1, int32_t* out_meta2);
void transport_nativeSetExecutor(JNIEnv* env, jclass, jstring key,
                                 jobject binder);
jstring transport_nativeExecAs(JNIEnv* env, jclass, jstring key, jstring command,
                               jint mode);
jstring transport_nativeExec(JNIEnv* env, jclass cls, jstring key,
                             jstring command);
void transport_nativeSetTargetPid(JNIEnv* env, jclass, jstring key, jint pid);
jstring transport_nativeRealMaps(JNIEnv* env, jclass, jstring key,
                                 jstring filter);
jstring transport_nativeListTargets(JNIEnv* env, jclass);
jstring transport_nativeCatalogJson(JNIEnv* env, jclass, jstring name);
jstring transport_nativeCatalogToolsJson(JNIEnv* env, jclass);
jstring transport_nativeCatalogGroup(JNIEnv* env, jclass, jstring cmd);
jint transport_nativeCapabilityLevel(JNIEnv* env, jclass, jstring command);
void transport_nativeSessionRecord(JNIEnv* env, jclass, jstring key,
                                   jstring target, jstring command,
                                   jboolean ok, jint bytes, jlong ms,
                                   jint depth);
jstring transport_nativeSessionJson(JNIEnv* env, jclass, jstring key,
                                    jint limit);
void transport_nativeSessionClear(JNIEnv* env, jclass, jstring key);
jstring transport_nativeAuthCheck(JNIEnv* env, jclass, jstring command,
                                  jint level, jboolean vip,
                                  jboolean developer, jboolean debug,
                                  jboolean verify);
jstring transport_nativeDispatch(JNIEnv* env, jclass, jstring command,
                                 jstring target, jint level, jboolean vip,
                                 jboolean developer, jboolean debug,
                                 jboolean verified, jstring scope);
jstring transport_nativeAgentPrompt(JNIEnv* env, jclass, jstring scenario);
jstring transport_nativeActionCommand(JNIEnv* env, jclass, jstring kind,
                                      jstring arguments);
jint transport_nativeCommandRole(JNIEnv* env, jclass, jstring command);
jboolean transport_nativeMemorySkipped(JNIEnv* env, jclass, jstring command);
jintArray transport_nativeProfileMetrics(JNIEnv* env, jclass, jstring key);
jboolean transport_nativeIsDeveloperOnly(JNIEnv* env, jclass, jstring command);

// --- executor_core.cpp / frida_control.cpp ---------------------------------
extern ExecutorState g_executor_state;
char* skip_spaces(char* p);
void executor_write_reply(AParcel* out, int32_t status, int32_t code,
                          int32_t fd, const char* text);
void executor_call_agent(int code, int arg_a, int arg_b, int arg_c,
                         const char* text, AParcel* out);
int executor_cap_command(const char* command, char* out, size_t size);
void executor_binder_hook_command(const char* command, char* out, size_t size);
void executor_crashcap_command(const char* command, char* out, size_t size);
void executor_stats_command(char* out, size_t size);
void executor_suicide();
int executor_frida_command(const char* command, char* out, size_t size);
AIBinder* local_executor_binder();

// --- platform_jni_registration.cpp -----------------------------------------------------
void vapp_nativeAgentCapture(JNIEnv* env, jclass, jobject intent);

// --- target_dispatch.cpp ----------------------------------------------------
char* engine_target_dispatch(const char* target, const char* command,
                             int level);

}  // namespace desk
