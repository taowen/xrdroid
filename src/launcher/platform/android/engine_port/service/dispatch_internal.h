// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "framework.h"
#include "registry.h"
#include <mutex>

namespace desk {

// Queue CREATE, ARGS and STOP in registration order. Never call Android
// with g_service_mutex held. Acquire the queue lock before the registry lock.
extern std::mutex framework_queue_mutex;
bool get_current_activity_thread(JNIEnv* env, jobject* out_at, jclass* out_cls);
jobject original_service_intent(JNIEnv* env, jobject envelope);
void submit_service(JNIEnv* env, jobject envelope, int start_id, jobject binding_host,
                    jobject* binding_token = nullptr, jobject registration_token = nullptr,
                    const service::ServiceMessageContext* messages = nullptr);

// Requires framework_queue_mutex. Unlocked callers use stop_service_by_name.
bool stop_framework_service(JNIEnv* env, jobject at, jclass at_cls,
                            const char* cls, int start_id);
bool stop_service_by_name(JNIEnv* env, const char* cls, int start_id);
void check_idle_after_stop(JNIEnv* env, jobject owner);

}  // namespace desk
