#pragma once

#include "engine_internal.h"

namespace desk::host {

void patch_hidden_api_checks();
void ensure_java_debuggable();
void install_activity_client_proxy(JNIEnv* env, jobject host);

}  // namespace desk::host
