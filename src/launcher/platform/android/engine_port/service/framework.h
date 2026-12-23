#pragma once

#include "engine_internal.h"

namespace desk::service {

bool enqueue_receiver(JNIEnv* env, jobject data);

enum class BindingOp { bind, rebind, unbind };
bool schedule_binding(JNIEnv* env, jobject at, jclass type, jobject token,
                      jobject intent, BindingOp op);

enum class FrameworkPublication : unsigned char;
FrameworkPublication inspect_service_publication(JNIEnv* env, jobject at, jclass at_cls,
                                                 jobject token, const char* name);
jfieldID activity_thread_services_field(JNIEnv* env, jclass at_cls);
jobject find_service_registration(JNIEnv* env, jobject at, jclass at_cls, jobject envelope);
jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig);
void set_string_field(JNIEnv* env, jclass cls, jobject obj, const char* name,
                      const char* value);
enum class Admission;
jobject make_target_service_info(JNIEnv* env, jobject host_app, const char* name, Admission& route);
bool enqueue_service_args(JNIEnv* env, jobject at, jclass at_cls,
                          jobject token, jobject intent, int start_id);
bool enqueue_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                          jobject binder);
jobject make_create_service_data(JNIEnv* env, jobject token, jobject service_info,
                                 jobject compat, jobject intent);
bool schedule_create_service(JNIEnv* env, jobject at, jclass at_cls,
                             jobject token, jobject service_info,
                             jobject compat, jobject intent);

}  // namespace desk::service
