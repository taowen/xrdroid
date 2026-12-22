#include "hosted.h"
#include "engine_internal.h"
#include "common/log.h"

#include "registry.h"
#include <string>

namespace desk::service {
namespace {

// One shared registry for synchronous hosted callbacks and asynchronous
// framework transactions. Never retain a slot pointer across Java calls.
struct Lock {
  Lock() { pthread_mutex_lock(&g_service_mutex); }
  ~Lock() { pthread_mutex_unlock(&g_service_mutex); }
};

bool failed(JNIEnv* env, const char* operation, const char* name) {
  if (!env->ExceptionCheck())
    return false;
  env->ExceptionDescribe();
  env->ExceptionClear();
  venture::log::error("xrdroid", "Service {} failed class={}", operation, name);
  return true;
}

void destroy(JNIEnv* env, jobject host, jmethodID invoke, jobject target, const char* name) {
  env->CallObjectMethod(host, invoke, target, nullptr, jint(Event::destroy), jint(0), nullptr);
  failed(env, "destroy", name);
  venture::log::info("xrdroid", "Service destroyed class={}", name);
}

void destroy_all(JNIEnv* env, jobject host, jmethodID invoke) {
  for (int i = 0;; ++i) {
    jobject target;
    std::string name;
    {
      Lock lock;
      if (i >= g_service_capacity) break;
      const auto& slot = g_service_slots[i];
      if (!slot.used || !slot.target) continue;
      target = env->NewLocalRef(slot.target);
      if (!target) return;
      name = slot.cls;
      service_slot_release_locked(env, i);
    }
    destroy(env, host, invoke, target, name.c_str());
    env->DeleteLocalRef(target);
  }
}

void stop_if_idle(JNIEnv* env, jobject host, jclass type, jint start_id) {
  {
    Lock lock;
    for (int i = 0; i < g_service_capacity; ++i)
      if (g_service_slots[i].used && g_service_slots[i].running)
        return;
  }
  // Android retains the stub while there are bound clients. A newer
  // pending start also prevents this startId from stopping their host.
  jmethodID stop = env->GetMethodID(type, "stopSelfResult", "(I)Z");
  if (stop)
    env->CallBooleanMethod(host, stop, start_id);
}

}  // namespace

jobject dispatch(JNIEnv* env, Event event, jobject host, jobject envelope, jint start_id) {
  if (!host || !g_property_bridge_connected || strcmp(stub_role_from_cmdline(), "svc") != 0)
    return nullptr;
  jclass type = env->GetObjectClass(host);
  if (!type)
    return nullptr;
  jmethodID invoke = env->GetMethodID(type, "invokeTarget",
      "(Landroid/app/Service;Landroid/content/Intent;IILcom/xrdroid/venture/XrServiceBindings;)Ljava/lang/Object;");
  if (!invoke)
    return nullptr;
  if (event == Event::destroy) {
    destroy_all(env, host, invoke);
    return nullptr;
  }

  char name[sizeof(ServiceSlot::cls)] = {};
  if (!envelope || !intent_get_string_extra(env, envelope, "TARGET_SERVICE_CLASS",
                                            name, sizeof(name)) || !name[0])
    return nullptr;
  jobject target = nullptr;
  jobject filters = nullptr;
  {
    Lock lock;
    int index = service_slot_find_locked(name);
    if (index >= 0) {
      const auto& slot = g_service_slots[index];
      if (!slot.target || (event == Event::unbind && !slot.bindings)) return nullptr;
      target = env->NewLocalRef(slot.target);
      if (!target) return nullptr;
      filters = env->NewLocalRef(slot.filters);
      if (!filters) return nullptr;
    }
  }
  if (!target && (event == Event::start || event == Event::bind)) {
    jmethodID create = env->GetMethodID(type, "createTarget",
        "(Landroid/content/Intent;)Landroid/app/Service;");
    if (!create)
      return nullptr;
    target = env->CallObjectMethod(host, create, envelope);
    if (failed(env, "create", name) || !target) {
      if (event == Event::start)
        stop_if_idle(env, host, type, start_id);
      return nullptr;
    }
    jclass filter_type = env->FindClass("com/xrdroid/venture/XrServiceBindings");
    jmethodID ctor = filter_type ? env->GetMethodID(filter_type, "<init>", "()V") : nullptr;
    filters = ctor ? env->NewObject(filter_type, ctor) : nullptr;
    jobject ref = filters ? env->NewGlobalRef(target) : nullptr;
    jobject filter_ref = ref ? env->NewGlobalRef(filters) : nullptr;
    if (!filter_ref) {
      if (ref) env->DeleteGlobalRef(ref);
      failed(env, "initialize bindings", name);
      destroy(env, host, invoke, target, name);
      return nullptr;
    }
    bool stored = false;
    {
      Lock lock;
      if (service_slot_find_locked(name) < 0) {
        int index = service_slot_alloc_locked();
        if (index >= 0) {
          service_slot_store_locked(env, index, name, nullptr, start_id);
          g_service_slots[index].target = ref;
          g_service_slots[index].filters = filter_ref;
          g_service_slots[index].running = 0;
          stored = true;
        }
      }
    }
    if (!stored) {
      env->DeleteGlobalRef(filter_ref);
      env->DeleteGlobalRef(ref);
      destroy(env, host, invoke, target, name);
      return nullptr;
    }
    venture::log::info("xrdroid", "Service created class={}", name);
  }

  jobject result = nullptr;
  if (target) {
    bool error = false;
    if (event != Event::stop) {
      result = env->CallObjectMethod(host, invoke, target, envelope, jint(event), start_id, filters);
      error = failed(env, "callback", name);
      if (error) result = nullptr;
    }
    bool release;
    {
      Lock lock;
      int index = service_slot_find_locked(name);
      if (index < 0) return nullptr;
      auto& record = g_service_slots[index];
      if (!env->IsSameObject(record.target, target)) return nullptr;
      if (event == Event::stop)
        record.running = 0;
      else if (event == Event::unbind && record.bindings)
        --record.bindings;
      else if (!error && event == Event::bind)
        ++record.bindings;
      else if (!error && event == Event::start) {
        record.running = 1;
        record.start_id = start_id;
      }
      venture::log::info("xrdroid", "Service event={} started={} bindings={} class={}",
                         jint(event), bool(record.running), record.bindings, name);
      release = !record.running && !record.bindings;
      if (release) service_slot_release_locked(env, index);
    }
    if (release) destroy(env, host, invoke, target, name);
  }
  if (event == Event::stop || event == Event::start)
    stop_if_idle(env, host, type, start_id);
  return result;
}

}  // namespace desk::service
