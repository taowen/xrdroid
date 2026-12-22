// AgentMain JNI methods and dump cache.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

namespace desk {

// ---------------------------------------------------------------------------
// JNI methods: com.sanbuff.virtual.AgentMain
// ---------------------------------------------------------------------------
void dump_cache_store(const char* dump);

void agent_main_nativeRun(JNIEnv* env, jclass, jlong id) {
  long req_id = static_cast<long>(id);
  int code = 0, arg_a = 0, arg_b = 0, arg_c = 0;
  char text[32768] = {};
  pthread_mutex_lock(&g_request_mutex);
  RequestSlot* slot = find_request_locked(req_id);
  if (!slot || (slot->state != 1 && slot->state != 2)) {
    pthread_mutex_unlock(&g_request_mutex);
    return;
  }
  slot->state = 2;
  code = slot->code;
  arg_a = slot->arg_a;
  arg_b = slot->arg_b;
  arg_c = slot->arg_c;
  snprintf(text, sizeof(text), "%s", slot->text ? slot->text : "");
  pthread_mutex_unlock(&g_request_mutex);

  std::string out;
  bool async = false;
  int result_code = 0;
  int result_fd = -1;
  int status = perform_ui_action_ex(env, req_id, code, arg_a, arg_b, text,
                                    &out, &async, arg_c, &result_code,
                                    &result_fd);
  if (async)
    return;
  // 0019d6bc / 0019d2bc: if the waiting request already timed out (state 4)
  // or disappeared, finish_request_by_id refuses the result; release the
  // late shared-memory descriptor instead of leaking it.
  if (finish_request_by_id(req_id, status, result_code, result_fd,
                           out.c_str()) != 0 &&
      result_fd >= 0) {
    close(result_fd);
  }
}

void JNICALL agent_main_nativeJsResult(JNIEnv* env, jclass, jlong id,
                                       jstring value) {
  std::string text;
  if (value)
    text = p_jstring(env, value);
  else
    text = "null";
  // 0x9d8e8: results longer than 0x8000 bytes are handed back through a
  // "vdesk-agent-shm" shared-memory block (24-byte VDAD header) whose fd is
  // stored in the request slot; fall back to the inline string on failure.
  if (text.size() > 0x8000) {
    int fd = create_shared_result(text.data(), text.size(), 0, 0);
    if (fd >= 0) {
      int rc = finish_request_by_id(static_cast<long>(id), 0, 0, fd, nullptr);
      if (rc == 0)
        return;
      close(fd);
    }
  }
  finish_request_by_id(static_cast<long>(id), 0, 0, -1, text.c_str());
}

void JNICALL agent_main_nativeShotResult(JNIEnv* env, jclass, jlong id,
                                         jint code, jstring value) {
  std::string text;
  if (value)
    text = p_jstring(env, value);
  else
    text = code != 0 ? "ERR" : "ok";
  // 0x9da58: only the status (-1 on error, 0 on success) and text are stored;
  // result_code remains 0.
  finish_request_by_id(static_cast<long>(id), code != 0 ? -1 : 0, 0, -1,
                       text.c_str());
}

// ---------------------------------------------------------------------------
// Dump cache (used by the dumps / dumpget / dumpsclear executor commands)
// ---------------------------------------------------------------------------
pthread_mutex_t g_dump_cache_mutex = PTHREAD_MUTEX_INITIALIZER;
std::vector<std::string> g_dump_cache;

namespace {
constexpr int kDumpCacheSlots = 50;
constexpr size_t kDumpMaxEntry = 0x40000;      // 256 KiB per entry
constexpr size_t kDumpMaxTotal = 0x400000;     // 4 MiB total
constexpr int kDumpDefaultChunk = 16000;

struct DumpMeta {
  bool used;
  long long timestamp_ms;
  unsigned snapshot;
  int nodes;
  size_t length;  // recorded byte length; truncated entries keep this as 256 KiB
  char activity[128];
  char summary[256];
};
DumpMeta g_dump_meta[kDumpCacheSlots] = {};
std::string g_dump_slots[kDumpCacheSlots];
size_t g_dump_total = 0;
int g_dump_count = 0;

void dump_cache_sync_view() {
  g_dump_cache.clear();
  for (int i = 0; i < kDumpCacheSlots; ++i) {
    if (g_dump_meta[i].used)
      g_dump_cache.push_back(g_dump_slots[i]);
  }
}

void dump_extract_string(const char* json, const char* key, char* out,
                         size_t out_size) {
  if (out_size == 0)
    return;
  out[0] = '\0';
  if (!json || !key)
    return;
  char pattern[96];
  snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);
  const char* p = strstr(json, pattern);
  if (!p)
    return;
  p += strlen(pattern);
  size_t n = 0;
  while (*p && *p != '"' && n + 1 < out_size) {
    if (*p == '\\' && p[1]) {
      ++p;
    }
    out[n++] = *p++;
  }
  out[n] = '\0';
}

void dump_extract_summary(const char* json, char* out, size_t out_size) {
  if (out_size == 0)
    return;
  out[0] = '\0';
  if (!json)
    return;
  const char* p = json;
  size_t pos = 0;
  int count = 0;
  while ((p = strstr(p, "\"t\":\"")) != nullptr && count < 12 &&
         pos + 32 < out_size) {
    p += 5;
    char piece[64];
    size_t n = 0;
    while (*p && *p != '"' && n < 63) {
      if (*p == '\\' && p[1])
        ++p;
      piece[n++] = *p++;
    }
    piece[n] = '\0';
    if (n != 0) {
      if (pos != 0) {
        out[pos++] = ' ';
        if (pos + 2 < out_size) {
          out[pos++] = '|';
          out[pos++] = ' ';
        } else {
          break;
        }
      }
      size_t take = n < 24 ? n : 24;
      if (pos + take >= out_size)
        take = out_size - pos - 1;
      memcpy(out + pos, piece, take);
      pos += take;
      ++count;
    }
  }
  out[pos] = '\0';
}

int dump_cache_find_slot() {
  for (int i = 0; i < kDumpCacheSlots; ++i) {
    if (!g_dump_meta[i].used)
      return i;
  }
  int victim = 0;
  for (int i = 1; i < kDumpCacheSlots; ++i) {
    if (g_dump_meta[i].timestamp_ms < g_dump_meta[victim].timestamp_ms)
      victim = i;
  }
  return victim;
}

void dump_cache_clear_locked() {
  for (int i = 0; i < kDumpCacheSlots; ++i) {
    g_dump_meta[i] = DumpMeta{};
    g_dump_slots[i].clear();
  }
  g_dump_cache.clear();
  g_dump_total = 0;
  g_dump_count = 0;
}
}  // namespace


void dump_cache_store(const char* dump) {
  if (!dump || !*dump)
    return;
  size_t length = strlen(dump);
  size_t keep = length > kDumpMaxEntry ? kDumpMaxEntry : length;
  unsigned snapshot = 0;
  const char* snap_pos = strstr(dump, "\"snapshot\":");
  if (snap_pos)
    snapshot = static_cast<unsigned>(strtoul(snap_pos + 11, nullptr, 10));
  int nodes = 0;
  const char* scan = dump;
  while ((scan = strstr(scan, "\"i\":")) != nullptr) {
    ++nodes;
    ++scan;
  }
  char activity[128];
  char summary[256];
  dump_extract_string(dump, "activity", activity, sizeof(activity));
  dump_extract_summary(dump, summary, sizeof(summary));

  pthread_mutex_lock(&g_dump_cache_mutex);
  while (g_dump_total + keep > kDumpMaxTotal && g_dump_count > 0) {
    int oldest = -1;
    for (int i = 0; i < kDumpCacheSlots; ++i) {
      if (!g_dump_meta[i].used)
        continue;
      if (oldest < 0 ||
          g_dump_meta[i].timestamp_ms < g_dump_meta[oldest].timestamp_ms)
        oldest = i;
    }
    if (oldest < 0)
      break;
    g_dump_total -= g_dump_meta[oldest].length;
    g_dump_slots[oldest].clear();
    g_dump_meta[oldest] = DumpMeta{};
    --g_dump_count;
  }
  int slot = dump_cache_find_slot();
  if (g_dump_meta[slot].used) {
    g_dump_total -= g_dump_meta[slot].length;
  } else {
    ++g_dump_count;
  }
  g_dump_meta[slot] = DumpMeta{};
  g_dump_slots[slot].assign(dump, keep);
  // FUN_0022fb6c allocates keep+4, copies the truncated prefix and stores a
  // UTF-8 horizontal ellipsis immediately after it while recording `keep` as
  // the entry length.
  if (keep < length)
    g_dump_slots[slot].append("\xE2\x80\xA6", 3);
  g_dump_meta[slot].used = true;
  g_dump_meta[slot].length = keep;
  g_dump_meta[slot].timestamp_ms =
      static_cast<long long>(time(nullptr)) * 1000 + (snapshot % 1000);
  g_dump_meta[slot].snapshot = snapshot;
  g_dump_meta[slot].nodes = nodes;
  snprintf(g_dump_meta[slot].activity, sizeof(g_dump_meta[slot].activity), "%s",
           activity);
  snprintf(g_dump_meta[slot].summary, sizeof(g_dump_meta[slot].summary), "%s",
           summary);
  g_dump_total += keep;
  dump_cache_sync_view();
  pthread_mutex_unlock(&g_dump_cache_mutex);
}

int dump_cache_command(const char* command, char* out, size_t size) {
  if (!out || size < 2)
    return -1;
  out[0] = '\0';
  const char* p = command ? command : "list";
  while (*p == ' ')
    ++p;
  if (strncmp(p, "get", 3) == 0) {
    int index = 0, offset = 0, max_len = kDumpDefaultChunk;
    sscanf(p + 3, "%d %d %d", &index, &offset, &max_len);
    if (max_len < 1 || max_len > kDumpDefaultChunk)
      max_len = kDumpDefaultChunk;
    pthread_mutex_lock(&g_dump_cache_mutex);
    if (index < 0 || index >= kDumpCacheSlots ||
        !g_dump_meta[index].used) {
      pthread_mutex_unlock(&g_dump_cache_mutex);
      return snprintf(out, size,
                    "ERR 没有 index=%d 的缓存（用 dumps 看现有索引）", index);
    }
    const std::string& entry = g_dump_slots[index];
    size_t entry_len = g_dump_meta[index].length;
    if (offset < 0)
      offset = 0;
    if (static_cast<size_t>(offset) >= entry_len) {
      int n = snprintf(out, size, "ERR offset 超出（总长 %zu）", entry_len);
      pthread_mutex_unlock(&g_dump_cache_mutex);
      return n;
    }
    size_t end = static_cast<size_t>(offset) + static_cast<size_t>(max_len);
    if (end > entry_len)
      end = entry_len;
    int header = snprintf(out, size, "len=%zu [%d,%d)\n", entry_len,
                          offset, static_cast<int>(end));
    int avail = static_cast<int>(size) - header - 1;
    if (avail > 0) {
      size_t take = end - static_cast<size_t>(offset);
      if (take > static_cast<size_t>(avail))
        take = static_cast<size_t>(avail);
      memcpy(out + header, entry.data() + offset, take);
      out[header + take] = '\0';
      header += static_cast<int>(take);
    }
    pthread_mutex_unlock(&g_dump_cache_mutex);
    return header;
  }
  if (strncmp(p, "clear", 5) == 0) {
    pthread_mutex_lock(&g_dump_cache_mutex);
    dump_cache_clear_locked();
    pthread_mutex_unlock(&g_dump_cache_mutex);
    return snprintf(out, size, "dumps 已清空");
  }
  int last = 0;
  const char* q = p + 4;
  while (*q == ' ')
    ++q;
  if (*q)
    last = atoi(q);
  pthread_mutex_lock(&g_dump_cache_mutex);
  int order[kDumpCacheSlots];
  int count = 0;
  for (int i = 0; i < kDumpCacheSlots; ++i) {
    if (g_dump_meta[i].used)
      order[count++] = i;
  }
  if (count == 0) {
    pthread_mutex_unlock(&g_dump_cache_mutex);
    return snprintf(out, size,
                    "#dumps 0（还没有 dump 缓存；先 dump/probe 一次）");
  }
  for (int i = 1; i < count; ++i) {
    int cur = order[i];
    int j = i - 1;
    while (j >= 0 &&
           g_dump_meta[order[j]].timestamp_ms > g_dump_meta[cur].timestamp_ms) {
      order[j + 1] = order[j];
      --j;
    }
    order[j + 1] = cur;
  }
  if (last < 1 || last > count)
    last = count;
  int written = snprintf(out, size, "#dumps %d (last %d)\n", count, last);
  if (written < 0)
    written = 0;
  int skip = count - last;
  for (int k = skip; k < count && written < static_cast<int>(size) - 300; ++k) {
    int idx = order[k];
    const DumpMeta& meta = g_dump_meta[idx];
    time_t seconds = static_cast<time_t>(meta.timestamp_ms / 1000);
    struct tm tmv {};
    localtime_r(&seconds, &tmv);
    const char* suffix =
        g_dump_slots[idx].size() > kDumpMaxEntry ||
                meta.length < g_dump_slots[idx].size()
            ? "(截断)"
            : "";
    int n = snprintf(out + written, size - written,
                     "[%d] %02d:%02d:%02d snap=%u activity=%s nodes=%d "
                     "raw=%zuB%s\n    %s\n",
                     idx, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, meta.snapshot,
                     meta.activity, meta.nodes, meta.length, suffix,
                     meta.summary);
    if (n < 0)
      break;
    written += n;
  }
  int tail = snprintf(out + written, size - written,
                      "取原文：dumpget <index> [off] [len]（默认 16000）");
  if (tail > 0)
    written += tail;
  pthread_mutex_unlock(&g_dump_cache_mutex);
  return written;
}

}  // namespace desk
