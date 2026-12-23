#include "engine_internal.h"
#include "jni_support.h"
#include "activity_result.h"
#include "session.h"
#include "transaction.h"

#include "result_payload.h"

namespace desk {

using namespace host;

void host::clear_result_receipts(JNIEnv* env, HostState* state) {
  for (auto& entry : state->receipts) delete_global(env, entry.data);
  state->receipts.clear();
}

namespace {
// ActivityThread.deliverResults calls back synchronously on the main
// thread. This scope is consumed before guest code can re-enter.
struct Delivery {
  int page;
  int request;
};
thread_local Delivery delivering{};

bool take_receipt(JNIEnv* env, jobject host, int request, int result, jobject data) {
  auto* state = host_state_for(env, host);
  if (!state || state->receipts.empty()) return false;
  int page = state->page_index;
  auto key = result_uri(env, data);
  if (env->ExceptionCheck() || page_owner(page, nullptr) != state ||
      !env->IsSameObject(state->host, host)) return false;

  auto& receipts = state->receipts;
  auto selected = receipts.end();
  int best = -1;
  for (auto it = receipts.begin(); it != receipts.end(); ++it) {
    if (it->request != request || it->result != result) continue;
    int rank = result_rank(env, data, key, it->data, it->uri.c_str());
    if (rank > best) {
      selected = it;
      best = rank;
      if (best == 2) break;
    }
  }
  if (selected == receipts.end()) return false;
  delete_global(env, selected->data);
  receipts.erase(selected);
  return true;
}
}  // namespace

bool target_host_on_activity_result(JNIEnv* env, int page_index,
                                    int request_code, int result_code, jobject data) {
  auto* state = page_owner(page_index, nullptr);
  if (!env || !state) return false;
  jobject host = env->NewLocalRef(state->host);
  if (!host) return false;
  bool scheduled = schedule_activity_result_transaction(
      env, host, state, request_code, result_code, data);
  env->DeleteLocalRef(host);
  return scheduled;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubActivity_consumeScheduledResult(
    JNIEnv* env, jobject host, jint code, jint result, jobject data) {
  auto* state = host_state_for(env, host);
  if (!state) return JNI_TRUE;  // Retired stubs cannot claim new requests.
  if (delivering.page == state->page_index && delivering.request == code) {
    delivering = {};
  } else if (!take_receipt(env, host, code, result, data)) {
    return env->ExceptionCheck() || host_state_for(env, host) != state;
  }
  jobject recipient = env->NewLocalRef(state->activity);
  if (recipient) {
    if (!deliver_activity_result(env, recipient, code, result, data, [](jint) {}))
      clear_exception(env, "onActivityResult");
    env->DeleteLocalRef(recipient);
  }
  return JNI_TRUE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_sanbuff_stub_StubActivity_deliverScheduledResult(
    JNIEnv* env, jobject host, jint page, jint request, jobject token, jobject results) {
  auto* state = page_owner(page, nullptr);
  if (!state || !env->IsSameObject(state->host, host) ||
      !env->IsSameObject(state->token, token)) return;
  auto previous = delivering;
  delivering = {page, request};
  deliver_framework_results(env, host, token, results);
  delivering = previous;
  clear_exception(env, "ActivityThread.deliverResults");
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
