// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "framework.h"
#include <list>
#include <string>
#include <unordered_set>

namespace desk::service {

// Read before taking the registry lock. UNBIND may have crossed Binder.
inline bool binding_identifier(JNIEnv* env, jobject envelope, std::string& key) {
  auto cls = env->FindClass("android/content/Intent");
  if (!cls) return false;
  auto identifier = env->GetMethodID(cls, "getIdentifier", "()Ljava/lang/String;");
  if (!identifier) return false;
  auto id = static_cast<jstring>(env->CallObjectMethod(envelope, identifier));
  if (env->ExceptionCheck()) return false;
  if (id) {
    const char* text = env->GetStringUTFChars(id, nullptr);
    if (!text) return false;
    key.assign(text);
    env->ReleaseStringUTFChars(id, text);
  }
  return true;
}

// A pending Framework dispatch pins the filter queue across guest callbacks.
struct BindingTable {
  struct Filter {
    jobject intent = nullptr;  // global cloneFilter, independent of guest changes
    jobject binder = nullptr;  // a null result from onBind is also cached
    std::unordered_set<std::string> clients;
    unsigned anonymous = 0;
    bool rebind = false;
    bool empty() const { return !anonymous && clients.empty(); }
  };
  // Main looper only. One Framework message per target may be awaiting its
  // receipt. The dispatching flag pins this queue through guest callbacks.
  struct Request {
    jobject envelope;  // global
    jobject reply;     // global Consumer<IBinder>, null for release
  };
  std::list<Request> queue;
  std::list<Filter> filters;
  unsigned active = 0;
  Filter* selected = nullptr;
  std::string key;
  BindingOp op = BindingOp::bind;
  jobject intent = nullptr;    // global identity passed to ApplicationThread
  jobject snapshot = nullptr;  // global filter before the guest sees the Intent
  jobject result = nullptr;    // global published binder, possibly null
  bool received = false;
  bool again = false;

  void reset(JNIEnv* env) {
    if (intent) env->DeleteGlobalRef(intent);
    if (snapshot) env->DeleteGlobalRef(snapshot);
    if (result) env->DeleteGlobalRef(result);
    intent = snapshot = result = nullptr;
    selected = nullptr;
    key.clear();
    received = again = false;
  }

  void discard_queue(JNIEnv* env) {
    reset(env);
    for (auto& q : queue) {
      env->DeleteGlobalRef(q.envelope);
      if (q.reply) env->DeleteGlobalRef(q.reply);
    }
    queue.clear();
  }

  void clear(JNIEnv* env) {
    discard_queue(env);
    for (auto& f : filters) {
      env->DeleteGlobalRef(f.intent);
      if (f.binder) env->DeleteGlobalRef(f.binder);
    }
    filters.clear();
    active = 0;
  }

  jobject acquire(JNIEnv* env) {
    if (key.empty()) ++selected->anonymous;
    else selected->clients.insert(key);
    ++active;
    return selected->binder ? env->NewLocalRef(selected->binder) : nullptr;
  }

  // A non-null intent means a Framework message is required. Otherwise
  // resolve from the cache or reject without entering guest code.
  jobject prepare(JNIEnv* env, jobject original) {
    auto& q = queue.front();
    auto cls = env->FindClass("android/content/Intent");
    if (!cls) return nullptr;
    if (!binding_identifier(env, q.envelope, key)) return nullptr;
    auto equals = env->GetMethodID(cls, "filterEquals", "(Landroid/content/Intent;)Z");
    if (!equals) return nullptr;
    for (auto& f : filters) {
      bool same = env->CallBooleanMethod(f.intent, equals, original);
      if (env->ExceptionCheck()) return nullptr;
      if (q.reply && f.clients.count(key))
        return same && f.binder ? env->NewLocalRef(f.binder) : nullptr;
      if (same) selected = &f;
    }
    if (!q.reply) {
      if (!selected) return nullptr;
      if (!key.empty()) {
        if (!selected->clients.erase(key)) return nullptr;
      } else {
        if (!selected->anonymous) return nullptr;
        --selected->anonymous;
      }
      --active;
      if (!selected->empty()) return nullptr;
      op = BindingOp::unbind;
    } else if (!selected) {
      auto clone = env->GetMethodID(cls, "cloneFilter", "()Landroid/content/Intent;");
      if (!clone) return nullptr;
      auto copy = env->CallObjectMethod(original, clone);
      if (env->ExceptionCheck() || !copy) return nullptr;
      snapshot = env->NewGlobalRef(copy);
      if (!snapshot) return nullptr;
      op = BindingOp::bind;
    } else if (selected->empty() && selected->rebind) {
      op = BindingOp::rebind;
    } else {
      return acquire(env);
    }
    intent = env->NewGlobalRef(original);
    return nullptr;
  }

  bool receive(JNIEnv* env, jobject request, jint kind, jobject value) {
    if (!intent || received) return false;
    const bool legacy = !request && kind == 0;
    bool match = env->IsSameObject(request, intent) == JNI_TRUE;
    if (!legacy && !match && request) {
      // Local token transactions cross the AIDL proxy and re-materialize
      // the Intent from a Parcel, so identity differs while the filter
      // fields (including identifier and component) stay equal.
      auto intent_cls = env->FindClass("android/content/Intent");
      auto equals = intent_cls
          ? env->GetMethodID(intent_cls, "filterEquals", "(Landroid/content/Intent;)Z")
          : nullptr;
      if (equals && env->IsInstanceOf(request, intent_cls))
        match = env->CallBooleanMethod(request, equals, intent) == JNI_TRUE;
      if (intent_cls) env->DeleteLocalRef(intent_cls);
      if (env->ExceptionCheck()) { env->ExceptionClear(); match = false; }
    }
    if (!legacy && !match) return false;
    switch (op) {
      case BindingOp::bind:
        if (kind != -1) return false;
        if (value && !(result = env->NewGlobalRef(value))) return false;
        break;
      case BindingOp::rebind:
        if (!legacy && kind != 3) return false;
        break;
      case BindingOp::unbind:
        if (!legacy && kind != 4 && kind != -2) return false;
        again = kind == -2;
        break;
    }
    received = true;
    return true;
  }

  jobject commit(JNIEnv* env) {
    if (!received) return nullptr;
    if (op == BindingOp::unbind) {
      selected->rebind = again;
      return nullptr;
    }
    if (op == BindingOp::bind) {
      filters.emplace_back();
      selected = &filters.back();
      selected->intent = snapshot;
      selected->binder = result;
      snapshot = result = nullptr;
    }
    selected->rebind = false;
    return acquire(env);
  }
};

}  // namespace desk::service
