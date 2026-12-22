#pragma once

#include <jni.h>

namespace desk::service {

// The wire values are shared with VApp.NC_*.
enum class Event : jint { start = 22, stop = 25, bind = 26, unbind = 27, destroy = 28 };

jobject dispatch(JNIEnv* env, Event event, jobject host, jobject envelope, jint start_id);

}  // namespace desk::service
