#pragma once

#include "engine_internal.h"

namespace desk::host {

jint JNICALL host_ac_finish(JNIEnv* env, jclass, jobject token,
                            jint result_code, jobject result_data,
                            jint finish_task);
jint JNICALL host_ac_back_root(JNIEnv* env, jclass, jobject token);
jboolean JNICALL host_instr_start_activity(JNIEnv* env, jclass,
                                           jint activity_index, jobject intent,
                                           jint request_code);
jboolean JNICALL host_instr_finish_activity(JNIEnv* env, jclass,
                                            jint activity_index,
                                            jint result_code,
                                            jobject result_data);

}  // namespace desk::host
