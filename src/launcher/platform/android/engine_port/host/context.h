#pragma once

#include "engine_internal.h"

namespace desk::host {

bool publish_package_manager(JNIEnv* env, jobject app);
jobject create_target_context(JNIEnv* env, jobject host, jobject resources,
                              jobject target_loader, jobject app_info,
                              const char* pkg);
bool bind_input_target(JNIEnv* env, jobject host, jobject target);
jobject make_application_info(JNIEnv* env, jobject archive_app,
                              const char* pkg, const char* apk,
                              const char* native_dir, const char* app_class);
jobject make_activity_info(JNIEnv* env, jobject archive_ai, const char* pkg,
                           const char* cls, jobject app_info);
// Return a local reference only after Application.onCreate has completed.
jobject ready_worker_package(JNIEnv* env);
jobject worker_application_info(JNIEnv* env, jobject loaded, const char* package,
                                const char* apk, const char* process = nullptr);
jobject ready_worker_application(JNIEnv* env, jobject info);
// Main-looper only. On success loader is the post-attach class loader.
jobject prepare_target_application(JNIEnv* env, jobject loaded, jobject context,
                                   jobject& loader, const char* name, jobject archive,
                                   jobject envelope = nullptr, bool immersive = false);
jobject instantiate_activity(JNIEnv* env, jobject loaded, jobject loader, const char* name,
                              jobject intent);

}  // namespace desk::host
