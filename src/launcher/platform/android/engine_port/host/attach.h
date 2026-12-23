#pragma once

#include "engine_internal.h"

namespace desk::host {

bool invoke_activity_attach(JNIEnv* env, jobject activity, jobject context,
                            jobject at, jobject instrumentation, jobject token,
                            jint ident, jobject app, jobject intent,
                            jobject activity_info, jobject label);
bool install_activity_launch(JNIEnv* env, jclass cls);

}  // namespace desk::host
