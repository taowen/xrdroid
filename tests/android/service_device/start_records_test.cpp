// Run on Android arm64 with the same records as the service dispatcher.
#include "start_records.h"
#include <cassert>
#include <initializer_list>
#include <cstdio>
using namespace desk::service;

static PendingServiceStart* append(StartRecords& starts, int id, jlong ticket, bool observed=true) {
  auto* item = new PendingServiceStart{};
  item->ticket = ticket;
  item->key.start_id = id;
  starts.append(item, observed);
  return item;
}

int main() {
  for (const char* order : {"BOT", "BTO", "OBT", "OTB", "TBO", "TOB"}) {
    StartRecords starts{};
    auto* item = append(starts, 11, 91);
    bool barrier = false;
    for (const char* event = order; *event; ++event) {
      assert(starts.head);
      assert(!starts.barrier(92, true));
      assert(!starts.target(12));
      switch (*event) {
        case 'B':
          assert(starts.barrier(91, false));
          assert(starts.barrier(91, true));
          assert(!starts.barrier(91, true));
          barrier = true;
          break;
        case 'O': assert(starts.owner(item) == 91); break;
        case 'T':
          assert(starts.target(11) == 91);
          assert(!starts.target(11));
          break;
      }
      assert(starts.barriers == (barrier ? 0u : 1u));
    }
    assert(!starts.head);
    std::printf("%s passed\n", order);
  }
  StartRecords starts{};
  auto* first = append(starts, 11, 1);
  auto* next = append(starts, 12, 2);
  assert(starts.barrier(1, true));
  assert(starts.owner(next) == 2 && starts.target(12) == 2);
  assert(starts.barrier(2, true) && !starts.barriers && starts.head == first);
  assert(starts.target(11) == 1 && starts.owner(first) == 1 && !starts.head);
  append(starts, 11, 3, false);
  assert(!starts.barrier(1, true) && starts.barrier(3, true) && !starts.head);
  std::puts("PASS interleaved, stale barrier and unobserved start");
}
