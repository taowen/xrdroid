#pragma once

#include "engine_internal.h"

namespace desk::host {

void host_log(const char* fmt, ...);
void clear_exception(JNIEnv* env, const char* where);
jobject new_jstring(JNIEnv* env, const char* value);
jobject get_obj_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                      const char* sig);
bool set_obj_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   const char* sig, jobject value);
bool set_int_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   jint value);
bool set_boolean_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                       jboolean value);
bool set_string_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                      const char* value);
jobject call_obj(JNIEnv* env, jobject obj, jclass cls, const char* name,
                 const char* sig, jvalue* args = nullptr);
bool call_void(JNIEnv* env, jobject obj, jclass cls, const char* name,
               const char* sig, jvalue* args = nullptr);
jobject class_for_name(JNIEnv* env, const char* dotted, jobject loader);
jobject new_instance(JNIEnv* env, jobject clazz);
jobject box_int(JNIEnv* env, jint value);
jobject box_bool(JNIEnv* env, jboolean value);
jobject box_long(JNIEnv* env, jlong value);
bool read_string_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                       char* out, size_t size);

}  // namespace desk::host
