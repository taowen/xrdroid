#pragma once

#include "session.h"

namespace desk::host {

// A callback may enter another launch synchronously. Each transition owns
// its result until the callback unwinds, including on rollback.
struct FinishTransition {
  FinishTransition(JNIEnv* env, HostState* state);
  ~FinishTransition();
  FinishTransition(const FinishTransition&) = delete;
  FinishTransition& operator=(const FinishTransition&) = delete;

  bool pending() const;
  bool complete_launch();

  JNIEnv* env;
  HostState* state;
  FinishTransition* outer;
  int action = 0;
  int page = 0;
  jint code = 0;
  jobject data = nullptr;
};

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
