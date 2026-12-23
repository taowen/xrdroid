// SPDX-License-Identifier: GPL-3.0-or-later
#include "process_slots.cpp"

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_Worker_start(JNIEnv* env, jclass, jstring root) {
  auto dir = utf(env, root);
  if (allocate(dir, "id", "app", "default", "proc", 10, true, false, "Cache") != 1 ||
      allocate(dir, "id", "app", "default", "proc", 1, false, true, "Cache") != 1)
    return false;
  desk::service::pool_membership("Cache", true);
  desk::service::start_stop_monitor(env);
  return true;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_Worker_exitState(JNIEnv* env, jclass, jstring root, jboolean issue) {
  return worker_exit(utf(env, root), "id", "app", "default", getpid(), issue);
}
