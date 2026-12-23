// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session.h"

namespace desk::host {

bool schedule_activity_result_transaction(JNIEnv* env, HostState* state,
                                          int request, int result, jobject data);
bool deliver_framework_results(JNIEnv* env, jobject host, jobject target,
                               jobject token, jobject payload, bool resumed);

}  // namespace desk::host
