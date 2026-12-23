// SPDX-License-Identifier: GPL-3.0-or-later
#include "binder_identity.h"
#include "dispatch_internal.h"
#include "common/log.h"
#include <android/log.h>
#include "process_slots.h"
#include <string>
#include <vector>

namespace desk {
using namespace service;

// Do not invoke stopSelfResult inline under the Framework queue lock.
// This only posts an identity-checked main-looper task.
void check_idle_after_stop(JNIEnv* env, jobject owner) {
  if (!owner) return;
  auto type = env->GetObjectClass(owner);
  auto check = type ? env->GetMethodID(type, "checkIdleAfterStop", "()V") : nullptr;
  if (check) env->CallVoidMethod(owner, check);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    venture::log::error("xrdroid", "Cannot schedule idle service check");
  }
  if (type) env->DeleteLocalRef(type);
  env->DeleteLocalRef(owner);
}

// Defer STOP until all queued starts have crossed their main-looper
// barriers. A rejected STOP keeps the record and token available for retry.
bool stop_framework_service(JNIEnv* env, jobject at, jclass at_cls,
                            const char* cls, int start_id) {
  if (!env || !at || !at_cls || !cls || !*cls)
    return false;
  pthread_mutex_lock(&g_service_mutex);
  auto* target = registration_locked(cls);
  auto* start = start_locked(cls);
  if (!target || (start_id >= 0 && (!start || start_id != start->start_id))) {
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  const jlong saved_ticket = start ? start->latest_ticket : 0;
  bool was_running = start && start->running;
  if (start) start->running = 0;
  if (!can_destroy_locked(target)) {
    pthread_mutex_unlock(&g_service_mutex);
    return true;
  }
  jobject binder_local = env->NewLocalRef(target->token);
  pthread_mutex_unlock(&g_service_mutex);

  bool sent = binder_local
                  ? enqueue_stop_service(env, at, at_cls, binder_local)
                  : false;
  if (!sent) {
    if (binder_local)
      env->DeleteLocalRef(binder_local);
    pthread_mutex_lock(&g_service_mutex);
    auto* again = start_locked(cls);
    if (again && again->latest_ticket == saved_ticket && was_running) again->running = 1;
    pthread_mutex_unlock(&g_service_mutex);
    return false;
  }

  pthread_mutex_lock(&g_service_mutex);
  auto* again = registration_locked(cls);
  jobject owner = nullptr;
  if (again && desk::same_binder(env, again->token, binder_local)) {
    if (again->owner && !again->retiring) owner = env->NewLocalRef(again->owner);
    release_locked(env, again);
  }
  pthread_mutex_unlock(&g_service_mutex);
  check_idle_after_stop(env, owner);
  if (binder_local)
    env->DeleteLocalRef(binder_local);
  return true;
}

// Stop a Framework-owned service by its guest class name.
bool stop_service_by_name(JNIEnv* env, const char* cls, int start_id) {
  if (!env || !cls || !*cls)
    return false;
  jobject at = nullptr;
  jclass at_cls = nullptr;
  if (!get_current_activity_thread(env, &at, &at_cls))
    return false;
  std::lock_guard<std::mutex> queue(framework_queue_mutex);
  bool ok = stop_framework_service(env, at, at_cls, cls, start_id);
  env->DeleteLocalRef(at);
  env->DeleteLocalRef(at_cls);
  return ok;
}

void consume_pool_stop(JNIEnv* env, uint32_t sequence) {
  std::unique_lock<std::mutex> queue(framework_queue_mutex);
  const auto name = take_pool_stop(sequence);
  if (name.empty()) return;
  jobject at = nullptr;
  jclass type = nullptr;
  if (!get_current_activity_thread(env, &at, &type) ||
      !stop_framework_service(env, at, type, name.c_str(), -1)) {
    pool_membership(name.c_str(), true);
    venture::log::error("xrdroid", "Framework shared stop rejected class={}", name.c_str());
  }
}

// libnative 0x16d23c..0x16d368 selects by the Binder retained at
// +0x108. Restrict its running-without-receipt fallback to this stub's
// actual registration: guest STOP notifications also reach the observer.
static void retire_owner(JNIEnv* env, jobject host, jobject registration) {
  if (!registration && !host) return;
  jobject at = nullptr;
  jclass type = nullptr;
  if (!get_current_activity_thread(env, &at, &type)) return;
  std::vector<std::string> names;
  std::lock_guard<std::mutex> queue(framework_queue_mutex);
  pthread_mutex_lock(&g_service_mutex);
  for_each_registration_locked([&](Registration& target) {
    if (!target.owner || !target.owner_token) return;
    if (registration && !desk::same_binder(env, target.owner_token, registration)) return;
    if (host && !env->IsSameObject(target.owner, host)) return;
    auto* start = start_locked(target.cls);
    if (start && start->completion) {
      if (!desk::same_binder(env, start->completion, registration)) return;
    } else if (!host && (!start || !start->running)) {
      return;
    }
    target.retiring = true;
    if (auto* bound = bindings_locked(target.cls)) bound->refs = 0;
    names.emplace_back(target.cls);
  });
  pthread_mutex_unlock(&g_service_mutex);
  for (const auto& name : names) {
    bool accepted = stop_framework_service(env, at, type, name.c_str(), -1);
    __android_log_print(ANDROID_LOG_INFO, "XrGame",
        "Framework retirement source=%s accepted=%d class=%s",
        host ? "fallback" : "transaction", int(accepted), name.c_str());
  }
}

// stopServiceToken can arrive during CREATE, before mServices publication.
// Keep the exact generation, not just a reusable class name and startId.
// -1 denotes the token-only path in 0x1c14a0 / 0x1c14c0. A registered
// binding is eligible only after publication and without a START record.
constexpr jlong kBoundOnly = -1;

static BindingState* published_binding_locked(JNIEnv* env, jobject token) {
  auto* bound = bindings_locked(env, token);
  if (!bound) return nullptr;
  auto* target = bound->registration;
  // 0x15c4c4 -> 0x17bfa4 records the direct stop token as soon as BIND
  // is queued. onBind can consume it before the barrier commits refs.
  // Remote bindings must still wait for publication (0x166c74).
  if (!bound->refs && !(bound->dispatching && target->bind_route == Admission::direct))
    return nullptr;
  return !target->retiring && target->publication == FrameworkPublication::published &&
         !start_locked(target->cls) ? bound : nullptr;
}

// Called after a failed post, a rejected AMS call or a failed local STOP.
// Tickets are process-unique. A replacement start must keep its own claim.
static void cancel_stop_claim(JNIEnv* env, jobject token, jlong ticket) {
  if (ticket == kBoundOnly && token) {
    pthread_mutex_lock(&g_service_mutex);
    auto* bound = bindings_locked(env, token);
    if (bound && bound->stop_claimed) {
      bound->stop_claimed = false;
      auto* target = bound->registration;
      if (target->bind_route == Admission::direct) remember_direct_token_locked(target);
      else remember_remote_token_locked(target);
    }
    pthread_mutex_unlock(&g_service_mutex);
    return;
  }
  if (ticket <= 0) return;
  pthread_mutex_lock(&g_service_mutex);
  for (auto& slot : service_starts) {
    if (slot.latest_ticket == ticket) {
      slot.stop_claimed = false;
      break;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
}

static bool request_stop(JNIEnv* env, jclass bridge, jobject token, jint requested) {
  if (!token) return false;
  jlong ticket = 0;
  jobject owner = nullptr;
  jint host_id = 0;
  pthread_mutex_lock(&g_service_mutex);
  for (auto& slot : service_starts) {
    if (!slot.running || slot.stop_claimed || slot.registration->retiring || !slot.registration->owner_token ||
        !desk::same_binder(env, slot.token, token)) continue;
    if (requested >= 0 && requested != slot.start_id) break;
    ticket = slot.latest_ticket;
    // 0x16dbc8 consumes +0x114 under the lock. Keep the instance alive
    // until STOP is dispatched, but reject another stop for this start.
    slot.stop_claimed = ticket != 0;
    // 0x16dbc8 -> 0x1c0c14: let AMS arbitrate the last start using
    // the real stub registration. A newer ARGS may still be in Binder.
    if (ticket && slot.owner_returned_ticket == ticket && slot.completion &&
        desk::same_binder(env, slot.completion, slot.registration->owner_token)) {
      bool shared = false;
      for_each_registration_locked([&](Registration& other) {
        if (!desk::same_binder(env, other.owner_token, slot.completion)) return;
        auto* bound = bindings_locked(other.cls);
        if (&other != slot.registration || (bound && bound->busy())) shared = true;
      });
      if (!shared) {
        host_id = slot.owner_start_id;
        owner = env->NewLocalRef(slot.registration->owner);
      }
    }
    break;
  }
  // 0x17b7f0 and 0x167aa0 match only the token after the started
  // service lookup misses, irrespective of the supplied startId.
  if (!ticket) {
    auto* bound = published_binding_locked(env, token);
    if (bound && !bound->stop_claimed && take_binding_token_locked(bound->registration)) {
      bound->stop_claimed = true;
      ticket = kBoundOnly;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (!ticket || env->ExceptionCheck()) {
    cancel_stop_claim(env, token, ticket);
    return false;
  }
  if (owner) {
    auto type = env->GetObjectClass(owner);
    auto stop = type ? env->GetMethodID(type, "stopSelfResult", "(I)Z") : nullptr;
    const bool accepted = stop && env->CallBooleanMethod(owner, stop, host_id);
    venture::log::info("xrdroid", "Framework owner stop ticket={} id={} accepted={}",
                       ticket, host_id, accepted);
    // The real STOP transaction retires targets. Never post a parallel
    // local destroy, especially when AMS rejected a stale startId.
    if (!accepted || env->ExceptionCheck()) cancel_stop_claim(env, token, ticket);
    return accepted;
  }
  auto post = env->GetStaticMethodID(bridge, "postStop", "(Landroid/os/IBinder;J)Z");
  const bool queued = post && env->CallStaticBooleanMethod(bridge, post, token, ticket);
  if (!queued || env->ExceptionCheck()) cancel_stop_claim(env, token, ticket);
  return queued;
}

static void stop_current(JNIEnv* env, jobject token, jlong ticket) {
  jobject at = nullptr;
  jclass type = nullptr;
  if (!token || !ticket || !get_current_activity_thread(env, &at, &type)) {
    cancel_stop_claim(env, token, ticket);
    return;
  }
  std::lock_guard<std::mutex> queue(framework_queue_mutex);
  char name[sizeof(Registration::cls)] = {};
  jint id = 0;
  unsigned retired_refs = 0;
  pthread_mutex_lock(&g_service_mutex);
  if (ticket == kBoundOnly) {
    auto* bound = published_binding_locked(env, token);
    if (bound && bound->stop_claimed) {
      auto* target = bound->registration;
      snprintf(name, sizeof(name), "%s", target->cls);
      id = -1;
      retired_refs = bound->refs;
      bound->refs = 0;
      target->retiring = true;
    }
  } else {
    for (const auto& start : service_starts) {
      if (!start.running || !start.stop_claimed || start.registration->retiring || start.latest_ticket != ticket ||
          !desk::same_binder(env, start.token, token)) continue;
      snprintf(name, sizeof(name), "%s", start.cls);
      id = start.start_id;
      break;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (name[0]) {
    const bool accepted = stop_framework_service(env, at, type, name, id);
    if (!accepted && ticket == kBoundOnly) {
      pthread_mutex_lock(&g_service_mutex);
      if (auto* bound = bindings_locked(env, token)) {
        bound->refs = retired_refs;
        bound->registration->retiring = false;
      }
      pthread_mutex_unlock(&g_service_mutex);
    }
    if (!accepted) cancel_stop_claim(env, token, ticket);
    venture::log::info("xrdroid", "Framework local stop ticket={} id={} accepted={}", ticket, id, accepted);
  } else if (ticket == kBoundOnly) {
    cancel_stop_claim(env, token, ticket);
  }
}

}  // namespace desk

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrActivityManager_requestStop(JNIEnv* env, jclass bridge, jobject token, jint id) {
  return desk::request_stop(env, bridge, token, id);
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrActivityManager_stopCurrent(JNIEnv* env, jclass, jobject token, jlong ticket) {
  desk::stop_current(env, token, ticket);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubService_consumePoolStop(JNIEnv* env, jclass, jlong sequence) {
  desk::consume_pool_stop(env, static_cast<uint32_t>(sequence));
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrActivityManager_stopReturned(JNIEnv* env, jclass, jobject token) {
  desk::retire_owner(env, nullptr, token);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubService_hasTargets(JNIEnv* env, jobject host, jobject registration) {
  using namespace desk::service;
  if (!registration) return JNI_TRUE;
  bool busy = false;
  pthread_mutex_lock(&g_service_mutex);
  for_each_registration_locked([&](Registration& target) {
    if (env->IsSameObject(target.owner, host) || desk::same_binder(env, target.owner_token, registration))
      busy = true;
  });
  pthread_mutex_unlock(&g_service_mutex);
  return busy ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubService_retireOwner(JNIEnv* env, jobject host, jobject registration) {
  desk::retire_owner(env, host, registration);
}
