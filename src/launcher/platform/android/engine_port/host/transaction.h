// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "session.h"

namespace desk::host {

bool schedule_new_intent(JNIEnv* env, HostState* state, jobject intent);
// When `token` is null, the transaction token is read from Activity.mToken as
// 0x291c1c/0x29493c does; a non-null token is borrowed (a local ref is made).
bool schedule_lifecycle_transaction(JNIEnv* env, HostState* state, jint event,
                                    jobject token = nullptr);
bool schedule_activity_result_transaction(JNIEnv* env, HostState* state,
                                          int request, int result, jobject data);

}  // namespace desk::host
