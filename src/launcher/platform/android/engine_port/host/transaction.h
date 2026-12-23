#pragma once

#include "session.h"

namespace desk::host {

bool mark_posted_result(jlong ticket);
void deliver_framework_results(JNIEnv* env, jobject host, jobject token, jobject results);
bool schedule_activity_result_transaction(JNIEnv* env, jobject host,
                                          HostState* st, jlong ticket, int request_code,
                                          int result_code, jobject data);

}  // namespace desk::host
