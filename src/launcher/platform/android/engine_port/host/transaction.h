#pragma once

#include "session.h"

namespace desk::host {

bool schedule_activity_result_transaction(JNIEnv* env, jobject host,
                                          HostState* st, int request_code,
                                          int result_code, jobject data);

}  // namespace desk::host
