// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>

namespace desk::host {

// Outcome of an IAM transaction hook:
//  ForwardOriginal: forward the original AParcel untouched to the real binder.
//  Reply:           the handler wrote the complete reply into the Java Parcel.
//  ForwardJava:     transact the Java Parcel `replacement` (or the input when
//                   null) to the real binder and copy its reply back.
enum class IamAction { ForwardOriginal = 0, Reply = 1, ForwardJava = 2 };

struct IamOutcome {
  IamAction action = IamAction::ForwardOriginal;
  jint code = 0;
  jobject replacement = nullptr;
};

bool init_binding_hooks(JNIEnv* env);
IamOutcome handle_binding(JNIEnv* env, jint code, jobject in, jobject out,
                          jobject worker, jobject system);

}  // namespace desk::host
