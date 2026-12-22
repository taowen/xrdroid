#pragma once

#include "session.h"

namespace desk::host {

bool invoke_activity_int_method(JNIEnv* env, jobject activity,
                                const char* name, const char* sig, jint a,
                                jint b, jobject extra);
jobject find_host_by_index(JNIEnv* env, jint activity_index);
bool push_target_activity(JNIEnv* env, HostState* state, jobject intent,
                          const char* cls, jint request_code);
bool pop_target_activity(JNIEnv* env, HostState* st, jint result_code,
                         jobject result_data);

}  // namespace desk::host
