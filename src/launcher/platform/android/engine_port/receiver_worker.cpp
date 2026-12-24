// SPDX-License-Identifier: GPL-3.0-or-later
#include "receiver_worker.h"
#include "host/receiver.h"
#include <cstring>
#include <utility>
#include <android/log.h>
#include <condition_variable>
#include <mutex>
#include <pthread.h>

namespace desk {
namespace {

// NC1 and 0x17e794 consume the same immutable, lease-scoped rows.
std::shared_ptr<const service::ReceiverRows> process_rows;

// No guest class lookup or Bundle unpacking while the caller waits.
// The publication lock is held only for claims. All JNI inputs are global.
using Callback = jobject (*)(JNIEnv*, jclass, jobject);
struct Request {
  const std::function<void(JNIEnv*)>& execute;
  jthrowable error = nullptr;
  bool done = false;
  bool executed = false;
};

jobject snapshot(JNIEnv* env, jclass type, jobject owner) {
  // The caller holds StubReceiverBase.class. Unlike Activity reentry,
  // a receiver claim clears the pair only when an Intent is present.
  auto stub = env->GetStaticFieldID(type, "sLastStub", "Lcom/sanbuff/stub/StubReceiverBase;");
  if (!stub) return nullptr;
  auto current = env->GetStaticObjectField(type, stub);
  if (!current || env->ExceptionCheck() || !env->IsSameObject(current, owner)) return nullptr;
  auto field = env->GetStaticFieldID(type, "sLastIntent", "Landroid/content/Intent;");
  if (!field) return nullptr;
  auto intent = env->GetStaticObjectField(type, field);
  if (!intent || env->ExceptionCheck()) return nullptr;
  env->SetStaticObjectField(type, stub, nullptr);
  if (env->ExceptionCheck()) return nullptr;
  env->SetStaticObjectField(type, field, nullptr);
  if (env->ExceptionCheck()) return nullptr;
  auto cls = env->FindClass("android/content/Intent");
  auto copy = cls ? env->GetMethodID(cls, "<init>", "(Landroid/content/Intent;)V") : nullptr;
  return copy ? env->NewObject(cls, copy, intent) : nullptr;
}

// The reference walks actions in row order and returns the first class.
// The sender has already handled filter priority and process selection.
jobject match_action(JNIEnv* env, jclass, jobject argument) {
  auto rows = std::atomic_load(&process_rows);
  if (!rows) return nullptr;
  auto action = static_cast<jstring>(argument);
  const char* key = env->GetStringUTFChars(action, nullptr);
  if (!key) return nullptr;
  const char* match = nullptr;
  for (const auto& row : *rows) {
    for (const auto& candidate : row.actions) {
      if (!candidate[0] || !memchr(candidate, 0, sizeof(candidate))) break;
      if (!strcmp(candidate, key)) {
        match = row.name;
        break;
      }
    }
    if (match) break;
  }
  env->ReleaseStringUTFChars(action, key);
  return match && *match && memchr(match, 0, sizeof(service::ReceiverRow::name))
      ? env->NewStringUTF(match) : nullptr;
}

// The normal path in ELF 0x13cdc4 waits for a single callback on 0x13cf78.
// Reentry and unavailable worker paths execute on the calling thread.
thread_local bool in_callback = false;

class ReceiverWorker {
 public:
  bool run(JavaVM* vm, Request& request) {
    std::unique_lock<std::mutex> guard(lock_);
    changed_.wait(guard, [this] { return !pending_; });
    if (!started_) {
      vm_ = vm;
      pthread_t thread;
      if (pthread_create(&thread, nullptr, enter, this) != 0) return false;
      pthread_detach(thread);
      started_ = true;
    }
    pending_ = &request;
    changed_.notify_all();
    changed_.wait(guard, [&request] { return request.done; });
    return request.executed;
  }

 private:
  static void* enter(void* arg) {
    auto& worker = *static_cast<ReceiverWorker*>(arg);
    in_callback = true;
    JavaVMAttachArgs attach{JNI_VERSION_1_6, const_cast<char*>("XRReceiver"), nullptr};
    JNIEnv* env = nullptr;
    if (worker.vm_->AttachCurrentThreadAsDaemon(&env, &attach) != JNI_OK) {
      std::lock_guard<std::mutex> guard(worker.lock_);
      worker.started_ = false;
      worker.pending_->done = true;
      worker.pending_ = nullptr;
      worker.changed_.notify_all();
      return nullptr;
    }
    __android_log_print(ANDROID_LOG_INFO, "XrGame", "Receiver worker attached");
    worker.loop(env);
    return nullptr;
  }

  void loop(JNIEnv* env) {
    std::unique_lock<std::mutex> guard(lock_);
    for (;;) {
      changed_.wait(guard, [this] { return pending_ != nullptr; });
      auto& request = *pending_;
      guard.unlock();
      if (env->PushLocalFrame(64) == JNI_OK) {
        request.executed = true;
        request.execute(env);
        env->PopLocalFrame(nullptr);
      }
      if (!request.executed) env->ExceptionClear();
      if (env->ExceptionCheck()) {
        auto error = env->ExceptionOccurred();
        env->ExceptionClear();
        request.error = static_cast<jthrowable>(env->NewGlobalRef(error));
        env->DeleteLocalRef(error);
        if (env->ExceptionCheck()) env->ExceptionClear();
      }
      guard.lock();
      request.done = true;
      pending_ = nullptr;
      changed_.notify_all();
    }
  }

  std::mutex lock_;
  std::condition_variable changed_;
  JavaVM* vm_ = nullptr;
  Request* pending_ = nullptr;
  bool started_ = false;
};

jobject run_callback(JNIEnv* env, Callback callback, jclass type, jobject argument) {
  if (!argument) return nullptr;
  auto cls = type ? static_cast<jclass>(env->NewGlobalRef(type)) : nullptr;
  if (type && !cls) return nullptr;
  auto input = env->NewGlobalRef(argument);
  jobject output = nullptr;
  if (input) {
    run_receiver_job(env, [&](JNIEnv* worker) {
      auto result = callback(worker, cls, input);
      if (result && !worker->ExceptionCheck()) output = worker->NewGlobalRef(result);
    });
    env->DeleteGlobalRef(input);
  }
  env->DeleteGlobalRef(cls);
  if (!output) return nullptr;
  auto result = env->ExceptionCheck() ? nullptr : env->NewLocalRef(output);
  env->DeleteGlobalRef(output);
  return result;
}
}  // namespace

void run_receiver_job(JNIEnv* env, const std::function<void(JNIEnv*)>& execute) {
  JavaVM* vm = nullptr;
  if (in_callback || env->GetJavaVM(&vm) != JNI_OK) return execute(env);
  // Detached daemon and synchronization objects live for the engine process.
  static auto* worker = new ReceiverWorker;
  Request request{execute};
  if (!worker->run(vm, request)) return execute(env);
  if (request.error) {
    env->Throw(request.error);
    env->DeleteGlobalRef(request.error);
  }
}

std::shared_ptr<const service::ReceiverRows> host::publish_receiver_rows(service::ReceiverRows rows) {
  auto table = std::make_shared<const service::ReceiverRows>(std::move(rows));
  std::atomic_store(&process_rows, table);
  return table;
}

jobject claim_receiver(JNIEnv* env, jclass type, jobject stub) {
  return type ? run_callback(env, snapshot, type, stub) : nullptr;
}

jstring host::receiver_for_action(JNIEnv* env, jstring action) {
  return static_cast<jstring>(run_callback(env, match_action, nullptr, action));
}
}  // namespace desk
