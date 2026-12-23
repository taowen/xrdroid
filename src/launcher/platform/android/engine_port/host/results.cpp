#include "engine_internal.h"
#include "jni_support.h"
#include "activity_result.h"
#include "session.h"
#include "transaction.h"

#include "result_payload.h"

namespace desk {

using namespace host;

namespace {
struct PendingResultDelivery {
  bool used;
  unsigned long long id;
  int request_code;
  int result_code;
  bool posted;
  jobject host;
  jobject recipient;
  jobject data;
  char* data_key;
};
PendingResultDelivery* g_pending_results = nullptr;
int g_pending_capacity = 0;
unsigned long long g_pending_result_sequence = 0;
pthread_mutex_t g_pending_result_mutex = PTHREAD_MUTEX_INITIALIZER;

bool pending_results_reserve_locked(int needed) {
  if (needed <= g_pending_capacity)
    return true;
  int capacity = g_pending_capacity > 0 ? g_pending_capacity : 8;
  while (capacity < needed) {
    if (capacity > 0x3fffffff)
      return false;
    capacity *= 2;
  }
  PendingResultDelivery* grown = static_cast<PendingResultDelivery*>(
      realloc(g_pending_results,
              sizeof(PendingResultDelivery) * static_cast<size_t>(capacity)));
  if (!grown)
    return false;
  memset(grown + g_pending_capacity, 0,
         sizeof(PendingResultDelivery) *
             static_cast<size_t>(capacity - g_pending_capacity));
  g_pending_results = grown;
  g_pending_capacity = capacity;
  return true;
}

void pending_entry_clear(JNIEnv* env, PendingResultDelivery& entry) {
  if (entry.data_key) {
    free(entry.data_key);
    entry.data_key = nullptr;
  }
  if (env) {
    if (entry.host)
      env->DeleteGlobalRef(entry.host);
    if (entry.recipient) env->DeleteGlobalRef(entry.recipient);
    if (entry.data)
      env->DeleteGlobalRef(entry.data);
  }
  memset(&entry, 0, sizeof(entry));
}

// Append a pending result transaction.  Every call owns an independent
// record with a unique id (even for the same host/requestCode/resultCode) so
// duplicate or out-of-order completions are delivered one by one instead of
// overwriting an earlier result, and a stale cleanup cannot remove a newer
// record that reused the same array slot.
unsigned long long pending_result_store_slot(JNIEnv* env, jobject host, jobject recipient, int request_code,
                              int result_code, jobject data) {
  if (!env || !host)
    return 0;
  std::string key = result_uri(env, data);
  if (env->ExceptionCheck()) return 0;
  char* key_copy = nullptr;
  if (!key.empty()) {
    key_copy = strdup(key.c_str());
    if (!key_copy)
      return 0;
  }
  pthread_mutex_lock(&g_pending_result_mutex);
  int slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    if (!g_pending_results[i].used) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    int cap = g_pending_capacity;
    if (!pending_results_reserve_locked(cap + 1)) {
      pthread_mutex_unlock(&g_pending_result_mutex);
      free(key_copy);
      return 0;
    }
    slot = cap;
  }
  jobject host_global = env->NewGlobalRef(host);
  if (!host_global) {
    pthread_mutex_unlock(&g_pending_result_mutex);
    free(key_copy);
    return 0;
  }
  jobject data_global = nullptr;
  if (data) {
    data_global = env->NewGlobalRef(data);
    if (!data_global) {
      env->DeleteGlobalRef(host_global);
      pthread_mutex_unlock(&g_pending_result_mutex);
      free(key_copy);
      return 0;
    }
  }
  jobject recipient_global = env->NewGlobalRef(recipient);
  if (!recipient_global) {
    env->DeleteGlobalRef(host_global);
    if (data_global) env->DeleteGlobalRef(data_global);
    pthread_mutex_unlock(&g_pending_result_mutex);
    free(key_copy);
    return 0;
  }
  PendingResultDelivery& entry = g_pending_results[slot];
  if (entry.used)
    pending_entry_clear(env, entry);
  entry.used = true;
  if (++g_pending_result_sequence == 0) ++g_pending_result_sequence;
  entry.id = g_pending_result_sequence;
  entry.request_code = request_code;
  entry.result_code = result_code;
  entry.posted = false;
  entry.host = host_global;
  entry.recipient = recipient_global;
  entry.data = data_global;
  entry.data_key = key_copy;
  unsigned long long return_id = entry.id;
  pthread_mutex_unlock(&g_pending_result_mutex);
  return return_id;
}

// Clear one exact record created by pending_result_store; matching by record
// id (generation) makes a delayed cleanup harmless after slot reuse.
void pending_result_remove_slot(JNIEnv* env, unsigned long long expected) {
  if (!env || !expected)
    return;
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (entry.used && entry.id == expected) {
      pending_entry_clear(env, entry);
      break;
    }
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
}

bool still_attached(JNIEnv* env, HostState* st, jobject target) {
  return st && target && env->IsSameObject(st->activity, target);
}

// The posted Framework call re-enters StubActivity synchronously. Keep
// its generation separate from ordinary system callbacks on this thread.
thread_local unsigned long long active_delivery = 0;

}  // namespace

bool host::mark_posted_result(jlong ticket) {
  bool found = false;
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; i < g_pending_capacity; ++i) {
    auto& entry = g_pending_results[i];
    if (entry.used && entry.id == static_cast<unsigned long long>(ticket)) {
      entry.posted = true;
      found = true;
      break;
    }
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  return found;
}

namespace {
// Returning true means the transaction was consumed. A retired recipient
// or a failed guest callback must never fall through to a new request.
bool consume_result(JNIEnv* env, jobject owner, int code, int result, jobject data) {
  if (!owner) return false;
  const auto ticket = active_delivery;
  std::string key = ticket ? std::string{} : result_uri(env, data);
  if (env->ExceptionCheck()) return false;
  jobject host = nullptr, recipient = nullptr;
  pthread_mutex_lock(&g_pending_result_mutex);
  int selected = -1, best = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    const auto& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != code || entry.result_code != result ||
        !env->IsSameObject(owner, entry.host)) continue;
    if (ticket ? entry.id != ticket : entry.posted) continue;
    int rank = ticket ? 2 : result_rank(env, data, key, entry.data, entry.data_key);
    if (rank < 0) continue;
    if (selected < 0 || rank > best || (rank == best && entry.id < g_pending_results[selected].id)) {
      selected = i;
      best = rank;
    }
  }
  if (selected >= 0) {
    auto& entry = g_pending_results[selected];
    host = env->NewLocalRef(entry.host);
    if (host) recipient = env->NewLocalRef(entry.recipient);
    pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (selected < 0) return ticket != 0;
  active_delivery = 0;
  if (host && recipient && !env->ExceptionCheck() &&
      still_attached(env, host_state_for(env, host), recipient)) {
    // The original request was already consumed before scheduling.
    if (!deliver_activity_result(env, recipient, code, result, data, [](jint) {}))
      clear_exception(env, "onActivityResult");
  }
  if (recipient) env->DeleteLocalRef(recipient);
  if (host) env->DeleteLocalRef(host);
  return true;
}
}  // namespace

bool target_host_on_activity_result(JNIEnv* env, int page_index,
                                    int request_code, int result_code, jobject data) {
  if (!env) return false;
  jobject target = nullptr;
  HostState* st = page_owner(page_index, &target);
  if (!st) return false;
  jobject host = env->NewLocalRef(st->host);
  if (!host) return false;
  jobject recipient = env->NewLocalRef(target);
  if (!recipient) {
    env->DeleteLocalRef(host);
    return false;
  }
  auto ticket = pending_result_store_slot(env, host, recipient, request_code, result_code, data);
  // Intent serialization may re-enter the host and retire the recipient.
  HostState* current = ticket ? host_state_for(env, host) : nullptr;
  bool scheduled = ticket && still_attached(env, current, recipient) &&
      schedule_activity_result_transaction(env, host, current, ticket, request_code, result_code, data);
  env->DeleteLocalRef(recipient);
  env->DeleteLocalRef(host);
  if (!ticket) return false;
  if (!scheduled) pending_result_remove_slot(env, ticket);
  return scheduled;
}

// A Framework receipt belongs to its exact stub. It cannot claim another
// request or change the foreground owner.
extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubActivity_consumeScheduledResult(
    JNIEnv* env, jobject host, jint code, jint result, jobject data) {
  return consume_result(env, host, code, result, data);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_deliverScheduledResult(
    JNIEnv* env, jobject host, jlong ticket, jobject token, jobject results) {
  HostState* state = host_state_for(env, host);
  bool live = false;
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; state && i < g_pending_capacity; ++i) {
    const auto& entry = g_pending_results[i];
    if (entry.used && entry.id == static_cast<unsigned long long>(ticket) &&
        env->IsSameObject(entry.host, host) && still_attached(env, state, entry.recipient)) {
      live = true;
      break;
    }
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (live) {
    const auto previous = active_delivery;
    active_delivery = ticket;
    deliver_framework_results(env, host, token, results);
    active_delivery = previous;
    clear_exception(env, "ActivityThread.deliverResults");
  }
  pending_result_remove_slot(env, ticket);
}

// Release pending result entries owned by a destroyed host.
void target_host_clear_pending_results(JNIEnv* env, jobject host) {
  if (!env)
    return;
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used)
      continue;
    bool match = (host == nullptr);
    if (!match && entry.host) {
      match = env->IsSameObject(host, entry.host) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        match = false;
      }
    }
    if (match)
      pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
}

bool target_host_on_permission_result(JNIEnv* env, int page_index,
                                      int request_code, jobject permissions,
                                      jobject grants) {
  jobject target = nullptr;
  if (!env || !page_owner(page_index, &target)) return false;
  jobject recipient = env->NewLocalRef(target);
  if (!recipient) return false;
  jclass cls = env->GetObjectClass(recipient);
  if (!cls) {
    env->DeleteLocalRef(recipient);
    return false;
  }
  bool ok = false;
  jmethodID mid = env->GetMethodID(cls, "onRequestPermissionsResult",
                                   "(I[Ljava/lang/String;[I)V");
  if (mid) {
    env->CallVoidMethod(recipient, mid, jint(request_code), permissions,
                        grants);
    if (env->ExceptionCheck()) {
      clear_exception(env, "onRequestPermissionsResult");
    } else {
      ok = true;
    }
  } else {
    clear_exception(env, "onRequestPermissionsResult lookup");
  }
  env->DeleteLocalRef(cls);
  env->DeleteLocalRef(recipient);
  return ok;
}

}  // namespace desk
