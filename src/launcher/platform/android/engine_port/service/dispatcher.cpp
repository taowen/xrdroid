#include "binder_identity.h"
#include "dispatch_internal.h"
#include "bindings.h"
#include "common/log.h"
#include <android/log.h>
#include "process_slots.h"
#include <new>

namespace desk {
using namespace service;

std::mutex framework_queue_mutex;

bool get_current_activity_thread(JNIEnv* env, jobject* out_at, jclass* out_cls) {
  if (!env || !out_at || !out_cls)
    return false;
  jclass at_cls = env->FindClass("android/app/ActivityThread");
  if (!at_cls) {
    env->ExceptionClear();
    return false;
  }
  jmethodID current = framework_get_method(
      env, "android/app/ActivityThread", "currentActivityThread",
      "()Landroid/app/ActivityThread;", true);
  if (!current)
    current = env->GetStaticMethodID(at_cls, "currentActivityThread",
                                     "()Landroid/app/ActivityThread;");
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    current = nullptr;
  }
  jobject at = current ? env->CallStaticObjectMethod(at_cls, current) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    at = nullptr;
  }
  if (!at) {
    env->DeleteLocalRef(at_cls);
    return false;
  }
  *out_at = at;
  *out_cls = at_cls;
  return true;
}

namespace {
// A ticket belongs to the registry entry that owns the CREATE token.
// Never look up a delayed callback by class or startId. Both can be reused.
jlong next_ticket = 0;

StartRecord* pending_start_locked(jlong ticket, bool consume) {
  for (auto& start : service_starts)
    if (start.starts.barrier(ticket, consume)) return &start;
  return nullptr;
}

bool schedule_service_start_ack(JNIEnv* env, jlong ticket) {
  // The callback is packaged with the stub, outside the guest ClassLoader.
  jclass ack_cls = env->FindClass("com/sanbuff/stub/ServiceStartAck");
  if (!ack_cls) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return false;
  }
  jmethodID ctor = env->GetMethodID(ack_cls, "<init>", "(J)V");
  if (env->ExceptionCheck())
    env->ExceptionClear();
  jobject ack = ctor ? env->NewObject(ack_cls, ctor, ticket) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    ack = nullptr;
  }
  bool posted = false;
  if (ack) {
    jclass looper_cls = env->FindClass("android/os/Looper");
    jclass handler_cls = env->FindClass("android/os/Handler");
    if (looper_cls && handler_cls) {
      jmethodID get_main = env->GetStaticMethodID(
          looper_cls, "getMainLooper", "()Landroid/os/Looper;");
      jmethodID h_ctor =
          env->GetMethodID(handler_cls, "<init>", "(Landroid/os/Looper;)V");
      jmethodID post = env->GetMethodID(
          handler_cls, "post", "(Ljava/lang/Runnable;)Z");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        get_main = h_ctor = post = nullptr;
      }
      jobject looper = get_main
                           ? env->CallStaticObjectMethod(looper_cls, get_main)
                           : nullptr;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        looper = nullptr;
      }
      jobject handler = (looper && h_ctor)
                            ? env->NewObject(handler_cls, h_ctor, looper)
                            : nullptr;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        handler = nullptr;
      }
      if (handler && post) {
        jboolean ok = env->CallBooleanMethod(handler, post, ack);
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          ok = JNI_FALSE;
        }
        posted = ok != JNI_FALSE;
      }
      if (handler)
        env->DeleteLocalRef(handler);
      if (looper)
        env->DeleteLocalRef(looper);
    }
    if (env->ExceptionCheck())
      env->ExceptionClear();
    if (looper_cls)
      env->DeleteLocalRef(looper_cls);
    if (handler_cls)
      env->DeleteLocalRef(handler_cls);
    env->DeleteLocalRef(ack);
  }
  env->DeleteLocalRef(ack_cls);
  return posted;
}

FrameworkPublication read_publication(JNIEnv* env, jlong ticket) {
  using State = FrameworkPublication;
  if (env->PushLocalFrame(24) < 0) {
    env->ExceptionClear();
    return State::unknown;
  }
  pthread_mutex_lock(&g_service_mutex);
  char name[sizeof(Registration::cls)] = {};
  auto* pending = pending_start_locked(ticket, false);
  if (pending) snprintf(name, sizeof(name), "%s", pending->cls);
  jobject token = pending && pending->latest_ticket == ticket
                      ? env->NewLocalRef(pending->token) : nullptr;
  pthread_mutex_unlock(&g_service_mutex);
  jobject at = nullptr;
  jclass type = nullptr;
  auto result = State::unknown;
  if (token && get_current_activity_thread(env, &at, &type))
    result = inspect_service_publication(env, at, type, token, name);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = State::unknown;
  }
  env->PopLocalFrame(nullptr);
  return result;
}

void finish_start_barrier(JNIEnv* env, jlong ticket) {
  const auto publication = read_publication(env, ticket);
  std::lock_guard<std::mutex> queue(framework_queue_mutex);
  char cls[256] = {};
  pthread_mutex_lock(&g_service_mutex);
  auto* pending = pending_start_locked(ticket, true);
  if (!pending) {
    pthread_mutex_unlock(&g_service_mutex);
    return;
  }
  auto* target = pending->registration;
  const bool latest = pending->latest_ticket == ticket;
  if (latest) target->publication = publication;
  snprintf(cls, sizeof(cls), "%s", target->cls);
  auto* bound = bindings_locked(cls);
  const bool absent = target->publication == FrameworkPublication::absent &&
                      !pending->starts.barriers && (!bound || !bound->busy());
  const bool stop = !absent && can_destroy_locked(target);
  auto owner = absent && target->owner ? env->NewLocalRef(target->owner) : nullptr;
  if (absent) release_locked(env, target);
  pthread_mutex_unlock(&g_service_mutex);
  check_idle_after_stop(env, owner);
  if (latest)
    __android_log_print(ANDROID_LOG_INFO, "XrGame", "Framework publication class=%s state=%d ticket=%lld",
                        cls, static_cast<int>(publication), static_cast<long long>(ticket));
  if (!stop) return;
  jobject at = nullptr;
  jclass type = nullptr;
  bool sent = false;
  if (get_current_activity_thread(env, &at, &type)) {
    sent = stop_framework_service(env, at, type, cls, -1);
    env->DeleteLocalRef(at);
    env->DeleteLocalRef(type);
  }
  if (sent) return;

  // The earlier stop cleared running while ARGS were in flight. Restore
  // the same instance on rejection so a new pool notification can retry.
  // framework_queue_mutex still excludes a replacement Framework start.
  pthread_mutex_lock(&g_service_mutex);
  auto* retry = start_locked(cls);
  bool restore = retry && retry->latest_ticket == ticket && can_destroy_locked(retry->registration);
  if (restore) {
    retry->running = 1;
    retry->stop_claimed = false;
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (restore) {
    pool_membership(cls, true);
    venture::log::error("xrdroid", "Deferred Framework stop rejected class={}", cls);
  }
}
}  // namespace

jobject original_service_intent(JNIEnv* env, jobject args) {
  // 0x16c32c: service_intent = args.getParcelableExtra("VDSK_ORIG_INTENT").
  // A JNI exception is cleared and treated as null; the original returns the
  // obtained Intent object itself (no defensive copy) and calls 0x2884f0
  // (abort) whenever the envelope is absent or the lookup yields null.
  if (!env || !args) abort();
  jobject service_intent = nullptr;
  jclass intent_cls = env->FindClass("android/content/Intent");
  if (!intent_cls) {
    env->ExceptionClear();
    abort();
  }
  jmethodID get_parcelable = env->GetMethodID(
      intent_cls, "getParcelableExtra", "(Ljava/lang/String;)Landroid/os/Parcelable;");
  if (get_parcelable) {
    jstring key = env->NewStringUTF("VDSK_ORIG_INTENT");
    if (key) {
      service_intent = env->CallObjectMethod(args, get_parcelable, key);
      env->DeleteLocalRef(key);
    }
  }
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    service_intent = nullptr;
  }
  env->DeleteLocalRef(intent_cls);
  if (!service_intent) {
    __android_log_print(ANDROID_LOG_FATAL, "XrGame",
                        "service envelope missing VDSK_ORIG_INTENT (0x26c32c)");
    abort();
  }
  return service_intent;
}

static jobject registered_target(JNIEnv* env, jobject at, jclass type, jobject token) {
  auto field = activity_thread_services_field(env, type);
  auto map = field ? env->GetObjectField(at, field) : nullptr;
  if (!map) return nullptr;
  auto cls = env->FindClass("java/util/Map");
  auto get = cls ? env->GetMethodID(cls, "get", "(Ljava/lang/Object;)Ljava/lang/Object;") : nullptr;
  if (!get) return nullptr;
  auto target = env->CallObjectMethod(map, get, token);
  return env->ExceptionCheck() ? nullptr : target;
}

static bool create_for_stub(JNIEnv* env, jobject at, jclass type, jobject host,
                           jobject envelope, jobject token, jobject info, jobject compat,
                           jobject original, jobject archive,
                           const ServiceMessageContext& messages) {
  auto worker = env->FindClass("com/xrdroid/venture/XrStubServiceHost");
  auto prepare = worker ? env->GetStaticMethodID(worker, "prepareFramework",
      "(Landroid/content/Context;Landroid/content/Intent;Landroid/content/Intent;"
      "Landroid/content/pm/ServiceInfo;Landroid/content/pm/PackageInfo;)Z") : nullptr;
  if (!prepare) return false;
  if (env->ExceptionCheck() ||
      !env->CallStaticBooleanMethod(worker, prepare, host, envelope, original, info, archive))
    return false;
  return schedule_create_service(env, at, type, token, info, compat, messages);
}

static bool verify_registered(JNIEnv* env, jobject at, jclass type, jobject host, jobject token) {
  auto target = registered_target(env, at, type, token);
  if (!target) return false;
  auto worker = env->FindClass("com/xrdroid/venture/XrStubServiceHost");
  if (!worker) return false;
  auto verify = env->GetStaticMethodID(worker, "verifyFramework",
      "(Landroid/content/Context;Landroid/app/Service;Landroid/os/IBinder;)Z");
  if (!verify) return false;
  bool verified = env->CallStaticBooleanMethod(worker, verify, host, target, token);
  return !env->ExceptionCheck() && verified;
}

// Guest preparation activates the worker observer. Check after that
// call, never under the registry mutex. A device without this observer can
// still publish mServices, but will never send us the matching receipts.
static bool observes_start_receipts(JNIEnv* env) {
  auto runtime = env->FindClass("com/xrdroid/venture/XrStubRuntime");
  auto getter = runtime ? env->GetStaticMethodID(runtime, "usesFrameworkPublication", "()Z") : nullptr;
  const bool observed = getter && env->CallStaticBooleanMethod(runtime, getter);
  if (runtime) env->DeleteLocalRef(runtime);
  if (!env->ExceptionCheck()) return observed;
  env->ExceptionClear();
  venture::log::error("xrdroid", "Could not query service receipt observer");
  return false;
}

static void submit_service_impl(JNIEnv* env, jobject args, int code, jobject binding_host,
                                jobject* binding_token, jobject registration_token,
                                const ServiceMessageContext* messages,
                                const char* cls_override, jobject preloaded_intent) {
  if (!env || !args)
    return;
  if (env->ExceptionCheck())
    env->ExceptionClear();
  // Binding requests may originate from a live panel (act role); the START
  // path has already passed the 0x1981c8 "svc" gate in submit_service.
  const char* role = engine_native_role();
  if (strcmp(role, "svc") != 0 && strcmp(role, "act") != 0) return;

  char cls[sizeof(Registration::cls)] = {};
  if (cls_override) {
    if (strlen(cls_override) >= sizeof(cls)) return;
    memcpy(cls, cls_override, strlen(cls_override) + 1);
  } else if (!service_class_key(env, args, cls)) {
    return;
  }
  std::string bind_id;
  if (binding_host && !binding_identifier(env, args, bind_id)) return;

  // 0x16c32c: VDSK_ORIG_INTENT is required; the 0x1981c8 entry already read
  // it for the START path and passes it in as preloaded_intent.
  jobject service_intent = preloaded_intent ? env->NewLocalRef(preloaded_intent)
                                            : original_service_intent(env, args);
  if (!service_intent) return;

  // The stub authenticates private envelopes. It never instantiates a target.
  jobject at = nullptr;
  jclass at_cls = nullptr;
  if (!get_current_activity_thread(env, &at, &at_cls)) return;
  // START and BIND both resolve the current Framework instance by token.
  // Preparation may reenter application code before the lookup.
  jobject owner_token = registration_token ? registration_token
      : find_service_registration(env, at, at_cls, args);
  if (env->ExceptionCheck()) return;
  jobject owner = owner_token ? registered_target(env, at, at_cls, owner_token) : nullptr;
  if (env->ExceptionCheck() || !owner) return;
  if (binding_host && !env->IsSameObject(binding_host, owner)) return;
  // Only validated process preparation may set the target. A START without
  // a live registration must never fall back to the previous launch, and a
  // local BIND may use only the worker's already configured package and APK.
  char pkg[sizeof(g_target_package) + 1] = {};
  char apk[sizeof(g_target_apk) + 1] = {};
  if (!g_target_package[0] || !g_target_apk[0] ||
      !intent_get_string_extra(env, args, "TARGET_PACKAGE", pkg, sizeof(pkg)) ||
      !intent_get_string_extra(env, args, "TARGET_APK", apk, sizeof(apk)) ||
      strcmp(pkg, g_target_package) || strcmp(apk, g_target_apk) ||
      access(g_target_apk, R_OK) != 0) return;

  engine_exempt_hidden_api(env);
  // 0x2981c8 -> 0x2969bc: resolve the four ActivityThread$H message codes and
  // pass them through every CREATE/ARGS/STOP scheduling call below.
  const ServiceMessageContext context =
      messages ? *messages : resolve_service_message_context(env);

  // 0x16c00c: find an existing service record by class, otherwise create it.
  std::unique_lock<std::mutex> queue(framework_queue_mutex);
  jobject token_local = nullptr;
  bool existing = false;
  pthread_mutex_lock(&g_service_mutex);
  auto* target = registration_locked(cls);
  existing = target != nullptr;
  if (target) {
    if (target->creating || target->retiring || !env->IsSameObject(target->owner, owner) ||
        !desk::same_binder(env, target->owner_token, owner_token)) {
      pthread_mutex_unlock(&g_service_mutex);
      return;
    }
    token_local = env->NewLocalRef(target->token);
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (existing && !token_local) return;

  // Allocate tracking before posting CREATE so a failed allocation cannot
  // leave a service alive without a matching ARGS or STOP.
  PendingServiceStart* request = nullptr;
  if (!binding_host) {
    request = new (std::nothrow) PendingServiceStart{};
    if (!request) return;
    request->ticket = ++next_ticket;
    snprintf(request->key.cls, sizeof(request->key.cls), "%s", cls);
    request->key.start_id = code;
  }
  if (!token_local) {
    queue.unlock();
    jobject host_app = zygote_current_application(env);
    Admission route = Admission::remote;
    jobject archive = read_service_archive(env, host_app);
    jobject service_info = archive ? make_target_service_info(env, archive, cls, route)
                                   : nullptr;
    if (host_app) env->DeleteLocalRef(host_app);
    if (!service_info) {
      if (archive) env->DeleteLocalRef(archive);
      delete request;
      venture::log::error("xrdroid", "Framework service metadata unavailable class={}", cls);
      return;
    }

    // This token is issued by the local container, never by AMS.
    // Its identity must survive removal of the registration before STOP runs.
    jclass binder_cls = env->FindClass("com/xrdroid/venture/XrActivityManager$LocalServiceToken");
    jobject binder = nullptr;
    if (binder_cls) {
      jmethodID ctor = env->GetMethodID(binder_cls, "<init>", "()V");
      if (ctor)
        binder = env->NewObject(binder_cls, ctor);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        binder = nullptr;
      }
      env->DeleteLocalRef(binder_cls);
    } else {
      env->ExceptionClear();
    }

    jobject compat = nullptr;
    jclass compat_cls = env->FindClass("android/content/res/CompatibilityInfo");
    if (compat_cls) {
      jfieldID def = env->GetStaticFieldID(
          compat_cls, "DEFAULT_COMPATIBILITY_INFO",
          "Landroid/content/res/CompatibilityInfo;");
      if (def)
        compat = env->GetStaticObjectField(compat_cls, def);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        compat = nullptr;
      }
      env->DeleteLocalRef(compat_cls);
    } else {
      env->ExceptionClear();
    }

    if (binder && service_info) {
      queue.lock();
      auto token_global = env->NewGlobalRef(binder);
      auto stub = token_global ? env->NewGlobalRef(owner) : nullptr;
      auto registration = stub ? env->NewGlobalRef(owner_token) : nullptr;
      bool admitted = false;
      pthread_mutex_lock(&g_service_mutex);
      if (registration && !registration_locked(cls)) {
        if (auto* created = new (std::nothrow) Registration{}) {
          snprintf(created->cls, sizeof(created->cls), "%s", cls);
          created->token = token_global;
          created->owner = stub;
          created->owner_token = registration;
          created->creating = true;
          created->bind_route = route;
          admitted = admit_locked(created, binding_host ? route : Admission::start);
          if (admitted) pool_membership(cls, true);
          else delete created;
        }
      }
      pthread_mutex_unlock(&g_service_mutex);
      if (!admitted) {
        if (token_global) env->DeleteGlobalRef(token_global);
        if (stub) env->DeleteGlobalRef(stub);
        if (registration) env->DeleteGlobalRef(registration);
      } else {
        // Both START and BIND enqueue CREATE. Only the matching
        // ActivityThread registration can make the instance usable.
        queue.unlock();
        bool accepted = create_for_stub(env, at, at_cls, owner, args, binder, service_info,
                                        compat, service_intent, archive, context);
        if (env->ExceptionCheck()) {
          env->ExceptionDescribe();
          env->ExceptionClear();
          accepted = false;
        }
        // 0x27b364: 0x27afe4 records the new token under the service class
        // name in the eight-slot table regardless of the schedule result.
        remember_service_binder(env, cls, binder);
        // A throwing handler may already have registered an instance. Never
        // issue a second CREATE until that token has been accounted for.
        bool quarantine = false;
        if (!accepted) {
          auto state = inspect_service_publication(env, at, at_cls, binder, cls);
          quarantine = state != FrameworkPublication::absent;
          if (env->ExceptionCheck()) env->ExceptionClear();
        }
        queue.lock();
        pthread_mutex_lock(&g_service_mutex);
        auto* current = registration_locked(cls);
        bool retire = false;
        if (current && desk::same_binder(env, current->token, binder)) {
          auto& slot = *current;
          slot.creating = false;
          if (quarantine) {
            slot.retiring = true;
            retire = true;
          } else if (!accepted) {
            release_locked(env, current);
          } else if (slot.retiring) {
            retire = true;
          } else {
            token_local = binder;
            binder = nullptr;
            // 0x26c4fc: the created map entry stores this startId and marks
            // the instance usable (flag at +0x114) before the next request.
            if (auto* start = start_locked(cls)) {
              start->start_id = code;
              start->running = 1;
              start->stop_claimed = false;
            }
          }
        }
        pthread_mutex_unlock(&g_service_mutex);
        if (retire) stop_framework_service(env, at, at_cls, cls, -1);
        __android_log_print(ANDROID_LOG_INFO, "XrGame", "Framework create service=%s accepted=%d bind=%d",
                            cls, int(accepted), int(binding_host != nullptr));
      }
    }
    if (binder) env->DeleteLocalRef(binder);
    env->DeleteLocalRef(archive);
    if (service_info) env->DeleteLocalRef(service_info);
    if (compat) env->DeleteLocalRef(compat);
  }

  if (binding_host) {
    if (token_local && binding_token) {
      pthread_mutex_lock(&g_service_mutex);
      auto* current = registration_locked(cls);
      if (current && !current->retiring && desk::same_binder(env, current->token, token_local) &&
          env->IsSameObject(current->owner, binding_host) && admit_locked(current, current->bind_route) &&
          bindings_locked(cls)->reserve(env, args, bind_id)) {
        *binding_token = token_local;
        venture::log::info("xrdroid", "Framework bind admission route={} started={} class={}",
                           current->bind_route == Admission::direct ? "direct" : "remote",
                           start_locked(cls) != nullptr, cls);
      }
      pthread_mutex_unlock(&g_service_mutex);
    }
    return;
  }
  // 0x16c00c: a class that was just created only schedules CREATE_SERVICE
  // (0x27bcb4 -> 0x27afe4 mode 0). SERVICE_ARGS (0x27bdb8 -> 0x27b564) is
  // posted only when the class already had a live entry.
  if (existing && token_local) {
    pthread_mutex_lock(&g_service_mutex);
    auto* current = registration_locked(cls);
    const bool ready = current && desk::same_binder(env, current->token, token_local) &&
                       admit_locked(current, Admission::start);
    pthread_mutex_unlock(&g_service_mutex);
    if (ready && enqueue_service_args(env, at, at_cls, token_local, service_intent, code,
                                      context)) {
      const jlong ticket = request->ticket;
      const bool observed = observes_start_receipts(env);
      pthread_mutex_lock(&g_service_mutex);
      auto* entry = start_locked(cls);
      const bool tracked = entry && desk::same_binder(env, entry->token, token_local);
      if (tracked) {
        auto& slot = *entry;
        slot.latest_ticket = ticket;
        slot.start_id = code;
        slot.running = 1;
        slot.stop_claimed = false;
        slot.starts.append(request, observed);
        if (observed) enqueue_receipt_locked(request);
        request = nullptr;
      }
      pthread_mutex_unlock(&g_service_mutex);
      if (tracked) {
        pool_membership(cls, true);
        start_stop_monitor(env);
      }
      __android_log_print(ANDROID_LOG_INFO, "XrGame", "Framework start service=%s id=%d ticket=%lld",
                          cls, code, static_cast<long long>(ticket));
      if (tracked && !schedule_service_start_ack(env, ticket)) {
        pthread_mutex_lock(&g_service_mutex);
        pending_start_locked(ticket, true);
        pthread_mutex_unlock(&g_service_mutex);
        venture::log::error("xrdroid", "Framework start barrier rejected service={} id={}", cls, code);
      }
    }
  }
  delete request;
  if (token_local) env->DeleteLocalRef(token_local);
  env->DeleteLocalRef(service_intent);
  env->DeleteLocalRef(at);
  if (at_cls)
    env->DeleteLocalRef(at_cls);
  if (env->ExceptionCheck())
    env->ExceptionClear();
}

// 0x1981c8: nativeExc(22) start entry. Engine-ready flag (0x29523c), then the
// process role must be "svc" (0x1a66f8), then TARGET_SERVICE_CLASS with the
// getTarget fallback (0x29831c). 0x2969bc resolves the four H message codes
// once, 0x16c00c performs the request and 0x1a66b4/0x1983d0 arm the slot
// stop monitor afterwards.
void submit_service(JNIEnv* env, jobject args, int code, jobject binding_host,
                    jobject* binding_token, jobject registration_token,
                    const ServiceMessageContext* messages) {
  if (!env || !args) return;
  if (env->ExceptionCheck()) env->ExceptionClear();
  if (binding_host || binding_token || registration_token) {
    submit_service_impl(env, args, code, binding_host, binding_token,
                        registration_token, messages, nullptr, nullptr);
    return;
  }
  if (!g_property_bridge_connected) return;
  if (strcmp(engine_native_role(), "svc") != 0) return;
  char cls[sizeof(Registration::cls)] = {};
  if (!service_class_key(env, args, cls) || !cls[0]) return;
  const ServiceMessageContext context = messages ? *messages
                                                 : resolve_service_message_context(env);
  jobject service_intent = original_service_intent(env, args);
  if (!service_intent) return;
  submit_service_impl(env, args, code, nullptr, nullptr, nullptr, &context, cls,
                      service_intent);
  env->DeleteLocalRef(service_intent);
  const int slot = engine_native_slot();
  if (slot > 0) service::start_stop_monitor(env);
}

// ActivityThread has inserted the instance in both maps before reporting
// CREATE. Validate both bind-first and start-first records here before
// the queued continuation can deliver the callback.
static void create_returned(JNIEnv* env, jobject token) {
  if (!token) return;
  jobject host = nullptr;
  char name[sizeof(Registration::cls)] = {};
  pthread_mutex_lock(&g_service_mutex);
  auto* target = registration_locked(env, token);
  if (target && target->owner && !target->creating && !target->retiring &&
      target->publication == FrameworkPublication::unknown) {
    host = env->NewLocalRef(target->owner);
    snprintf(name, sizeof(name), "%s", target->cls);
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (!host) return;
  jobject at = nullptr;
  jclass type = nullptr;
  if (!get_current_activity_thread(env, &at, &type)) return;
  auto state = inspect_service_publication(env, at, type, token, name);
  if (state == FrameworkPublication::published && !verify_registered(env, at, type, host, token))
    state = FrameworkPublication::inconsistent;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    state = FrameworkPublication::inconsistent;
  }
  pthread_mutex_lock(&g_service_mutex);
  auto* current = registration_locked(env, token);
  const bool published = current && !current->retiring && state == FrameworkPublication::published;
  if (current) {
    current->publication = state;
    if (state == FrameworkPublication::inconsistent) {
      if (auto* start = start_locked(name)) start->running = 0;
      current->retiring = true;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  // A service-only process can bypass Application preparation on reuse.
  // Retry any pending receiver table after Framework confirms this token.
  if (published && !publish_registrations())
    __android_log_print(ANDROID_LOG_WARN, "XrGame", "Receiver table still pending after CREATE for %s", name);
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "Framework CREATE returned class=%s state=%d",
                      name, static_cast<int>(state));
}

// Called for a local target callback or after forwarding the host transaction. Match the
// actual Binder identity and the start ID while the request is outstanding.
// A target receipt never substitutes for the registered Android stub token.
static void service_returned(JNIEnv* env, jobject token, jint start_id) {
  if (!token || start_id <= 0) return;
  jlong ticket = 0;
  pthread_mutex_lock(&g_service_mutex);
  StartRecord* record = nullptr;
  auto* receipt = take_receipt_locked(env, token, start_id, record);
  const bool owner = receipt != nullptr;
  if (receipt) {
    auto& slot = *record;
    ticket = slot.starts.owner(receipt);
    // 0x16c61c records the stub's most recent acknowledged ID separately
    // from each guest startId. Keep it after a newer sibling is removed.
    for (auto& sibling : service_starts) {
      if (ticket > sibling.owner_receipt_ticket &&
          desk::same_binder(env, sibling.registration->owner_token, token)) {
        sibling.owner_receipt_ticket = ticket;
        sibling.owner_start_id = start_id;
      }
    }
    if (ticket == slot.latest_ticket && !slot.registration->retiring) {
      auto ref = env->NewGlobalRef(token);
      if (ref) {
        if (slot.completion) env->DeleteGlobalRef(slot.completion);
        slot.completion = ref;
        slot.owner_returned_ticket = ticket;
      } else if (env->ExceptionCheck()) env->ExceptionClear();
    }
  } else {
    for (auto& slot : service_starts) {
      if (!slot.starts.head || !desk::same_binder(env, slot.token, token)) continue;
      ticket = slot.starts.target(start_id);
      if (ticket && ticket == slot.latest_ticket) slot.target_returned_ticket = ticket;
      break;
    }
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (ticket) {
    if (owner) {
      if (!record_start_receipt(start_id))
        venture::log::error("xrdroid", "Could not persist service receipt id={}", start_id);
      venture::log::info("xrdroid", "Framework stub receipt ticket={}", ticket);
    }
    else venture::log::info("xrdroid", "Framework target receipt ticket={}", ticket);
  }
}

}  // namespace desk

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_ServiceStartAck_complete(JNIEnv* env, jclass, jlong ticket) {
  desk::finish_start_barrier(env, ticket);
}

// libnative 0x1c468c substitutes both the numbered component and the
// system Binder. Pin the pair from one registration, including bind-first
// CREATE, before leaving the lock. Never send a retired local token to AMS.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrActivityManager_routeForeground(
    JNIEnv* env, jclass, jobject token, jobjectArray request) {
  using namespace desk::service;
  if (!token || !request || env->GetArrayLength(request) < 2) return JNI_FALSE;
  jobject owner = nullptr;
  jobject binder = nullptr;
  pthread_mutex_lock(&g_service_mutex);
  auto registration = registration_locked(env, token);
  if (registration && !registration->retiring) {
    owner = env->NewLocalRef(registration->owner);
    if (owner) binder = env->NewLocalRef(registration->owner_token);
  }
  pthread_mutex_unlock(&g_service_mutex);
  if (!owner || !binder) return JNI_FALSE;

  auto stub = env->FindClass("com/sanbuff/stub/StubService");
  if (!stub || !env->IsInstanceOf(owner, stub)) return JNI_FALSE;
  auto type = env->FindClass("android/content/ComponentName");
  auto ctor = type ? env->GetMethodID(type, "<init>",
      "(Landroid/content/Context;Ljava/lang/Class;)V") : nullptr;
  auto cls = ctor ? env->GetObjectClass(owner) : nullptr;
  auto component = cls ? env->NewObject(type, ctor, owner, cls) : nullptr;
  if (!component) return JNI_FALSE;
  env->SetObjectArrayElement(request, 0, component);
  if (env->ExceptionCheck()) return JNI_FALSE;
  env->SetObjectArrayElement(request, 1, binder);
  return !env->ExceptionCheck();
}

// Resolve only our own live Android stub. A target service returning null
// must still reach Android as a null binding, even in the same process.
extern "C" JNIEXPORT jobject JNICALL
Java_com_xrdroid_venture_XrActivityManager_publicationOwner(JNIEnv* env, jclass, jobject token) {
  jobject at = nullptr;
  jclass type = nullptr;
  if (!token || !desk::get_current_activity_thread(env, &at, &type)) return nullptr;
  auto owner = desk::registered_target(env, at, type, token);
  auto stub = owner ? env->FindClass("com/sanbuff/stub/StubService") : nullptr;
  return stub && env->IsInstanceOf(owner, stub) ? owner : nullptr;
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrActivityManager_serviceReturned(JNIEnv* env, jclass, jobject token,
                                                       jint start_id) {
  desk::service_returned(env, token, start_id);
}

extern "C" JNIEXPORT void JNICALL
Java_com_xrdroid_venture_XrActivityManager_createReturned(JNIEnv* env, jclass, jobject token) {
  desk::create_returned(env, token);
}
