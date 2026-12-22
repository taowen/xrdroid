// AgentMain request mailbox (8 slots).
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {

// ---------------------------------------------------------------------------
// AgentMain request mailbox (8 slots, original 0x41ac98 stride 0x8038)
//
// The local IExecutor creates a request slot (state 1), asks AgentMain to
// process it on the main thread (AgentMain.post -> nativeRun), waits on the
// condition variable for the result (state 3) and turns it into the binder
// reply.  WebView JS evaluation and screenshots complete asynchronously via
// nativeJsResult / nativeShotResult; all other commands finish inside
// nativeRun's dispatch before the worker condvar is signalled.
// ---------------------------------------------------------------------------
pthread_mutex_t g_request_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_request_cond = PTHREAD_COND_INITIALIZER;
RequestSlot g_requests[8] = {};
long g_request_next_id = 1;
jclass g_agent_main_class = nullptr;
jmethodID g_agent_main_post = nullptr;

RequestSlot* find_request_locked(long id) {
  if (id == 0)
    return nullptr;
  for (RequestSlot& slot : g_requests) {
    if (slot.state != 0 && slot.id == id)
      return &slot;
  }
  return nullptr;
}

void clear_request_slot_locked(RequestSlot* slot) {
  if (!slot)
    return;
  free(slot->text);
  free(slot->result_text);
  memset(slot, 0, sizeof(*slot));
}

long request_create_locked(int code, int arg_a, int arg_b, int arg_c,
                           const char* text) {
  RequestSlot* slot = nullptr;
  for (RequestSlot& cand : g_requests) {
    if (cand.state == 0) {
      slot = &cand;
      break;
    }
  }
  if (!slot) {
    for (RequestSlot& cand : g_requests) {
      if (cand.state == 4) {
        clear_request_slot_locked(&cand);
        slot = &cand;
        break;
      }
    }
  }
  if (!slot)
    return -4;
  memset(slot, 0, sizeof(*slot));
  slot->state = 1;
  slot->id = g_request_next_id++;
  slot->code = code;
  slot->arg_a = arg_a;
  slot->arg_b = arg_b;
  slot->arg_c = arg_c;
  slot->result_fd = -1;
  if (text)
    slot->text = strdup(text);
  else
    slot->text = strdup("");
  return slot->id;
}

void finish_request_locked(RequestSlot* slot, int status, int code, int fd,
                           const char* text) {
  if (!slot)
    return;
  slot->result_status = status;
  slot->result_code = code;
  slot->result_fd = fd;
  free(slot->result_text);
  slot->result_text = strdup(text ? text : "");
  slot->state = 3;
  pthread_cond_broadcast(&g_request_cond);
}

int finish_request_by_id(long id, int status, int code, int fd,
                         const char* text) {
  pthread_mutex_lock(&g_request_mutex);
  RequestSlot* slot = find_request_locked(id);
  int rc = -1;
  if (slot && slot->state == 2) {
    finish_request_locked(slot, status, code, fd, text);
    rc = 0;
  }
  pthread_mutex_unlock(&g_request_mutex);
  return rc;
}

// 0x19d000 - wait for request completion; 3000 ms deadline, timed-out
// requests transition to state 4 and are reclaimed by the next create.
int request_wait(long id, int timeout_ms, int* out_status, int* out_code,
                 int* out_fd, char** out_text) {
  if (!out_status)
    return -2;
  if (out_status)
    *out_status = -1;
  if (out_code)
    *out_code = 0;
  if (out_fd)
    *out_fd = -1;
  if (out_text)
    *out_text = nullptr;
  struct timespec deadline {};
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += timeout_ms / 1000;
  deadline.tv_nsec += static_cast<long>(timeout_ms % 1000) * 1000000L;
  if (deadline.tv_nsec >= 1000000000L) {
    deadline.tv_sec++;
    deadline.tv_nsec -= 1000000000L;
  }
  pthread_mutex_lock(&g_request_mutex);
  RequestSlot* slot = find_request_locked(id);
  if (!slot) {
    pthread_mutex_unlock(&g_request_mutex);
    if (out_status)
      *out_status = -1;
    return -1;
  }
  while (slot->state == 1 || slot->state == 2) {
    int rc = pthread_cond_timedwait(&g_request_cond, &g_request_mutex,
                                    &deadline);
    if (rc == ETIMEDOUT) {
      if (slot->state == 1 || slot->state == 2)
        slot->state = 4;
      pthread_mutex_unlock(&g_request_mutex);
      if (out_status)
        *out_status = -5;
      return -5;
    }
  }
  if (slot->state != 3) {
    pthread_mutex_unlock(&g_request_mutex);
    if (out_status)
      *out_status = -1;
    return -1;
  }
  int status = slot->result_status;
  int code = slot->result_code;
  int fd = slot->result_fd;
  char* text = slot->result_text ? slot->result_text : strdup("");
  slot->result_text = nullptr;
  clear_request_slot_locked(slot);
  pthread_mutex_unlock(&g_request_mutex);
  if (out_status)
    *out_status = status;
  if (out_code)
    *out_code = code;
  if (out_fd)
    *out_fd = fd;
  if (out_text)
    *out_text = text;
  else
    free(text);
  return status;
}


}  // namespace desk
