#pragma once

#include "session.h"

namespace desk::host {

void deliver_framework_results(JNIEnv* env, jobject host, jobject token, jobject results);
bool schedule_activity_result_transaction(JNIEnv* env, jobject host,
                                          HostState* st, int request_code,
                                          int result_code, jobject data);

}  // namespace desk::host
