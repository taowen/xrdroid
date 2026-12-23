// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session.h"

namespace desk::host {

bool schedule_new_intent(JNIEnv* env, HostState* state, jobject intent);
bool schedule_lifecycle_transaction(JNIEnv* env, HostState* state, jint event);
bool schedule_activity_result_transaction(JNIEnv* env, HostState* state,
                                          int request, int result, jobject data);

}  // namespace desk::host
