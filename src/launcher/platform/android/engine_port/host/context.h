#pragma once

#include "engine_internal.h"

namespace desk::host {

jclass helper_load_class(JNIEnv* env, jobject host, const char* dotted_name);
jobject create_target_context(JNIEnv* env, jobject host, jobject resources,
                              jobject target_loader, jobject app_info,
                              const char* pkg);
void install_host_support(JNIEnv* env, jobject host);
void install_window_callback(JNIEnv* env, jobject host, jobject target);
jobject make_application_info(JNIEnv* env, jobject host, jobject archive_app,
                              const char* pkg, const char* apk,
                              const char* native_dir, const char* app_class);
jobject make_activity_info(JNIEnv* env, jobject archive_ai, const char* pkg,
                           const char* cls, jobject app_info);
// Return a local reference only after Application.onCreate has completed.
jobject ready_worker_package(JNIEnv* env);
// Main-looper only. On success loader is the post-attach class loader.
jobject prepare_target_application(JNIEnv* env, jobject loaded, jobject context,
                                   jobject& loader, const char* name, jobjectArray providers,
                                   jobject envelope = nullptr, bool immersive = false);
jobject instantiate_component(JNIEnv* env, jobject loaded, jobject loader, const char* name,
                              jobject intent, bool receiver);

}  // namespace desk::host
