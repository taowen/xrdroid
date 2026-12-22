// SPDX-License-Identifier: GPL-3.0-or-later
//
// JNI bridge for the original Sanbuff request-code table in stub_activity.cpp
// (g_stub_perm_requests / engine_stub_permission_record /
// engine_stub_permission_index, libnative 0x2580c0 / 0x18adb0).  Activity and
// permission callbacks share that single table exactly like the original:
// each entry maps {request_code -> activity_index}, and consuming a result
// removes the matching record.
#include "engine_internal.h"

#include "common/log.h"

#include <jni.h>

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrRuntime_beginRequest(
    JNIEnv*, jclass, jint activity_index, jint request_code) {
  desk::engine_stub_permission_record(static_cast<int>(activity_index),
                                      static_cast<int>(request_code));
}

namespace {
bool consume_request(int activity_index, int request_code, const char* kind) {
  // Original table semantics: consuming looks up by request_code and uses the
  // stored activity index.  No entry (or a different owner) rejects.
  const int owner = desk::engine_stub_permission_index(request_code);
  const bool accepted = owner == activity_index;
  if (!accepted)
    venture::log::warn("xrdroid", "{} result rejected activity={} request_code={} owner={}",
                       kind, activity_index, request_code, owner);
  return accepted;
}
}  // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_consumeRequest(JNIEnv*, jclass,
                                                  jint activity_index,
                                                  jint request_code) {
  return consume_request(static_cast<int>(activity_index),
                         static_cast<int>(request_code), "Activity")
             ? JNI_TRUE
             : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_consumePermissionRequest(
    JNIEnv*, jclass, jint activity_index, jint request_code) {
  return consume_request(static_cast<int>(activity_index),
                         static_cast<int>(request_code), "Permission")
             ? JNI_TRUE
             : JNI_FALSE;
}
