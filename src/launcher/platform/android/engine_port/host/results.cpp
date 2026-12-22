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
  bool inspected = false;
  bool any_method_found = false;
  jclass intent_cls = env->FindClass("android/content/Intent");
  if (intent_cls) {
    inspected = true;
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
      if (to_uri)
        any_method_found = true;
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
      if (to_string)
        any_method_found = true;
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
    inspected = true;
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
    inspected = true;
    jmethodID to_string =
        env->GetMethodID(cls, "toString", "()Ljava/lang/String;");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      to_string = nullptr;
    }
    if (to_string)
      any_method_found = true;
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
  if (!inspected || !any_method_found) {
    // Minimal JNI environments without class lookup: treat the payload as a
    // string token.
    char buf[16384] = {};
    if (jni_copy_string(env, static_cast<jstring>(data), buf, sizeof(buf)) &&
        buf[0])
      return std::string("S:") + buf;
  }
  return {};
}

// Append a pending result transaction.  Every call owns an independent
// record with a unique id (even for the same host/requestCode/resultCode) so
// duplicate or out-of-order completions are delivered one by one instead of
// overwriting an earlier result, and a stale cleanup cannot remove a newer
// record that reused the same array slot.
int pending_result_store_slot(JNIEnv* env, jobject host, int request_code,
                              int result_code, jobject data) {
  if (!env || !host)
    return -1;
  std::string key = pending_result_data_key(env, data);
  char* key_copy = nullptr;
  if (!key.empty()) {
    key_copy = strdup(key.c_str());
    if (!key_copy)
      return -1;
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
      return -1;
    }
    slot = cap;
  }
  jobject host_global = env->NewGlobalRef(host);
  if (!host_global) {
    pthread_mutex_unlock(&g_pending_result_mutex);
    free(key_copy);
    return -1;
  }
  jobject data_global = nullptr;
  if (data) {
    data_global = env->NewGlobalRef(data);
    if (!data_global) {
      env->DeleteGlobalRef(host_global);
      pthread_mutex_unlock(&g_pending_result_mutex);
      free(key_copy);
      return -1;
    }
  }
  PendingResultDelivery& entry = g_pending_results[slot];
  if (entry.used)
    pending_entry_clear(env, entry);
  entry.used = true;
  entry.id = ++g_pending_result_sequence;
  entry.request_code = request_code;
  entry.result_code = result_code;
  entry.order = entry.id;
  entry.host = host_global;
  entry.data = data_global;
  entry.data_key = key_copy;
  unsigned long long return_id = entry.id;
  pthread_mutex_unlock(&g_pending_result_mutex);
  return static_cast<int>(return_id & 0x7fffffff);
}

bool pending_result_store(JNIEnv* env, jobject host, int request_code,
                          int result_code, jobject data) {
  return pending_result_store_slot(env, host, request_code, result_code,
                                   data) >= 0;
}

// Clear one exact record created by pending_result_store; matching by record
// id (generation) makes a delayed cleanup harmless after slot reuse.
void pending_result_remove_slot(JNIEnv* env, int slot) {
  if (!env || slot < 0)
    return;
  unsigned long long expected = static_cast<unsigned long long>(slot);
  pthread_mutex_lock(&g_pending_result_mutex);
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (entry.used && (entry.id & 0x7fffffff) == expected) {
      pending_entry_clear(env, entry);
      break;
    }
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
}

// Request-code based cleanup (used when no store token is available): drop
// the oldest still-pending record for that request code.
void pending_result_remove(JNIEnv* env, int request_code) {
  if (!env)
    return;
  pthread_mutex_lock(&g_pending_result_mutex);
  int slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != request_code)
      continue;
    if (slot < 0 ||
        entry.order < g_pending_results[slot].order)
      slot = i;
  }
  if (slot >= 0)
    pending_entry_clear(env, g_pending_results[slot]);
  pthread_mutex_unlock(&g_pending_result_mutex);
}
}  // namespace

// Called when the framework transaction reaches StubActivity.onActivityResult
// again with the same requestCode: deliver the pending result to the virtual
// page that issued the request.
bool target_host_deliver_pending_result(JNIEnv* env, int request_code,
                                        int result_code, jobject data) {
  if (!env)
    return false;
  std::string incoming_key = pending_result_data_key(env, data);
  jobject host = nullptr;
  jobject stored_data = nullptr;
  int stored_result = result_code;
  pthread_mutex_lock(&g_pending_result_mutex);
  int key_slot = -1;
  int identity_slot = -1;
  int fallback_slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != request_code ||
        entry.result_code != result_code)
      continue;
    if (!incoming_key.empty() && entry.data_key &&
        incoming_key == entry.data_key &&
        (key_slot < 0 || entry.order < g_pending_results[key_slot].order))
      key_slot = i;
    if (data && entry.data) {
      bool same_data = env->IsSameObject(data, entry.data) == JNI_TRUE;
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        same_data = false;
      }
      if (same_data && (identity_slot < 0 ||
                        entry.order < g_pending_results[identity_slot].order))
        identity_slot = i;
    }
    if (fallback_slot < 0 ||
        entry.order < g_pending_results[fallback_slot].order)
      fallback_slot = i;
  }
  int slot = key_slot >= 0 ? key_slot
                           : (identity_slot >= 0 ? identity_slot
                                                 : fallback_slot);
  if (slot >= 0) {
    PendingResultDelivery& entry = g_pending_results[slot];
    host = entry.host ? env->NewLocalRef(entry.host) : nullptr;
    stored_data = entry.data ? env->NewLocalRef(entry.data) : nullptr;
    stored_result = entry.result_code;
    pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (!host)
    return false;
  HostState* st = host_state_for(env, host);
  bool delivered = false;
  if (st) {
    jobject recipient = nullptr;
    for (int i = st->prev_count - 1; i >= 0; --i) {
      if (st->prev_request_code[i] == request_code && st->prev_activity[i]) {
        recipient = st->prev_activity[i];
        break;
      }
    }
    if (!recipient)
      recipient = st->activity;
    if (recipient)
      delivered = invoke_activity_int_method(
          env, recipient, "onActivityResult", "(IILandroid/content/Intent;)V",
          request_code, stored_result, data ? data : stored_data);
  }
  if (stored_data)
    env->DeleteLocalRef(stored_data);
  env->DeleteLocalRef(host);
  return delivered;
}

bool target_host_on_activity_result(JNIEnv* env, jobject host, int request_code,
                                    int result_code, jobject data) {
  HostState* st = host_state_for(env, host);
  if (!env || !st)
    return false;
  int stored_slot =
      pending_result_store_slot(env, host, request_code, result_code, data);
  if (stored_slot < 0)
    return false;
  bool scheduled = schedule_activity_result_transaction(
      env, host, st, request_code, result_code, data);
  if (!scheduled) {
    pending_result_remove_slot(env, stored_slot);
    return false;
  }
  return true;
}

bool target_host_deliver_pending_result_for(JNIEnv* env, jobject host,
                                               int request_code,
                                               int result_code, jobject data) {
  if (!env)
    return false;
  std::string incoming_key = pending_result_data_key(env, data);
  jobject chosen_host = nullptr;
  jobject stored_data = nullptr;
  int stored_result = result_code;
  pthread_mutex_lock(&g_pending_result_mutex);
  int key_slot = -1;
  int fallback_slot = -1;
  for (int i = 0; i < g_pending_capacity; ++i) {
    PendingResultDelivery& entry = g_pending_results[i];
    if (!entry.used || entry.request_code != request_code ||
        entry.result_code != result_code)
      continue;
    if (host) {
      bool same_host = false;
      if (entry.host) {
        same_host = env->IsSameObject(host, entry.host) == JNI_TRUE;
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
          same_host = false;
        }
      }
      if (!same_host)
        continue;
    }
    if (!incoming_key.empty() && entry.data_key &&
        incoming_key == entry.data_key &&
        (key_slot < 0 || entry.order < g_pending_results[key_slot].order))
      key_slot = i;
    if (fallback_slot < 0 ||
        entry.order < g_pending_results[fallback_slot].order)
      fallback_slot = i;
  }
  int slot = key_slot >= 0 ? key_slot : fallback_slot;
  if (slot >= 0) {
    PendingResultDelivery& entry = g_pending_results[slot];
    chosen_host = entry.host ? env->NewLocalRef(entry.host) : nullptr;
    stored_data = entry.data ? env->NewLocalRef(entry.data) : nullptr;
    stored_result = entry.result_code;
    pending_entry_clear(env, entry);
  }
  pthread_mutex_unlock(&g_pending_result_mutex);
  if (!chosen_host)
    return false;
  HostState* st = host_state_for(env, chosen_host);
  bool delivered = false;
  if (st) {
    jobject recipient = nullptr;
    for (int i = st->prev_count - 1; i >= 0; --i) {
      if (st->prev_request_code[i] == request_code && st->prev_activity[i]) {
        recipient = st->prev_activity[i];
        break;
      }
    }
    if (!recipient)
      recipient = st->activity;
    if (recipient)
      delivered = invoke_activity_int_method(
          env, recipient, "onActivityResult", "(IILandroid/content/Intent;)V",
          request_code, stored_result, data ? data : stored_data);
  }
  if (stored_data)
    env->DeleteLocalRef(stored_data);
  env->DeleteLocalRef(chosen_host);
  return delivered;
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

bool target_host_on_permission_result(JNIEnv* env, jobject host,
                                      int request_code, jobject permissions,
                                      jobject grants) {
  HostState* st = host_state_for(env, host);
  if (!env || !st || !st->activity)
    return false;
  jclass cls = env->GetObjectClass(st->activity);
  if (!cls)
    return false;
  bool ok = false;
  jmethodID mid = env->GetMethodID(cls, "onRequestPermissionsResult",
                                   "(I[Ljava/lang/String;[I)V");
  if (mid) {
    env->CallVoidMethod(st->activity, mid, jint(request_code), permissions,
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
  return ok;
}

}  // namespace desk
