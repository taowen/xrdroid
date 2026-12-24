#include "binder_identity.h"
#include "registry.h"
#include "bindings.h"
#include <array>
#include <new>
#include "process_slots.h"

namespace desk::service {

pthread_mutex_t g_service_mutex = PTHREAD_MUTEX_INITIALIZER;
std::list<StartRecord> service_starts;

// 0x15c89c appends connections independently of the eight stop keys
// written by 0x17b364 after scheduleBindService succeeds.
static std::list<BindingState*> direct_clients;
static std::array<BindingKey, 8> direct_tokens{};

bool remember_direct_token_locked(const Registration* target) {
  BindingKey* free = nullptr;
  for (auto& key : direct_tokens) {
    if (key.token && !strcmp(key.cls, target->cls)) {
      key.token = target->token;
      return true;
    }
    if (!key.token && !free) free = &key;
  }
  if (!free) return false;
  snprintf(free->cls, sizeof(free->cls), "%s", target->cls);
  free->token = target->token;  // Borrowed until release_locked.
  return true;
}

// Connection state exists before publication and survives consumption of
// the stop token. 0x166c74 installs the latter only on the remote reply.
static std::list<BindingState*> remote_clients;
static std::list<BindingKey> remote_tokens;

void remember_remote_token_locked(const Registration* target) {
  for (auto& key : remote_tokens) {
    if (!strcmp(key.cls, target->cls)) {
      key.token = target->token;
      return;
    }
  }
  auto& key = remote_tokens.emplace_back();
  snprintf(key.cls, sizeof(key.cls), "%s", target->cls);
  key.token = target->token;
}

bool take_binding_token_locked(const Registration* target) {
  if (target->bind_route == Admission::direct) {
    for (auto& key : direct_tokens) {
      if (key.token && key.token == target->token) {
        key = {};
        return true;
      }
    }
  } else {
    for (auto it = remote_tokens.begin(); it != remote_tokens.end(); ++it) {
      if (it->token == target->token) {
        remote_tokens.erase(it);
        return true;
      }
    }
  }
  return false;
}

StartRecord* start_locked(const char* cls) {
  for (auto& row : service_starts)
    if (!strcmp(row.cls, cls)) return &row;
  return nullptr;
}

static BindingState* direct_locked(const char* cls) {
  for (auto* bound : direct_clients)
    if (!strcmp(bound->registration->cls, cls)) return bound;
  return nullptr;
}

static BindingState* remote_locked(const char* cls) {
  for (auto* bound : remote_clients)
    if (!strcmp(bound->registration->cls, cls)) return bound;
  return nullptr;
}

BindingState* bindings_locked(const char* cls) {
  auto* local = direct_locked(cls);
  return local ? local : remote_locked(cls);
}

BindingState* bindings_locked(JNIEnv* env, jobject token) {
  if (!token) return nullptr;
  for (auto* bound : direct_clients)
    if (desk::same_binder(env, bound->registration->token, token)) return bound;
  for (auto* bound : remote_clients)
    if (desk::same_binder(env, bound->registration->token, token)) return bound;
  return nullptr;
}

Registration* registration_locked(const char* cls) {
  if (auto* start = start_locked(cls)) return start->registration;
  auto* bound = bindings_locked(cls);
  return bound ? bound->registration : nullptr;
}

Registration* registration_locked(JNIEnv* env, jobject token) {
  if (auto* bound = bindings_locked(env, token)) return bound->registration;
  for (auto& row : service_starts)
    if (desk::same_binder(env, row.token, token)) return row.registration;
  return nullptr;
}

void visit_registrations_locked(void (*visit)(Registration&, void*), void* data) {
  for (auto& row : service_starts) visit(*row.registration, data);
  for (auto* bound : direct_clients)
    if (bound && !start_locked(bound->registration->cls)) visit(*bound->registration, data);
  for (auto* bound : remote_clients)
    if (!start_locked(bound->registration->cls)) visit(*bound->registration, data);
}

bool admit_locked(Registration* target, Admission kind) {
  const auto* cls = target->cls;
  if (kind == Admission::start) {
    if (auto* start = start_locked(cls)) return start->registration == target;
    auto& row = service_starts.emplace_back();
    snprintf(row.cls, sizeof(row.cls), "%s", cls);
    row.token = target->token;
    row.registration = target;
    return true;
  }
  if (kind != target->bind_route) return false;
  const bool direct = kind == Admission::direct;
  if (auto* clients = bindings_locked(cls)) return clients->registration == target;
  auto* clients = new (std::nothrow) BindingState{};
  if (!clients) return false;
  clients->registration = target;
  (direct ? direct_clients : remote_clients).push_back(clients);
  return true;
}

bool BindingState::reserve(JNIEnv* env, jobject envelope, const std::string& identifier) {
  auto ref = env->NewGlobalRef(envelope);
  if (!ref) return false;
  pending.push_back({ref, identifier});
  return true;
}

bool can_destroy_locked(const Registration* target) {
  auto* start = start_locked(target->cls);
  auto* bound = bindings_locked(target->cls);
  return !target->creating && (!start || (!start->running && !start->starts.barriers)) &&
         (!bound || !bound->busy());
}

static PendingServiceStart* first_receipt = nullptr;
static PendingServiceStart* last_receipt = nullptr;

void enqueue_receipt_locked(PendingServiceStart* request) {
  request->older = last_receipt;
  if (last_receipt) last_receipt->newer = request;
  else first_receipt = request;
  last_receipt = request;
}

static void unlink_receipt_locked(PendingServiceStart* request) {
  if (request->older) request->older->newer = request->newer;
  else if (first_receipt == request) first_receipt = request->newer;
  else return;  // already consumed or never registered
  if (request->newer) request->newer->older = request->older;
  else last_receipt = request->older;
  request->older = request->newer = nullptr;
}

// 0x16c6b4 checks the head, 0x16c754 scans forward on a mismatch.
// Android may reuse an ID on a different registration. Keep the actual
// stub token as a generation guard before removing the matching key.
PendingServiceStart* take_receipt_locked(JNIEnv* env, jobject owner, jint start_id,
                                         StartRecord*& record) {
  for (auto* item = first_receipt; item; item = item->newer) {
    if (item->key.start_id != start_id) continue;
    auto* entry = start_locked(item->key.cls);
    if (!entry || !desk::same_binder(env, entry->registration->owner_token, owner)) continue;
    unlink_receipt_locked(item);
    record = entry;
    return item;
  }
  return nullptr;
}

// Start, bind, unbind and stop must resolve the same registry key. Read
// one extra byte so truncated identifiers can never alias another service.
bool service_class_key(JNIEnv* env, jobject envelope, char (&out)[sizeof(Registration::cls)]) {
  char name[sizeof(out) + 1] = {};
  if (!intent_get_string_extra(env, envelope, "TARGET_SERVICE_CLASS", name, sizeof(name)) ||
      !name[0]) {
    // 0x29831c: fall back to the getTarget cache from the claimed slot.
    const char* cached = engine_slot_target();
    if (!cached || !*cached) return false;
    snprintf(name, sizeof(name), "%s", cached);
  }
  if (!name[0] || strlen(name) >= sizeof(out))
    return false;
  if (name[0] != '.') {
    memcpy(out, name, strlen(name) + 1);
    return true;
  }
  char package[sizeof(out)] = {};
  if (!intent_get_string_extra(env, envelope, "TARGET_PACKAGE", package, sizeof(package)))
    snprintf(package, sizeof(package), "%s", g_target_package);
  if (!package[0] || !name[1] || strlen(package) + strlen(name) >= sizeof(out)) return false;
  snprintf(out, sizeof(out), "%s%s", package, name);
  return true;
}

void release_locked(JNIEnv* env, Registration* target) {
  pool_membership(target->cls, false);
  for (auto it = service_starts.begin(); it != service_starts.end(); ++it) {
    if (it->registration != target) continue;
    while (it->starts.head) {
      auto* item = it->starts.head;
      it->starts.head = item->next;
      unlink_receipt_locked(item);
      delete item;
    }
    if (it->completion) env->DeleteGlobalRef(it->completion);
    service_starts.erase(it);
    break;
  }
  auto* bound = bindings_locked(target->cls);
  if (bound && bound->registration == target) {
    (target->bind_route == Admission::direct ? direct_clients : remote_clients).remove(bound);
    take_binding_token_locked(target);
    if (bound->filters) {
      bound->filters->clear(env);
      delete bound->filters;
    }
    for (auto& item : bound->pending) env->DeleteGlobalRef(item.envelope);
    delete bound;
  }
  if (target->owner) env->DeleteGlobalRef(target->owner);
  if (target->owner_token) env->DeleteGlobalRef(target->owner_token);
  env->DeleteGlobalRef(target->token);
  delete target;
}

}  // namespace desk::service
