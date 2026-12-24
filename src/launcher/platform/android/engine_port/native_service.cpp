// Process-global native service endpoint and pool path cache.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace {

// Both libraries create com.vdesk.INativeService once and keep the Binder
// alive for the lifetime of the process (0x2ab9b8 / 0x1ba7b8).
std::mutex g_native_service_mutex;
AIBinder_Class* g_native_service_class = nullptr;
AIBinder* g_native_service_binder = nullptr;

void* native_service_create(void*) {
  return calloc(1, 4);  // 0x2abae0
}

void native_service_destroy(void* user) {
  free(user);  // 0x2abb10
}

binder_status_t native_service_transact(AIBinder*, transaction_code_t,
                                        const AParcel*, AParcel*) {
  return STATUS_UNKNOWN_TRANSACTION;
}

// 0x2a5620 / 0x1b6e60: first non-empty pool path wins.
std::mutex g_pool_path_mutex;
char g_pool_path[600] = {};

}  // namespace

namespace desk {

void ensure_native_service() {
  std::lock_guard<std::mutex> lock(g_native_service_mutex);
  if (!g_native_service_binder) {
    if (!g_native_service_class) {
      g_native_service_class = AIBinder_Class_define(
          "com.vdesk.INativeService", native_service_create,
          native_service_destroy, native_service_transact);
    }
    if (g_native_service_class)
      g_native_service_binder = AIBinder_new(g_native_service_class, nullptr);
  }
}

void remember_pool_path(const char* path) {
  if (!path || !*path)
    return;
  std::lock_guard<std::mutex> lock(g_pool_path_mutex);
  if (!g_pool_path[0])
    snprintf(g_pool_path, sizeof(g_pool_path), "%s", path);
}

}  // namespace desk
