// SPDX-License-Identifier: GPL-3.0-or-later
#include "activity_result.h"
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

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_results_Run_deliverTwice(JNIEnv* env, jclass, jobject recipient,
                                          jobject data, jboolean throws_once) {
  jint request = 42;
  int forgotten = 0;
  auto deliver = [&] {
    return desk::host::deliver_activity_result(env, recipient, request, -1, data,
        [&](jint code) { forgotten += code == 42 ? 1 : 100; });
  };
  bool first = deliver();
  bool threw = env->ExceptionCheck();
  if (threw) env->ExceptionClear();
  return first != threw && threw == bool(throws_once) && request == -1 &&
         deliver() && forgotten == 1;
}
