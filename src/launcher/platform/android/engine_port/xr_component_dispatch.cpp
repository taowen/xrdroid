// SPDX-License-Identifier: GPL-3.0-or-later
//
// Activity result ownership bridge for private guest components.  Ported from
// the request table behind Sanbuff 1.6's nativeExc (libnative 0x17d0c0 cases
// 13 and 20 -> 0x15892c / 0x18adb0 -> 0x2580c0).  The original maps a request
// code to the activity slot that issued it so a result reaches the requesting
// component; XRDroid records the guest Activity instance identity instead and
// lets Android perform the actual callback after validation.
#include "xr_request_table.h"

#include "common/log.h"

#include <jni.h>
#include <mutex>

namespace {

std::mutex g_mutex;
venture::xr_component::RequestTable g_requests;

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrRuntime_beginRequest(
    JNIEnv*, jclass, jint owner, jint request_code) {
  if (owner == 0) return;
  std::lock_guard lock(g_mutex);
  g_requests.begin(static_cast<int>(owner), static_cast<int>(request_code));
}

extern "C" JNIEXPORT jboolean JNICALL Java_com_xrdroid_venture_XrRuntime_consumeRequest(
    JNIEnv*, jclass, jint owner, jint request_code) {
  std::lock_guard lock(g_mutex);
  const bool accepted = g_requests.consume(static_cast<int>(owner), static_cast<int>(request_code));
  if (!accepted)
    venture::log::warn("xrdroid", "Activity result rejected owner={} request_code={}",
                       static_cast<int>(owner), static_cast<int>(request_code));
  return accepted ? JNI_TRUE : JNI_FALSE;
}
