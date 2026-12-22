#pragma once

#include "session.h"

namespace desk::host {

bool launch_target(JNIEnv* env, jobject host, jobject stub_intent,
                   jclass activity_cls, HostState* state);

}  // namespace desk::host
