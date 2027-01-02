// SPDX-License-Identifier: GPL-3.0-or-later
// The private WebView hands its result directly to the launcher thread.
#include <mutex>
#include <utility>
#include <jni.h>

#include "common/meta/auth.h"
#include "common/platform/android/jni.h"
#include "launcher/sign_in_link.h"

using namespace venture;

namespace {
std::mutex result_mutex;
std::optional<std::string> pending_result;
}

std::optional<std::string> venture::launcher::sign_in_link::take_android_result() {
  std::lock_guard lock(result_mutex);
  return std::exchange(pending_result, std::nullopt);
}

extern "C" {
JNIEXPORT jboolean JNICALL Java_com_xrdroid_venture_Native_isCallback(JNIEnv* env, jclass, jstring url) {
  return meta::is_callback(android::utf8(env, url));
}
JNIEXPORT void JNICALL Java_com_xrdroid_venture_Native_signInLink(JNIEnv* env, jclass, jstring url) {
  std::lock_guard lock(result_mutex);
  pending_result = android::utf8(env, url);
}
}
