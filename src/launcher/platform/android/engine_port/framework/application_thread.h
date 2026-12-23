// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>
#include <cstddef>

namespace desk::framework {

// ARM64 libnative 0x82460. The static flag uses the record's tail padding.
struct DynamicMethod {
  const char* name;
  jmethodID id;
  char descriptor[256];
  jint count;
  bool is_static;
};

// ARM64 libnative 0x193f80. References belong to the caller's JNI frame.
struct ScheduleArgs {
  jobject intent;
  jobject activity_info;
  jobject service_info;
  jobject token;
  jobject bundle;
  jint ints[4];
  jint int_count;
  jint flag;
};
#if defined(__aarch64__)
static_assert(sizeof(DynamicMethod) == 0x118 && offsetof(DynamicMethod, count) == 0x110);
static_assert(sizeof(ScheduleArgs) == 0x40 && offsetof(ScheduleArgs, token) == 0x18 &&
              offsetof(ScheduleArgs, int_count) == 0x38 && offsetof(ScheduleArgs, flag) == 0x3c);
#endif

// Receiver-only parameters which cannot share the single flag or int
// slots of the reference ScheduleArgs record.
struct ReceiverArgs {
  jobject data;
  jobject sender;
  jboolean assume_delivered;
};

jobject application_thread(JNIEnv* env, jobject at, jclass type);

enum class ScheduleResult { unavailable, queued, threw };
ScheduleResult schedule(JNIEnv* env, jobject at, jclass type, const char* name,
                        const ScheduleArgs& args, jobject compat = nullptr,
                        const ReceiverArgs* receiver = nullptr);

}  // namespace desk::framework
