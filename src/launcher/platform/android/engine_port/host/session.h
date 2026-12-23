#pragma once

#include "engine_internal.h"

namespace desk::host {

constexpr int kMaxPrevActivities = 15;

struct HostState {
  bool used = false;
  unsigned long long serial = 0;
  jobject host = nullptr;      // global ref to StubActivity
  jobject token = nullptr;     // global ref to host Activity token
  // One positive index per guest instance, independent of its Android stub/token.
  int page_index = 0;
  int prev_page_index[kMaxPrevActivities] = {};
  jobject activity = nullptr;  // global ref to current target Activity
  jobject app = nullptr;       // global ref to target Application
  jobject loaded_apk = nullptr;  // retained for subsequent component creation
  jobject app_info = nullptr;  // global ref to target ApplicationInfo
  jobject instr = nullptr;     // global ref to Instrumentation facade
  jobject record = nullptr;    // global ref to ActivityClientRecord snapshot
  bool created = false;
  bool started = false;
  bool resumed = false;
  bool transition = false;
  char pkg[256] = {};
  char cls[256] = {};
  char apk_path[1024] = {};
  char native_dir[512] = {};
  char app_class[256] = {};
  // In-process target Activity back stack: frames below the current top.
  jobject prev_activity[kMaxPrevActivities] = {};
  jobject prev_decor[kMaxPrevActivities] = {};
  jobject prev_instr[kMaxPrevActivities] = {};
  jobject prev_state[kMaxPrevActivities] = {};
  jint prev_request_code[kMaxPrevActivities] = {};
  bool prev_created[kMaxPrevActivities] = {};
  bool prev_started[kMaxPrevActivities] = {};
  bool prev_resumed[kMaxPrevActivities] = {};
  bool prev_result_delivered[kMaxPrevActivities] = {};
  int prev_count = 0;
  jmethodID perform_launch = nullptr;
  jmethodID handle_launch = nullptr;
  jmethodID handle_bind = nullptr;
  jmethodID tx_schedule = nullptr;
  jmethodID tx_obtain = nullptr;
  jmethodID tx_add_callback = nullptr;
  // Deferred Activity.finish()/back requests received while a stack
  // transition is running.  action: 1=finishActivity, 2=backRoot.
  int deferred_action = 0;
  jint deferred_result_code = 0;
  jint deferred_finish_task = 0;
  jobject deferred_result_data = nullptr;
};

HostState* find_recreated_session(JNIEnv* env, jobject token, const char* launch_pkg,
                                  const char* launch_cls);
void touch_session(HostState* state);

void delete_global(JNIEnv* env, jobject& ref);
int allocate_page_index();
HostState* page_owner(int index, jobject* recipient);
HostState* host_state_for(JNIEnv* env, jobject host);
HostState* host_state_for_token(JNIEnv* env, jobject token);
void clear_host_state(JNIEnv* env, HostState* st);
void destroy_session(JNIEnv* env, HostState* st);
HostState* alloc_host_state(JNIEnv* env);
void framework_prepare_session(JNIEnv* env, HostState* state, jobject token,
                               jobject target_ai);
bool host_is_changing_configurations(JNIEnv* env, jobject host);
void prune_closed_sessions(JNIEnv* env);
void update_record_paused(JNIEnv* env, HostState* state, jboolean paused);
bool adopt_target_window(JNIEnv* env, HostState* st, jobject new_host);

}  // namespace desk::host
