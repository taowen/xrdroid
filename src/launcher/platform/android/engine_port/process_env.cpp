// Process environment: cmdline/sandbox paths, role probes and runtime bootstrap.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

#include <atomic>
#include <mutex>
#include <string>

namespace desk {

// ---------------------------------------------------------------------------
// Small file helpers
// ---------------------------------------------------------------------------
int read_cmdline_raw(char* buf, size_t size) {
  if (!buf || size < 2)
    return -1;
  int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return -1;
  ssize_t n = read(fd, buf, size - 1);
  close(fd);
  if (n < 1)
    return -1;
  buf[n] = '\0';
  return 0;
}

// 0x250c64 - "/data/user/<uid/100000>/com.vdesk/files/<name>"
bool build_private_path(const char* name, char* out, size_t size) {
  if (!name || !*name || !out || size < 0x40)
    return false;
  int n = snprintf(out, size, "/data/user/%d/com.vdesk/files/%s",
                   static_cast<int>(getuid() / 100000), name);
  return n > 0 && static_cast<size_t>(n) < size;
}

bool (*g_path_filter)(const char*, char*, size_t) = nullptr;
char g_sandbox_root[256] = {};
bool g_sandbox_root_set = false;

const char* sandbox_root() {
  if (!g_sandbox_root_set) {
    g_sandbox_root_set = true;
    const char* from_env = getenv("VDESK_SANDBOX_ROOT");
    if (from_env && *from_env)
      snprintf(g_sandbox_root, sizeof(g_sandbox_root), "%s", from_env);
    else
      snprintf(g_sandbox_root, sizeof(g_sandbox_root),
               "/data/user/%d/com.vdesk/files/virtual",
               static_cast<int>(getuid() / 100000));
  }
  return g_sandbox_root;
}

// XRDroid guest path table.  The launcher maps its private package virtual
// paths (/data/data/<pkg>, /data/user/0/<pkg>, /data/user_de/0/<pkg> and the
// external data/obb roots) onto the host app's private storage.  The table is
// published with a release store before the seccomp filters are armed and is
// only read with an acquire load from the SIGSYS handler.
namespace {
struct XrGuestMapping {
  char from[256];
  uint16_t from_len;
  char to[768];
  uint16_t to_len;
};
struct XrGuestTable {
  XrGuestMapping items[8];
  int count;
};
XrGuestTable g_xr_guest_tables[2] = {};
std::atomic<int> g_xr_guest_index{-1};
int g_xr_guest_writer = 0;

void add_xr_guest_mapping(XrGuestTable& table, const std::string& from,
                          const std::string& to) {
  if (from.empty() || to.empty())
    return;
  if (from.size() >= sizeof(XrGuestMapping::from) ||
      to.size() >= sizeof(XrGuestMapping::to))
    throw std::runtime_error("Guest path mapping exceeds buffer");
  if (table.count >= static_cast<int>(std::size(table.items)))
    throw std::runtime_error("Too many guest path mappings");
  auto& item = table.items[table.count++];
  memcpy(item.from, from.data(), from.size());
  item.from[from.size()] = '\0';
  item.from_len = static_cast<uint16_t>(from.size());
  memcpy(item.to, to.data(), to.size());
  item.to[to.size()] = '\0';
  item.to_len = static_cast<uint16_t>(to.size());
}
}  // namespace

std::mutex g_xr_guest_mutex;

bool configure_guest_paths(const char* package, const char* data,
                           const char* device_data, const char* external,
                           const char* obb) {
  std::lock_guard<std::mutex> lock(g_xr_guest_mutex);
  if (!package || !*package || !data || !*data)
    throw std::runtime_error("Guest path mapping requires package and data root");
  const int slot = (g_xr_guest_writer + 1) % 2;
  XrGuestTable& table = g_xr_guest_tables[slot];
  table.count = 0;
  const std::string pkg(package);
  add_xr_guest_mapping(table, "/data/data/" + pkg, data);
  add_xr_guest_mapping(table, "/data/user/0/" + pkg, data);
  if (device_data && *device_data)
    add_xr_guest_mapping(table, "/data/user_de/0/" + pkg, device_data);
  if (external && *external) {
    add_xr_guest_mapping(table, "/storage/emulated/0/Android/data/" + pkg, external);
    add_xr_guest_mapping(table, "/sdcard/Android/data/" + pkg, external);
  }
  if (obb && *obb) {
    add_xr_guest_mapping(table, "/storage/emulated/0/Android/obb/" + pkg, obb);
    add_xr_guest_mapping(table, "/sdcard/Android/obb/" + pkg, obb);
  }
  if (table.count == 0)
    throw std::runtime_error("Guest path mapping is empty");
  g_xr_guest_writer = slot;
  g_xr_guest_index.store(slot, std::memory_order_release);
  return true;
}

// Path rewriter at 0x2ec4e8.  It covers the stable
// mappings used by the virtual process: Chromium ".apk!/..." splits, the
// adbd socket alias, and /proc/*/cmdline -> <root>/.cmdline.
const char* rewrite_data_path(const char* path, char* out, size_t out_size) {
  if (!path || !out || out_size < 2)
    return nullptr;
  int n = -1;

  // XRDroid guest package mappings take priority over the original generic
  // sandbox-root mapping below.
  const int guest_slot = g_xr_guest_index.load(std::memory_order_acquire);
  if (guest_slot >= 0) {
    const XrGuestTable& table = g_xr_guest_tables[guest_slot];
    const size_t length = strlen(path);
    for (int i = 0; i < table.count; ++i) {
      const XrGuestMapping& m = table.items[i];
      if (length < m.from_len || memcmp(path, m.from, m.from_len) != 0)
        continue;
      if (length != m.from_len && path[m.from_len] != '/')
        continue;
      const size_t suffix = length - m.from_len;
      if (static_cast<size_t>(m.to_len) + suffix + 1 > out_size)
        return nullptr;
      memcpy(out, m.to, m.to_len);
      memcpy(out + m.to_len, path + m.from_len, suffix);
      out[m.to_len + suffix] = '\0';
      return out;
    }
  }

  const char* bang = strstr(path, ".apk!");
  if (bang) {
    const char* rest = bang + 5;  // points at "!" or "/"
    if (*rest == '!')
      ++rest;
    if (strncmp(rest, "/lib/", 5) == 0) {
      // <pkg>/lib/<abi>/<lib>.so is served from the sandbox root.
      n = snprintf(out, out_size, "%s%s", sandbox_root(), rest + 4);
    } else if (strncmp(rest, "/data/", 6) == 0 ||
               strncmp(rest, "/storage/", 9) == 0 ||
               strncmp(rest, "/sdcard/", 8) == 0) {
      n = snprintf(out, out_size, "%s", rest);
    } else {
      const char* rel = (*rest == '/') ? rest + 1 : rest;
      n = snprintf(out, out_size, "%s/%s", sandbox_root(), rel);
    }
    if (n < 1 || static_cast<size_t>(n) >= out_size)
      return nullptr;
    return out;
  }

  if (strcmp(path, "/dev/socket/adbd") == 0) {
    n = snprintf(out, out_size, "/dev/null/adbd");
    return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
  }

  if (strncmp(path, "/proc/", 6) == 0 && strstr(path, "/cmdline")) {
    n = snprintf(out, out_size, "%s/.cmdline", sandbox_root());
    return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
  }

  static const char* const kDataPrefixes[] = {"/data/user/0/", "/data/data/"};
  for (const char* prefix : kDataPrefixes) {
    size_t plen = strlen(prefix);
    if (strncmp(path, prefix, plen) == 0) {
      n = snprintf(out, out_size, "%s/%s", sandbox_root(), path + plen);
      return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
    }
  }
  return nullptr;
}

// ---------------------------------------------------------------------------
// Stub registry / compat state (0x145ef60..0x145ef7c)
// ---------------------------------------------------------------------------
int g_stub_registry_enabled = 0;  // 0x145efc0
int g_compat_initialized = 0;     // 0x145ef68
int g_compat_capture_enabled = 0; // 0x145ef64
int g_compat_api_level = 0;       // 0x145ef6c
int g_compat_version = 0;         // 0x145ef70
int g_compat_extra[4] = {};       // 0x145ef74..0x145ef7c

// ---------------------------------------------------------------------------
// Property bridge stub process state
// ---------------------------------------------------------------------------
int g_stub_pid = -2;
char g_stub_role[8] = {};
int g_property_bridge_connected = 0;  // DAT_017c747c
int g_property_bridge_pid = 0;        // DAT_017c7480

int parse_stub_pid_from_cmdline() {
  char cmd[256] = {};
  if (read_cmdline_raw(cmd, sizeof(cmd)) != 0)
    return -1;
  const char* marks[] = {":svcstub", ":rcvstub", ":actstub"};
  for (const char* mark : marks) {
    const char* p = strstr(cmd, mark);
    if (!p)
      continue;
    p += strlen(mark);
    int value = 0;
    while (*p >= '0' && *p <= '9') {
      value = value * 10 + (*p - '0');
      ++p;
    }
    return value;
  }
  return -1;
}

const char* stub_role_from_cmdline() {
  char cmd[256] = {};
  if (read_cmdline_raw(cmd, sizeof(cmd)) != 0)
    return "svc";
  if (strstr(cmd, ":actstub"))
    return "act";
  if (strstr(cmd, ":rcvstub"))
    return "rcv";
  return "svc";
}


// ===========================================================================
// Process role / runtime bootstrap (libnative 0x1a5ffc..0x23bbd8)
// ===========================================================================

// 0x2a5ffc - cached: true when argv[0] is "com.vdesk".
int is_host_process() {
  static int cached = -1;
  if (cached < 0) {
    char buf[256] = {};
    if (read_cmdline_raw(buf, sizeof(buf)) != 0)
      cached = 0;
    else
      cached = strcmp(buf, "com.vdesk") == 0 ? 1 : 0;
  }
  return cached;
}

// 0x2a6140 -> 0x2a6198 - cached: true when the process name carries ":wvr".
int host_probe() {
  static int cached = -1;
  if (cached < 0) {
    char buf[256] = {};
    if (read_cmdline_raw(buf, sizeof(buf)) != 0)
      cached = 0;
    else
      cached = strstr(buf, ":wvr") != nullptr ? 1 : 0;
  }
  return cached;
}

namespace {
void arm_crash_capture(int enabled) {
  (void)enabled;  // diag crash-capture lease marker; handled by DiagCrash.
}
}  // namespace

// 0x33bbd8 - honour the diag/crashcap.until lease in the virtual process.
void init_runtime() {
  static bool done = false;
  if (done)
    return;
  done = true;
  if (is_host_process() != 0 || host_probe() != 0)
    return;
  char path[256];
  snprintf(path, sizeof(path), "/data/user/%d/com.vdesk/files/diag/crashcap.until",
           static_cast<int>(getuid() / 100000));
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return;
  char buf[32] = {};
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n < 1)
    return;
  buf[n] = '\0';
  long long until = atoll(buf);
  struct timespec now {};
  clock_gettime(CLOCK_REALTIME, &now);
  if (now.tv_sec < until)
    arm_crash_capture(1);
}

// 0x288ea8 - pool IPC endpoint negotiation (helper daemon side).
void init_runtime_second() {
  g_stub_pid = -2;  // force the property bridge to recompute the stub pid
}

// 0x333b94 - 0 selects the PLT-hook engine ("debug.vdesk.engine" = p*),
// otherwise the default seccomp-bpf redirection engine.
int engine_select() {
  char value[PROP_VALUE_MAX] = {};
  int len = __system_property_get("debug.vdesk.engine", value);
  if (len < 1)
    return 1;
  if (value[0] == 'p' || value[0] == 'P')
    return 0;
  return 1;
}

// 0x2a8114 - register_path_filter stores the callback used by the engine.
void register_path_filter(bool (*filter)(const char*, char*, size_t)) {
  g_path_filter = filter;
}

// 0x17ce38 - accepts "/data/" paths and rewrites them through 0x2ec4e8.
bool data_path_filter(const char* path, char* out, size_t out_size) {
  if (!path || strncmp(path, "/data/", 6) != 0)
    return false;
  return rewrite_data_path(path, out, out_size) != nullptr;
}


}  // namespace desk
