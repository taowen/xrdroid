#include "engine_internal.h"
#include "jni_support.h"
#include "navigation.h"
#include "session.h"
#include "transaction.h"

#include <string>

namespace desk {

using namespace host;

namespace {
struct PendingResultDelivery {
  bool used;
  unsigned long long id;
  int request_code;
  int result_code;
  unsigned long long order;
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

std::string pending_jstring_value(JNIEnv* env, jstring value) {
  if (!env || !value)
    return {};
  char buf[16384] = {};
  if (!jni_copy_string(env, value, buf, sizeof(buf)))
    return {};
  return std::string(buf);
}

// Recoverable content key for a pending result payload.  Android result data
// is an Intent; its URI form includes extras and survives parceling into a
// freshly constructed Intent object, so matching by this key does not depend
// on JNI object identity.  Strings and other objects fall back to their text
// form, which also keeps the pending table testable without a real Android
// runtime.
std::string pending_result_data_key(JNIEnv* env, jobject data) {
  if (!env || !data)
    return {};
  jclass intent_cls = env->FindClass("android/content/Intent");
  if (intent_cls) {
    bool is_intent = env->IsInstanceOf(data, intent_cls) == JNI_TRUE;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      is_intent = false;
    }
    if (is_intent) {
      jmethodID to_uri =
          env->GetMethodID(intent_cls, "toUri", "(I)Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        to_uri = nullptr;
      }

      if (to_uri) {
        jstring uri = static_cast<jstring>(
            env->CallObjectMethod(data, to_uri, jint(1)));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          uri = nullptr;
        }
        if (uri) {
          std::string key = pending_jstring_value(env, uri);
          env->DeleteLocalRef(uri);
          if (!key.empty()) {
            env->DeleteLocalRef(intent_cls);
            return std::string("I:") + key;
          }
        }
      }
      jmethodID to_string = env->GetMethodID(
          intent_cls, "toString", "()Ljava/lang/String;");
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        to_string = nullptr;
      }

      if (to_string) {
        jstring text = static_cast<jstring>(
            env->CallObjectMethod(data, to_string));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          text = nullptr;
        }
        if (text) {
          std::string key = pending_jstring_value(env, text);
          env->DeleteLocalRef(text);
          if (!key.empty()) {
            env->DeleteLocalRef(intent_cls);
            return std::string("I:") + key;
          }
        }
      }
    }
    env->DeleteLocalRef(intent_cls);
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  jclass str_cls = env->FindClass("java/lang/String");
  if (str_cls) {
    bool is_string = env->IsInstanceOf(data, str_cls) == JNI_TRUE;
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      is_string = false;
    }
    env->DeleteLocalRef(str_cls);
    if (is_string) {
      std::string key =
          pending_jstring_value(env, static_cast<jstring>(data));
      if (!key.empty())
        return std::string("S:") + key;
    }
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  jclass cls = env->GetObjectClass(data);
  if (cls) {
    jmethodID to_string =
        env->GetMethodID(cls, "toString", "()Ljava/lang/String;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      to_string = nullptr;
    }

    if (to_string) {
      jstring text = static_cast<jstring>(
          env->CallObjectMethod(data, to_string));
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        text = nullptr;
      }
      if (text) {
        std::string key = pending_jstring_value(env, text);
        env->DeleteLocalRef(text);
        if (!key.empty()) {
          env->DeleteLocalRef(cls);
          return std::string("T:") + key;
        }
      }
    }
    env->DeleteLocalRef(cls);
  } else if (env->ExceptionCheck()) {
    env->ExceptionClear();
  }
  return {};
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
  std::string key = pending_result_data_key(env, data);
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
  entry.order = entry.id;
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

// The Android transaction may return after navigation changed the stack.
// Select the recipient once and only deliver while that instance is live.
bool still_attached(JNIEnv* env, HostState* st, jobject target) {
  if (!st || !target) return false;
  if (env->IsSameObject(st->activity, target)) return true;
  for (int i = 0; i < st->prev_count; ++i)
    if (env->IsSameObject(st->prev_activity[i], target)) return true;
  return false;
}

// Returning true means the transaction was consumed. A retired recipient
// or a failed guest callback must never fall through to a new request.
bool consume_result(JNIEnv* env, jobject owner, int code, int result, jobject data) {
  if (!env) return false;
  std::string key = pending_result_data_key(env, data);
  jobject host = nullptr, recipient = nullptr, payload = nullptr;
  pthread_mutex_lock(&g_pending_result_mutex);
  int selected = -1, best = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    const auto& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != code || entry.result_code != result ||
        (owner && !env->IsSameObject(owner, entry.host))) continue;
    int rank = 0;
    if (env->IsSameObject(data, entry.data)) rank = 2;
    else if (!key.empty() && entry.data_key) {
      if (key != entry.data_key) continue;
      rank = 1;
    }
    if (selected < 0 || rank > best || (rank == best && entry.order < g_pending_results[selected].order)) {
      selected = i;
      best = rank;
    }
  }
  if (selected >= 0) {
    auto& entry = g_pending_results[selected];
    host = env->NewLocalRef(entry.host);
    if (host) recipient = env->NewLocalRef(entry.recipient);
    if (recipient && !data && entry.data) payload = env->NewLocalRef(entry.data);
    pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (selected < 0) return false;
  if (host && recipient && !env->ExceptionCheck() &&
      still_attached(env, host_state_for(env, host), recipient)) {
    invoke_activity_int_method(env, recipient, "onActivityResult",
                               "(IILandroid/content/Intent;)V", code, result, data ? data : payload);
  }
  if (payload) env->DeleteLocalRef(payload);
  if (recipient) env->DeleteLocalRef(recipient);
  if (host) env->DeleteLocalRef(host);
  return true;
}
}  // namespace

bool target_host_on_activity_result(JNIEnv* env, int page_index, int request_code,
                                    int result_code, jobject data) {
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
  // Intent serialization may re-enter the host and change its Activity stack.
  HostState* current = ticket ? host_state_for(env, host) : nullptr;
  bool scheduled = ticket && still_attached(env, current, recipient) &&
      schedule_activity_result_transaction(env, host, current, request_code, result_code, data);
  env->DeleteLocalRef(recipient);
  env->DeleteLocalRef(host);
  if (!ticket) return false;
  if (!scheduled) pending_result_remove_slot(env, ticket);
  return scheduled;
}

bool target_host_deliver_pending_result(JNIEnv* env, int code, int result, jobject data) {
  return consume_result(env, nullptr, code, result, data);
}

bool target_host_deliver_pending_result_for(JNIEnv* env, jobject host, int code,
                                            int result, jobject data) {
  return consume_result(env, host, code, result, data);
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
