#pragma once

#include "engine_internal.h"
#include "start_records.h"
#include <list>
#include <string>

namespace desk::service {

struct BindingTable;
enum class FrameworkPublication : unsigned char { unknown, published, absent, inconsistent };
enum class Admission { start, direct, remote };

// A Framework generation only owns JNI references and CREATE state. It has
// no global index. START and BIND may reference the same Android object.
struct Registration {
  char cls[256];
  jobject token;
  jobject owner;
  jobject owner_token;
  Admission bind_route;  // Resolved once from the guest archive, independent of the caller.
  bool creating, retiring;
  FrameworkPublication publication;
};

struct StartKey {
  char cls[256];
  jobject token;
  jobject completion;
  jint start_id;
  jint running;
};
struct StartRecord : StartKey {
  Registration* registration;
  StartRecords starts;
  jlong latest_ticket, target_returned_ticket, owner_returned_ticket;
  // Last stub receipt across sibling classes, scoped to this owner token.
  jlong owner_receipt_ticket = 0;
  jint owner_start_id = 0;
  bool stop_claimed = false;
};

struct BindingKey {
  char cls[256];
  jobject token;
};
struct BindingState {
  Registration* registration;
  BindingTable* filters;
  // CREATE may still be queued. Only the exact posted request can
  // consume this reservation. A system UNBIND carries a different Intent.
  struct Reservation {
    jobject envelope;  // global until claimed or retired
    std::string identifier;
    bool cancelled = false;
  };
  std::list<Reservation> pending;
  unsigned refs;
  bool reserve(JNIEnv* env, jobject envelope, const std::string& identifier);
  bool dispatching, stop_claimed;
  bool busy() const { return dispatching || refs || !pending.empty(); }
};
#if defined(__aarch64__)
static_assert(sizeof(StartKey) == 0x118 && offsetof(StartKey, completion) == 0x108);
static_assert(sizeof(BindingKey) == 0x108 && offsetof(BindingKey, token) == 0x100);
#endif

// All lookups and updates require g_service_mutex. Never retain a lookup
// across Android calls. Only the pinned filter queue may outlive the lock.
extern pthread_mutex_t g_service_mutex;
extern std::list<StartRecord> service_starts;
StartRecord* start_locked(const char* cls);
BindingState* bindings_locked(const char* cls);
BindingState* bindings_locked(JNIEnv* env, jobject token);
Registration* registration_locked(const char* cls);
Registration* registration_locked(JNIEnv* env, jobject token);
bool remember_direct_token_locked(const Registration* target);
void remember_remote_token_locked(const Registration* target);
bool take_binding_token_locked(const Registration* target);
bool admit_locked(Registration* target, Admission kind);
bool can_destroy_locked(const Registration* target);
void release_locked(JNIEnv* env, Registration* target);
void visit_registrations_locked(void (*visit)(Registration&, void*), void* data);
template<class F> void for_each_registration_locked(F fn) {
  visit_registrations_locked([](Registration& target, void* data) {
    (*static_cast<F*>(data))(target);
  }, &fn);
}
void enqueue_receipt_locked(PendingServiceStart* request);
PendingServiceStart* take_receipt_locked(JNIEnv* env, jobject owner, jint start_id, StartRecord*& record);
bool service_class_key(JNIEnv* env, jobject envelope, char (&out)[sizeof(Registration::cls)]);

}  // namespace desk::service
