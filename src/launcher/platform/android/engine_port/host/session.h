#pragma once

#include "engine_internal.h"

namespace desk::host {

struct HostState {
  bool used = false;
  jobject host = nullptr;      // global ref to StubActivity
  jobject token = nullptr;     // global ref to host Activity token
  // One-based position of the Android token in the Activity registry.
  int token_slot = 0;
  jobject activity = nullptr;  // global ref to current target Activity
  jobject instr = nullptr;     // global ref to the original Framework Instrumentation
  jint launch_mode = 0;
  bool created = false;
  bool started = false;
  bool started_once = false;
  bool resumed = false;
  jlong lifecycle_generation = 0;
  char pkg[256] = {};
  char cls[256] = {};
};

HostState* find_recreated_session(JNIEnv* env, jobject token, const char* launch_pkg,
                                  const char* launch_cls);

void delete_global(JNIEnv* env, jobject& ref);
HostState* activity_owner(int index, jobject* recipient);
HostState* host_state_for(JNIEnv* env, jobject host);
void clear_host_state(JNIEnv* env, HostState* st);
void stop_guest(JNIEnv* env, HostState* state);
bool dispatch_instance_state(JNIEnv* env, HostState* state, const char* method, jobject bundle);
void destroy_session(JNIEnv* env, HostState* st);
HostState* alloc_host_state(JNIEnv* env);
bool host_is_changing_configurations(JNIEnv* env, jobject host);
void prune_closed_sessions(JNIEnv* env);
bool adopt_target_window(JNIEnv* env, HostState* st, jobject new_host);

}  // namespace desk::host
