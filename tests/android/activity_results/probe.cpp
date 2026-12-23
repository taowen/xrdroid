// SPDX-License-Identifier: GPL-3.0-or-later
#include "schedule.h"
#include "result_payload.h"

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_results_Run_schedule(JNIEnv* env, jclass, jobject transaction) {
  return desk::host::schedule_once(env, transaction, env->GetObjectClass(transaction), nullptr,
                                  [] { return desk::host::ScheduleMethod{}; });
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_results_Run_rank(JNIEnv* env, jclass, jobject incoming, jobject saved) {
  auto key = desk::host::result_uri(env, saved);
  return desk::host::result_rank(env, incoming, desk::host::result_uri(env, incoming),
                                 saved, key.c_str());
}
