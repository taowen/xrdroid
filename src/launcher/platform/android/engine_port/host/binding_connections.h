// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>
#include <vector>

namespace desk::host {
bool init_connections(JNIEnv* env, jclass manager);
jobject map_connection(JNIEnv* env, jobject original, jstring package, jstring service,
                       jstring isolation, jstring callback_package, jstring callback_class);
// -1 means the connection is owned by Android and the transaction must pass through.
int unbind_connections(JNIEnv* env, jobject system, jobject original);
}
