#pragma once

#include "engine_internal.h"

namespace desk::host {

bool invoke_activity_attach(JNIEnv* env, jobject activity, jobject context,
                            jobject at, jobject instrumentation, jobject token,
                            jint ident, jobject app, jobject intent,
                            jobject activity_info, jobject label);
jobject create_host_instrumentation(JNIEnv* env, jobject host,
                                    jobject delegate, jint activity_index);

}  // namespace desk::host
