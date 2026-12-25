// SPDX-License-Identifier: GPL-3.0-or-later
#include "binder_identity.h"
#include "dispatch_internal.h"
#include "common/log.h"
#include "bindings.h"
#include <new>

namespace desk {
using namespace service;

// Only a pending BIND/UNBIND can accept a publication for its exact token.
static BindingTable* binding_for(JNIEnv* env, jobject token, char* name = nullptr) {
  pthread_mutex_lock(&g_service_mutex);
  auto* bound = bindings_locked(env, token);
  auto* table = bound && bound->dispatching ? bound->filters : nullptr;
  if (table && name) snprintf(name, sizeof(Registration::cls), "%s", bound->registration->cls);
  pthread_mutex_unlock(&g_service_mutex);
  return table;
}

static bool post_binding_barrier(JNIEnv* env, jobject token, jobject request) {
  auto cls = env->FindClass("com/sanbuff/stub/StubService");
  auto post = cls ? env->GetStaticMethodID(cls, "postBindingBarrier",
      "(Landroid/os/IBinder;Landroid/content/Intent;)Z") : nullptr;
  return post && env->CallStaticBooleanMethod(cls, post, token, request);
}

static void drain_bindings(JNIEnv* env, const char* name, jobject token, BindingTable* table,
                           bool returning) {
  while (!table->queue.empty()) {
    const bool frame = env->PushLocalFrame(32) == JNI_OK;
    if (!frame) {
      // No frame was pushed. Release the queued JNI references without
      // popping the caller's frame, then release the binding queue pin.
      env->ExceptionClear();
      venture::log::error("xrdroid", "No JNI frame for binding class={}", name);
      table->discard_queue(env);
      break;
    }
    bool live = false;
    pthread_mutex_lock(&g_service_mutex);
    auto* bound = bindings_locked(env, token);
    live = bound && !bound->registration->retiring && bound->filters == table;
    pthread_mutex_unlock(&g_service_mutex);
    auto q = table->queue.front();
    jobject value = nullptr;
    if (returning) {
      if (live) value = table->commit(env);
      returning = false;
    } else if (live) {
      jobject at = nullptr;
      jclass type = nullptr;
      if (get_current_activity_thread(env, &at, &type) &&
          inspect_service_publication(env, at, type, token, name) == FrameworkPublication::published &&
          !env->ExceptionCheck()) {
        auto original = original_service_intent(env, q.envelope);
        if (original && !env->ExceptionCheck()) value = table->prepare(env, original);
        if (table->intent && !env->ExceptionCheck() &&
            schedule_binding(env, at, type, token, table->intent, table->op) &&
            post_binding_barrier(env, token, table->intent) && !env->ExceptionCheck()) {
          if (table->op == BindingOp::bind) {
            pthread_mutex_lock(&g_service_mutex);
            auto* bound = bindings_locked(env, token);
            bool full = bound && !bound->stop_claimed && bound->registration->bind_route == Admission::direct &&
                        !remember_direct_token_locked(bound->registration);
            pthread_mutex_unlock(&g_service_mutex);
            if (full) venture::log::info("xrdroid", "Framework direct stop index full class={}", name);
          }
          venture::log::info("xrdroid", "Framework binding queued class={} op={}", name, int(table->op));
          env->PopLocalFrame(nullptr);
          return;
        }
      }
    }
    if (env->ExceptionCheck()) {
      env->ExceptionDescribe();
      env->ExceptionClear();
      value = nullptr;
    }
    if (table->intent && !table->received)
      venture::log::error("xrdroid", "Framework binding incomplete class={} op={}", name, int(table->op));
    table->reset(env);
    table->queue.pop_front();
    env->DeleteGlobalRef(q.envelope);
    if (q.reply) {
      auto consumer = env->FindClass("java/util/function/Consumer");
      auto accept = consumer ? env->GetMethodID(consumer, "accept", "(Ljava/lang/Object;)V") : nullptr;
      if (accept) env->CallVoidMethod(q.reply, accept, value);
      env->DeleteGlobalRef(q.reply);
      if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
      }
    }
    env->PopLocalFrame(nullptr);
  }
  bool stop = false;
  pthread_mutex_lock(&g_service_mutex);
  auto* bound = bindings_locked(env, token);
  if (bound && bound->filters == table) {
    bound->dispatching = false;
    bound->refs = bound->registration->retiring ? 0 : table->active;
    stop = can_destroy_locked(bound->registration);
    venture::log::info("xrdroid", "Framework binding class={} refs={}", name, bound->refs);
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (stop) stop_service_by_name(env, name, -1);
}

static bool bind_service(JNIEnv* env, jobject host, jobject envelope, jobject reservation,
                         jobject reply = nullptr, jobject local_token = nullptr) {
  const bool bind = reservation != nullptr;
  char name[sizeof(Registration::cls)] = {};
  if (!envelope || !service_class_key(env, envelope, name) || env->ExceptionCheck()) return false;
  BindingTable* table = nullptr;
  jobject token = nullptr;
  bool release_idle = false;
  bool launch = false;
  std::string id;
  if (!bind && !binding_identifier(env, envelope, id)) return false;
  auto request = bind ? nullptr : env->NewGlobalRef(envelope);
  auto callback = reply ? env->NewGlobalRef(reply) : nullptr;
  pthread_mutex_lock(&g_service_mutex);
  if (auto* bound = bindings_locked(name)) {
    auto& target = *bound->registration;
    const bool owner = local_token ? desk::same_binder(env, target.token, local_token)
                                   : env->IsSameObject(target.owner, host);
    bool accepted = owner && !bind;
    if (owner && (!bind || desk::same_binder(env, target.token, reservation))) {
      for (auto it = bound->pending.begin(); it != bound->pending.end(); ++it) {
        if (bind) {
          if (!env->IsSameObject(it->envelope, envelope)) continue;
          request = it->envelope;
          accepted = !it->cancelled;
          bound->pending.erase(it);
          break;
        }
        if (id.empty() || it->identifier != id || it->cancelled) continue;
        it->cancelled = true;
        accepted = false;
        break;
      }
      if (accepted && request && (!bind || callback) && !target.creating && !target.retiring &&
          target.publication == FrameworkPublication::published && (bind || bound->refs || bound->dispatching)) {
        if (!bound->filters) bound->filters = new (std::nothrow) BindingTable();
        if (bound->filters) token = env->NewLocalRef(target.token);
        if (token) {
          table = bound->filters;
          table->queue.push_back({request, callback});
          launch = !bound->dispatching;
          bound->dispatching = true;
        }
      }
      release_idle = bind && !token && can_destroy_locked(&target);
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (!token) {
    if (request) env->DeleteGlobalRef(request);
    if (callback) env->DeleteGlobalRef(callback);
    if (release_idle) stop_service_by_name(env, name, -1);
    return false;
  }
  if (launch) drain_bindings(env, name, token, table, false);
  return true;
}

// A live target in this process needs no Android stub bind, private
// endpoint or second CREATE. Pin its generation until the main-loop BIND.
static jobject reserve_local_binding(JNIEnv* env, jobject request, bool allow_create) {
  char cls[sizeof(Registration::cls)] = {}, pkg[256] = {}, apk[1024] = {};
  char virtual_apk[320] = {};
  snprintf(virtual_apk, sizeof(virtual_apk), "/data/app/%s-1/base.apk", g_target_package);
  if (!service_class_key(env, request, cls) ||
      !intent_get_string_extra(env, request, "TARGET_PACKAGE", pkg, sizeof(pkg)) ||
      !intent_get_string_extra(env, request, "TARGET_APK", apk, sizeof(apk)) ||
      strcmp(pkg, g_target_package) ||
      (strcmp(apk, g_target_apk) && strcmp(apk, virtual_apk))) return nullptr;
  jobject token = nullptr;
  jobject owner = nullptr;
  jobject owner_token = nullptr;
  pthread_mutex_lock(&g_service_mutex);
  auto* target = registration_locked(cls);
  // A cold sibling can use the worker's already verified Application.
  // Only ActivityThread's looper may inspect its live services map.
  if (!target && allow_create) {
    for_each_registration_locked([&](Registration& current) {
      if (owner || !current.owner || !current.owner_token || current.retiring ||
          current.publication != FrameworkPublication::published) return;
      owner = env->NewLocalRef(current.owner);
      if (owner) owner_token = env->NewLocalRef(current.owner_token);
    });
  }
  if (target && !target->retiring && !target->creating &&
      target->publication == FrameworkPublication::published &&
      admit_locked(target, target->bind_route)) {
    token = env->NewLocalRef(target->token);
    if (token && !bindings_locked(cls)->reserve(env, request, {})) token = nullptr;
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (owner && owner_token) submit_service(env, request, 0, owner, &token, owner_token);
  if (token) venture::log::info("xrdroid", "Framework in-process bind cold={} class={}", owner != nullptr, cls);
  return token;
}

}  // namespace desk

extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrServiceConnection_reserveLocal(JNIEnv* env, jclass, jobject request, jboolean allow_create) {
  return desk::reserve_local_binding(env, request, allow_create);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrServiceConnection_dispatchLocal(JNIEnv* env, jclass, jobject request,
                                                           jobject token, jboolean bind, jobject reply) {
  return token && desk::bind_service(env, nullptr, request, bind ? token : nullptr, reply, token);
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_sanbuff_stub_StubService_beginBinding(JNIEnv* env, jobject host, jobject intent,
                                              jobject registration) {
  if (!registration) return nullptr;
  jobject token = nullptr;
  desk::submit_service(env, intent, 0, host, &token, registration);
  return token;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubService_finishBinding(JNIEnv* env, jobject host, jobject intent,
                                               jobject token, jobject reply) {
  return token && desk::bind_service(env, host, intent, token, reply);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrActivityManager_bindingReturned(JNIEnv* env, jclass, jobject token,
                                                       jobject request, jint kind, jobject value) {
  auto* table = desk::binding_for(env, token);
  if (!table || !table->receive(env, request, kind, value)) return JNI_FALSE;
  if (kind == -1) {
    using namespace desk::service;
    pthread_mutex_lock(&g_service_mutex);
    auto* bound = bindings_locked(env, token);
    if (bound && !bound->stop_claimed && bound->filters == table &&
        bound->registration->bind_route == Admission::remote)
      remember_remote_token_locked(bound->registration);
    pthread_mutex_unlock(&g_service_mutex);
  }
  venture::log::info("xrdroid", "Framework binding receipt kind={}", kind);
  return JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubService_bindingBarrier(JNIEnv* env, jclass, jobject token, jobject request) {
  char name[sizeof(desk::service::Registration::cls)] = {};
  auto* table = desk::binding_for(env, token, name);
  if (table && table->intent && env->IsSameObject(table->intent, request))
    desk::drain_bindings(env, name, token, table, true);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubService_unbindTarget(JNIEnv* env, jobject host, jobject intent) {
  desk::bind_service(env, host, intent, nullptr);
}
