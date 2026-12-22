#pragma once

#include "engine_internal.h"

namespace desk::service {

// One table per process. Access only under g_service_mutex; never keep
// references to the resizable array while calling back into Android.
struct ServiceSlot {
  bool used;
  char cls[256];
  jobject target;      // hosted instance, mutually exclusive with framework token
  jobject filters;     // per-instance Intent filters and Binder handles
  unsigned bindings;
  jobject token;       // token/global binder of the created service
  jobject completion;  // latest completion binder reference
  int start_id;        // latest onStartCommand startId
  int running;         // running flag
  unsigned long long last_used;
};

extern ServiceSlot* g_service_slots;
extern int g_service_capacity;
extern pthread_mutex_t g_service_mutex;

int service_slot_find_locked(const char* cls);
void service_slot_touch_locked(int index);
int service_slot_alloc_locked();
void service_slot_store_locked(JNIEnv* env, int index, const char* cls,
                               jobject token_global, int start_id);
void service_slot_release_locked(JNIEnv* env, int index);

}  // namespace desk::service
