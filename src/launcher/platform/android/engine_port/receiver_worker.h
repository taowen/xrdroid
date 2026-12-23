// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <functional>
#include <jni.h>

namespace desk {
// Synchronous handoff. Capture only global JNI references. Application and
// guest callbacks must never run here while the calling thread waits.
void run_receiver_job(JNIEnv* env, const std::function<void(JNIEnv*)>& execute);
}
