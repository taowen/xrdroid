// Capture wait/notify state, ring counters and mapping lifecycle.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

namespace {
// ---------------------------------------------------------------------------
// Capture wait/notify state
// ---------------------------------------------------------------------------
pthread_mutex_t g_capture_mutex = PTHREAD_MUTEX_INITIALIZER;
// Shared capture ring mapping owned by capture_wait_prepare / the capture
// recorder (original DAT_005d52f0 / DAT_00354e68 and ring counters).
void* g_capture_ring_map = nullptr;
size_t g_capture_ring_size = 0;
uint32_t g_capture_ring_records = 0;
uint32_t g_capture_ring_read = 0;
uint32_t g_capture_ring_write = 0;
uint32_t g_capture_hook_records = 0;

}  // namespace

// ===========================================================================
// Capture helpers (libnative 0xdb560..0xdb9c8)
// ===========================================================================

// 0xdb560 - map the 4-byte shared generation file for a named capture stream
// (O_RDWR|O_CREAT 0666, ftruncate to 4, MAP_SHARED). Re-mapping happens when
// the stream name changes; the previous mapping is released first.
int capture_wait_prepare(const char* name) {
  static char s_wait_path[256] = {};
  if (!name)
    return -1;
  if (g_capture_state && strcmp(s_wait_path, name) == 0)
    return 0;
  if (g_capture_state) {
    munmap(g_capture_state, 4);
    g_capture_state = nullptr;
    s_wait_path[0] = '\0';
  }
  int fd = open(name, O_RDWR | O_CREAT, 0666);
  if (fd < 0)
    return -1;
  struct stat st {};
  if (fstat(fd, &st) == 0 && st.st_size < 4)
    ftruncate(fd, 4);
  void* mapped = mmap(nullptr, 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (mapped == MAP_FAILED)
    return -1;
  g_capture_state = static_cast<CaptureSharedState*>(mapped);
  snprintf(s_wait_path, sizeof(s_wait_path), "%s", name);
  return 0;
}

uint32_t engine_capture_record_count() {
  pthread_mutex_lock(&g_capture_mutex);
  uint32_t count = g_capture_ring_records;
  pthread_mutex_unlock(&g_capture_mutex);
  return count;
}

void engine_capture_reset_records() {
  pthread_mutex_lock(&g_capture_mutex);
  g_capture_ring_records = 0;
  g_capture_ring_read = 0;
  g_capture_ring_write = 0;
  g_capture_hook_records = 0;
  pthread_mutex_unlock(&g_capture_mutex);
}

// 0xdb6ec - raw futex wait on the shared generation word. The deadline is
// relative (timeout divided into seconds/nanoseconds) and generation is
// compared as a 32-bit value.
void capture_cond_timedwait(int op, CaptureSharedState* state, int unused,
                            uint32_t generation, const timespec* deadline,
                            int flags) {
  (void)unused;
  (void)flags;
  if (!state || op != 0x62)
    return;
  struct timespec rel {};
  if (deadline)
    rel = *deadline;
  syscall(static_cast<long>(op), &state->generation, FUTEX_WAIT, generation,
          deadline ? &rel : nullptr, nullptr, 0);
}

// 0x140028 area (slot cleanup): release a slot-owned object.
void release_slot_object(void* object) {
  if (object)
    free(object);
}

// The protocol parser (decoder_feed_impl) lives in capture_parser.cpp.


// 0xcc970 - release the shared capture mappings and reset the capture ring /
// wait-map bookkeeping.  Two mappings are dropped like the original:
//   * the capture ring mapping (DAT_005d52f0, length DAT_00354e68),
//   * the 4-byte named-stream generation map (g_capture_state / 0x9c4110).
// After munmap both pointers are cleared and the ring counters are reset so a
// later capture session re-creates the files instead of touching stale pages.
void engine_release_capture_mappings() {
  pthread_mutex_lock(&g_capture_mutex);
  if (g_capture_ring_map) {
    munmap(g_capture_ring_map, g_capture_ring_size ? g_capture_ring_size : 4);
    g_capture_ring_map = nullptr;
    g_capture_ring_size = 0;
  }
  if (g_capture_state) {
    munmap(g_capture_state, sizeof(CaptureSharedState));
    g_capture_state = nullptr;
  }
  g_capture_ring_records = 0;
  g_capture_ring_read = 0;
  g_capture_ring_write = 0;
  g_capture_hook_records = 0;
  pthread_mutex_unlock(&g_capture_mutex);
}

// 0x2a6728 - application init.  Resolves the application data directory via
// JNI (getDataDir / getFilesDir), creates the sandbox root
// `<dataDir>/virtual[/<profile>]`, derives the target APK/lib paths
// (`<dataDir>/files/target_apk/<package>/base.apk` and `.../lib`) and returns
// the target package name (DAT_017cae44) as a Java string.

}  // namespace desk
