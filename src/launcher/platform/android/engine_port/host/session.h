#pragma once

#include "engine_internal.h"
#include <list>
#include <string>

namespace desk::host {

// Only asynchronous ClientTransaction receipts need correlation.
// All accesses are on the Activity main thread.
struct ResultReceipt {
  int request;
  int result;
  jobject data;  // global ref until receipt or session teardown
  std::string uri;
};

struct HostState {
  bool used = false;
  jobject host = nullptr;      // global ref to StubActivity
  jobject token = nullptr;     // global ref to host Activity token
  // One positive index per guest instance, independent of its Android stub/token.
  int page_index = 0;
  jobject activity = nullptr;  // global ref to current target Activity
  jobject instr = nullptr;     // global ref to the original Framework Instrumentation
  bool created = false;
  bool started = false;
  bool started_once = false;
  bool resumed = false;
  char pkg[256] = {};
  char cls[256] = {};
  std::list<ResultReceipt> receipts;
  jmethodID tx_schedule = nullptr;
  jmethodID tx_obtain = nullptr;
  jmethodID tx_add_callback = nullptr;
};

HostState* find_recreated_session(JNIEnv* env, jobject token, const char* launch_pkg,
                                  const char* launch_cls);

void delete_global(JNIEnv* env, jobject& ref);
int allocate_page_index();
HostState* page_owner(int index, jobject* recipient);
HostState* host_state_for(JNIEnv* env, jobject host);
void clear_result_receipts(JNIEnv* env, HostState* state);
void clear_host_state(JNIEnv* env, HostState* st);
void stop_guest(JNIEnv* env, HostState* state);
void destroy_session(JNIEnv* env, HostState* st);
HostState* alloc_host_state(JNIEnv* env);
void prepare_result_methods(JNIEnv* env, HostState* state);
bool host_is_changing_configurations(JNIEnv* env, jobject host);
void prune_closed_sessions(JNIEnv* env);
bool adopt_target_window(JNIEnv* env, HostState* st, jobject new_host);

}  // namespace desk::host
