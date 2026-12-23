// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>

namespace desk::host {
bool init_package_endpoint(JNIEnv* env, jclass type, jclass stub, jclass parcel);
bool dispatch_package_query(JNIEnv* env, jclass type, jint code, jobject archive,
                            jobject data, jobject reply, jint user);
}  // namespace desk::host
