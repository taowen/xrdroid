#include "registry.h"

namespace desk::service {

// Original registry appends to a dynamically growing container (capacity is
// doubled when full) instead of evicting older services at a fixed limit.
ServiceSlot* g_service_slots = nullptr;
int g_service_capacity = 0;
unsigned long long g_service_sequence = 0;
pthread_mutex_t g_service_mutex = PTHREAD_MUTEX_INITIALIZER;

bool service_slot_reserve_locked(int needed) {
  if (needed <= g_service_capacity)
    return true;
  if (needed < 0)
    return false;
  int capacity = g_service_capacity > 0 ? g_service_capacity : 1;
  while (capacity < needed) {
    if (capacity > 0x3fffffff) {
      capacity = needed;
      break;
    }
    capacity *= 2;
  }
  size_t bytes = sizeof(ServiceSlot) * static_cast<size_t>(capacity);
  ServiceSlot* grown = static_cast<ServiceSlot*>(realloc(g_service_slots, bytes));
  if (!grown)
    return false;
  memset(grown + g_service_capacity, 0,
         sizeof(ServiceSlot) *
             static_cast<size_t>(capacity - g_service_capacity));
  g_service_slots = grown;
  g_service_capacity = capacity;
  return true;
}

int service_slot_find_locked(const char* cls) {
  if (!cls)
    return -1;
  for (int i = 0; i < g_service_capacity; i++) {
    if (g_service_slots[i].used && strcmp(g_service_slots[i].cls, cls) == 0)
      return i;
  }
  return -1;
}

void service_slot_touch_locked(int index) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots ||
      !g_service_slots[index].used)
    return;
  g_service_slots[index].last_used = ++g_service_sequence;
}

int service_slot_alloc_locked() {
  for (int i = 0; i < g_service_capacity; i++) {
    if (!g_service_slots[i].used) {
      memset(&g_service_slots[i], 0, sizeof(g_service_slots[i]));
      return i;
    }
  }
  int index = g_service_capacity;
  if (!service_slot_reserve_locked(index + 1))
    return -1;
  memset(&g_service_slots[index], 0, sizeof(g_service_slots[index]));
  return index;
}

void service_slot_store_locked(JNIEnv* env, int index, const char* cls,
                               jobject token_global, int start_id) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots)
    return;
  ServiceSlot& slot = g_service_slots[index];
  if (slot.used) {
    if (slot.filters) env->DeleteGlobalRef(slot.filters);
    if (slot.target)
      env->DeleteGlobalRef(slot.target);
    if (slot.token && slot.token != token_global)
      env->DeleteGlobalRef(slot.token);
    if (slot.completion)
      env->DeleteGlobalRef(slot.completion);
  }
  memset(&slot, 0, sizeof(slot));
  slot.used = true;
  snprintf(slot.cls, sizeof(slot.cls), "%s", cls ? cls : "");
  slot.token = token_global;
  slot.start_id = start_id;
  slot.running = 1;
  slot.last_used = ++g_service_sequence;
}

void service_slot_release_locked(JNIEnv* env, int index) {
  if (index < 0 || index >= g_service_capacity || !g_service_slots)
    return;
  ServiceSlot& slot = g_service_slots[index];
  if (!slot.used)
    return;
  if (env && slot.filters) env->DeleteGlobalRef(slot.filters);
  if (env && slot.target)
    env->DeleteGlobalRef(slot.target);
  if (env && slot.token)
    env->DeleteGlobalRef(slot.token);
  if (env && slot.completion)
    env->DeleteGlobalRef(slot.completion);
  memset(&slot, 0, sizeof(slot));
}

}  // namespace desk::service
