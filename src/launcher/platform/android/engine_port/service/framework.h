#pragma once

#include "engine_internal.h"

namespace desk::service {

jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig);
void set_string_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* value);
void set_object_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* sig, jobject value);
jobject make_target_application_info(JNIEnv* env, jobject host_app);
bool enqueue_service_args(JNIEnv* env, jobject at, jclass at_cls,
                          jobject token, jobject intent, int start_id);
bool enqueue_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                          jobject binder);
bool schedule_create_service(JNIEnv* env, jobject at, jclass at_cls,
                             jobject token, jobject service_info,
                             jobject compat, jobject intent);

}  // namespace desk::service
