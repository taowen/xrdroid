#pragma once

#include <jni.h>
#include <cstddef>

namespace desk::service {

// libnative 0x16c294..0x16c2c4: the process-wide START wait key.
// Keep XR queue links and main-looper tickets outside this payload.
struct ServiceStartKey {
  char cls[256];
  jint start_id;
};
static_assert(sizeof(ServiceStartKey) == 0x104 && offsetof(ServiceStartKey, start_id) == 0x100);

struct PendingServiceStart {
  ServiceStartKey key;
  jlong ticket;
  bool observed;
  bool target_returned;
  bool owner_returned;
  bool barrier_seen;
  PendingServiceStart* next;  // lifetime owned by the slot until all expected events or release
  PendingServiceStart* older;
  PendingServiceStart* newer;
};

// Protected by g_service_mutex. The looper barrier closes the delivery
// window for STOP, but cannot acknowledge either transaction. A slot owns
// its records even after the barrier, until both receipts or retirement.
struct StartRecords {
  PendingServiceStart* head;
  unsigned barriers;

  void append(PendingServiceStart* item, bool observed) {
    item->observed = observed;
    auto** tail = &head;
    while (*tail) tail = &(*tail)->next;
    *tail = item;
    ++barriers;
  }

  void collect(PendingServiceStart* item) {
    if (!item->barrier_seen) return;
    if (item->observed && (!item->target_returned || !item->owner_returned)) return;
    auto** link = &head;
    while (*link && *link != item) link = &(*link)->next;
    if (*link) {
      *link = item->next;
      delete item;
    }
  }

  bool barrier(jlong ticket, bool consume) {
    for (auto* item = head; item; item = item->next) {
      if (item->ticket != ticket || item->barrier_seen) continue;
      if (consume) {
        item->barrier_seen = true;
        --barriers;
        collect(item);
      }
      return true;
    }
    return false;
  }

  jlong target(jint id) {
    for (auto* item = head; item; item = item->next) {
      if (item->key.start_id != id || item->target_returned) continue;
      const auto ticket = item->ticket;
      item->target_returned = true;
      collect(item);
      return ticket;
    }
    return 0;
  }

  // Called only after unlinking from the process-wide receipt FIFO.
  jlong owner(PendingServiceStart* item) {
    const auto ticket = item->ticket;
    item->owner_returned = true;
    collect(item);
    return ticket;
  }
};

}  // namespace desk::service
