#pragma once

#include "engine_internal.h"

namespace desk::service {

// 0x2969bc / 0x2979c4: ActivityThread$H message codes (CREATE_SERVICE,
// SERVICE_ARGS, STOP_SERVICE, RECEIVER) resolved once per process.
struct ServiceMessageContext {
  int create_service = 0x72;
  int service_args = 0x73;
  int stop_service = 0x74;
  int receiver = 0x71;
};
ServiceMessageContext resolve_service_message_context(JNIEnv* env);
// 0x27ace4 message delivery: H.obtainMessage(what, payload), then
// Message.sendToTarget(). When `front` is true, Handler.sendMessageAtFrontOfQueue
// is used instead if that method exists (falling back to sendToTarget).
bool send_activity_thread_message(JNIEnv* env, jobject at, jclass at_cls,
                                  int what, jobject payload, bool front = false);

enum class BindingOp { bind, rebind, unbind };
bool schedule_binding(JNIEnv* env, jobject at, jclass type, jobject token,
                      jobject intent, BindingOp op);

enum class FrameworkPublication : unsigned char;
FrameworkPublication inspect_service_publication(JNIEnv* env, jobject at, jclass at_cls,
                                                 jobject token, const char* name);
jfieldID activity_thread_services_field(JNIEnv* env, jclass at_cls);
jobject find_service_registration(JNIEnv* env, jobject at, jclass at_cls, jobject envelope);
jfieldID find_field(JNIEnv* env, jclass cls, const char* name, const char* sig);
enum class Admission;
jobject read_service_archive(JNIEnv* env, jobject host_app);
jobject make_target_service_info(JNIEnv* env, jobject archive,
                                 const char* name, Admission& route);
bool enqueue_service_args(JNIEnv* env, jobject at, jclass at_cls,
                          jobject token, jobject intent, int start_id,
                          const ServiceMessageContext& messages);
// 0x27b364: eight-slot table mapping a service class name to the Binder
// token created for it (names at 0x145f9c8, NewGlobalRef binders at
// 0x145fac8). An existing name is released and replaced; otherwise the
// first free slot is used.
void remember_service_binder(JNIEnv* env, const char* name, jobject binder);
bool enqueue_stop_service(JNIEnv* env, jobject at, jclass at_cls,
                          jobject binder, const ServiceMessageContext& messages);
// 0x27afe4: mode 0 schedules through ActivityThread.scheduleCreateService;
// a non-zero mode (and the unavailable-method fallback) builds a
// CreateServiceData and posts it with 0x27ace4 front-of-queue delivery.
bool schedule_create_service(JNIEnv* env, jobject at, jclass at_cls,
                             jobject token, jobject service_info,
                             jobject compat, const ServiceMessageContext& messages,
                             int mode = 0);

}  // namespace desk::service
