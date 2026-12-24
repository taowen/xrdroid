// Process environment: cmdline/sandbox paths, role probes and runtime bootstrap.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

#include "xr_guest_paths.h"
#include "xr_guest_dirs.h"

#include <atomic>
#include <string>
#include <string_view>

namespace desk {

// Private-app return stub (seccomp_guard.cpp).  Used from the SIGSYS handler
// to probe per-process marker files without re-entering a trapped syscall.
bool raw_path_exists(const char* path);

// ---------------------------------------------------------------------------
// Small file helpers
// ---------------------------------------------------------------------------
namespace {
char g_self_cmdline[256] = {};
bool g_self_cmdline_cached = false;
// Guest-visible process name used for /proc/<pid>/cmdline in this process.
// Primary process = package name; worker = the mapped guest process name
// (for example com.ss.android.ugc.aweme:push).
char g_process_cmdline[256] = {};

void read_self_cmdline_uncached() {
  if (g_self_cmdline_cached)
    return;
  char buf[256] = {};
  int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return;
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n < 1)
    return;
  buf[n] = '\0';
  snprintf(g_self_cmdline, sizeof(g_self_cmdline), "%s", buf);
  g_self_cmdline_cached = true;
}
}  // namespace

// Capture /proc/self/cmdline before seccomp-BPF path redirection turns
// /proc/*/cmdline into the sandbox .cmdline file.  The configured process
// identity stays valid for later host/stub role checks.
void cache_self_cmdline() { read_self_cmdline_uncached(); }

int read_cmdline_raw(char* buf, size_t size) {
  if (!buf || size < 2)
    return -1;
  if (!g_self_cmdline_cached)
    read_self_cmdline_uncached();
  if (!g_self_cmdline_cached)
    return -1;
  snprintf(buf, size, "%s", g_self_cmdline);
  return 0;
}

bool host_data_root(char* out, size_t size) {
  if (!out || size < 2)
    return false;
  out[0] = '\0';
  if (g_host_data_dir[0]) {
    snprintf(out, size, "%s", g_host_data_dir);
  } else if (g_host_package[0]) {
    snprintf(out, size, "/data/user/%d/%s",
             static_cast<int>(getuid() / 100000), g_host_package);
  } else {
    return false;
  }
  return out[0] != '\0';
}

bool host_files_root(char* out, size_t size) {
  char base[512] = {};
  if (!host_data_root(base, sizeof(base)))
    return false;
  int n = snprintf(out, size, "%s/files", base);
  return n > 0 && static_cast<size_t>(n) < size;
}

bool build_host_data_path(const char* name, char* out, size_t size) {
  if (!name || !*name || !out || size < 2)
    return false;
  char base[512] = {};
  if (!host_data_root(base, sizeof(base)))
    return false;
  int n = snprintf(out, size, "%s/%s", base, name);
  return n > 0 && static_cast<size_t>(n) < size;
}

// 0x250c64 - private host files path.  XRDroid resolves the host app data
// directory from the selected Session instead of assuming com.vdesk.
bool build_private_path(const char* name, char* out, size_t size) {
  if (!name || !*name || !out || size < 0x40)
    return false;
  char base[512] = {};
  if (!host_files_root(base, sizeof(base)))
    return false;
  int n = snprintf(out, size, "%s/%s", base, name);
  return n > 0 && static_cast<size_t>(n) < size;
}

bool (*g_path_filter)(const char*, char*, size_t) = nullptr;
char g_sandbox_root[256] = {};
bool g_sandbox_root_set = false;

const char* sandbox_root() {
  if (!g_sandbox_root_set) {
    g_sandbox_root_set = true;
    const char* from_env = getenv("VDESK_SANDBOX_ROOT");
    if (from_env && *from_env) {
      snprintf(g_sandbox_root, sizeof(g_sandbox_root), "%s", from_env);
    } else if (g_engine_root[0]) {
      // Original rewrite_data_path prefers the resolved engine root
      // (<dataDir>/virtual[/<profile>]); the renderer's .cmdline marker and
      // guest virtual trees live there, not under the host files/virtual
      // fallback.
      snprintf(g_sandbox_root, sizeof(g_sandbox_root), "%s", g_engine_root);
    } else if (g_host_data_dir[0]) {
      snprintf(g_sandbox_root, sizeof(g_sandbox_root), "%s/files/virtual",
               g_host_data_dir);
    } else if (g_host_package[0]) {
      snprintf(g_sandbox_root, sizeof(g_sandbox_root),
               "/data/user/%d/%s/files/virtual",
               static_cast<int>(getuid() / 100000), g_host_package);
    } else {
      snprintf(g_sandbox_root, sizeof(g_sandbox_root),
               "/data/user/%d/files/virtual",
               static_cast<int>(getuid() / 100000));
    }
  }
  return g_sandbox_root;
}

bool write_text_file(const char* path, const char* value) {
  if (!path || !value)
    return false;
  FILE* fp = fopen(path, "w");
  if (!fp)
    return false;
  const bool wrote = fputs(value, fp) >= 0;
  const bool closed = fclose(fp) == 0;
  return wrote && closed;
}

// Publish the guest process identity read by /proc/<pid>/cmdline after the
// seccomp rewriter redirects it.  Each process gets its own marker so a
// worker (com.pkg:push) and the primary process (com.pkg) never observe or
// overwrite each other's identity; libraries such as libalog derive per-process
// file names from /proc/self/cmdline.  The legacy .cmdline file remains as a
// fallback for reads of unrelated host pids.
bool write_cmdline_marker(const char* value) {
  if (!value || !*value || !g_engine_root[0])
    return false;
  char path[760];
  int n = snprintf(path, sizeof(path), "%s/.cmdline.%d", g_engine_root,
                   static_cast<int>(getpid()));
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(path))
    return false;
  const bool own = write_text_file(path, value);
  char legacy[700];
  int m = snprintf(legacy, sizeof(legacy), "%s/.cmdline", g_engine_root);
  if (m > 0 && static_cast<size_t>(m) < sizeof(legacy))
    (void)write_text_file(legacy, value);
  return own;
}

bool engine_set_process_cmdline(const char* value) {
  if (!value || !*value)
    return false;
  snprintf(g_process_cmdline, sizeof(g_process_cmdline), "%s", value);
  return write_cmdline_marker(value);
}

void engine_publish_cmdline_marker(const char* fallback) {
  const char* value = g_process_cmdline[0] ? g_process_cmdline : fallback;
  if (value && *value)
    (void)write_cmdline_marker(value);
}

// XRDroid guest path table.  The launcher maps its private package virtual
// paths (/data/data/<pkg>, /data/user/0/<pkg>, /data/user_de/0/<pkg> and the
// external files/cache/obb roots) onto the host app's private storage.  The
// external /files and /cache subtrees map to the same directories Java's
// XrStubContext.getExternalFilesDir()/getExternalCacheDir() expose.  The
// table is published only after target selection and directory preparation.
namespace {
struct XrGuestMapping {
  char from[256];
  uint16_t from_len;
  char to[768];
  uint16_t to_len;
};
struct XrGuestTable {
  XrGuestMapping items[16];
  int count;
};
// Only the first successful selection publishes. The writer can retry
// after a failed preparation, but never edits a table visible to readers.
XrGuestTable guest_paths{};
std::atomic<bool> guest_paths_ready{false};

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

bool publish_guest_paths(const GuestTarget& target) {
  const auto& layout = target.layout;
  XrGuestTable& table = guest_paths;
  table.count = 0;
  // 0x2ec4e8: fake <pkg> external root maps to the real per-guest external
  // root; the /files and /cache suffixes follow the mapped root.
  std::string external_root = layout.external_files_root;
  constexpr std::string_view kFilesSuffix = "/files";
  if (external_root.size() > kFilesSuffix.size() &&
      external_root.compare(external_root.size() - kFilesSuffix.size(),
                            kFilesSuffix.size(), kFilesSuffix) == 0)
    external_root.resize(external_root.size() - kFilesSuffix.size());
  // Guest code path (/data/app/<pkg>-1/base.apk) maps to the private library
  // folder holding the untouched base.apk (self-signature checks read it).
  std::string code_dir;
  if (!target.host_data.empty() && !layout.package.empty())
    code_dir = target.host_data + "/files/xrdroid/" + layout.package;
  const auto mappings = venture::xr_guest_paths::build_mappings(
      layout.package, layout.data_root, layout.device_root, external_root,
      layout.obb_root, code_dir);
  for (const auto& mapping : mappings)
    add_xr_guest_mapping(table, mapping.from, mapping.to);
  if (table.count == 0)
    throw std::runtime_error("Guest path mapping is empty");
  if (!engine_configure_target(target)) return false;
  guest_paths_ready.store(true, std::memory_order_release);
  return true;
}

// 0x1ec4e8 checks image ownership before resolving an APK entry. XRDroid
// extracts arm64-v8a files directly into the selected library directory.
// Both strings are immutable after guest_paths_ready is published.
static const char* library_entry(std::string_view path, char* out, size_t capacity) {
  const std::string_view image(g_target_apk), directory(g_target_lib);
  constexpr std::string_view prefix = "!/lib/arm64-v8a/";
  if (directory.empty()) return nullptr;
  std::string_view tail;
  if (!image.empty() && path.starts_with(image)) {
    tail = path.substr(image.size());
  } else if (g_target_package[0] && path.starts_with("/data/app/")) {
    // 0x2ec4e8: /data/app/<pkg>-1/base.apk!/lib/arm64-v8a/<leaf> (virtual
    // package path) resolves into the extracted runtime library directory.
    tail = path.substr(10);
    const std::string_view pkg(g_target_package);
    if (!tail.starts_with(pkg)) return nullptr;
    tail.remove_prefix(pkg.size());
    if (tail.starts_with("-1")) tail.remove_prefix(2);
    if (tail.starts_with("/base.apk")) tail.remove_prefix(9);
    else if (tail.starts_with("/.runtime/game.apk")) tail.remove_prefix(19);
    else return nullptr;
  } else {
    return nullptr;
  }
  if (!tail.starts_with(prefix)) return nullptr;
  tail.remove_prefix(prefix.size());
  if (tail.size() <= 3 || !tail.ends_with(".so") || tail.find('/') != tail.npos ||
      directory.size() + tail.size() + 2 > capacity) return nullptr;
  memcpy(out, directory.data(), directory.size());
  out[directory.size()] = '/';
  memcpy(out + directory.size() + 1, tail.data(), tail.size());
  out[directory.size() + 1 + tail.size()] = 0;
  return out;
}

// 0x2ec31c: exact-path redirects (gpu cpu sysfs nodes -> devcfg/fp_cpu_*).
// Written once during profile application; read from the seccomp trap
// handler, so publication uses an atomic count instead of a mutex.
namespace {
struct RedirectPath {
  char from[0x80];
  char to[0x100];
};
RedirectPath g_redirect_paths[8] = {};
std::atomic<int> g_redirect_count{0};
}  // namespace

void register_redirect_path(const char* from, const char* to) {
  if (!from || !to || from[0] != '/')
    return;
  if (strlen(from) >= sizeof(RedirectPath::from) ||
      strlen(to) >= sizeof(RedirectPath::to))
    return;
  const int count = g_redirect_count.load(std::memory_order_acquire);
  for (int i = 0; i < count; ++i) {
    if (strcmp(g_redirect_paths[i].from, from) == 0) {
      snprintf(g_redirect_paths[i].to, sizeof(g_redirect_paths[i].to), "%s", to);
      return;
    }
  }
  if (count < 8) {
    auto& entry = g_redirect_paths[count];
    snprintf(entry.from, sizeof(entry.from), "%s", from);
    snprintf(entry.to, sizeof(entry.to), "%s", to);
    g_redirect_count.store(count + 1, std::memory_order_release);
  }
}

const char* rewrite_data_path(const char* path, char* out, size_t out_size, bool read_library) {
  if (!path || !out || out_size < 2)
    return nullptr;
  int n = -1;

  // Exact redirects registered by the profile chain (sysfs cpu nodes).
  {
    const int count = g_redirect_count.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i) {
      if (strcmp(g_redirect_paths[i].from, path) == 0) {
        n = snprintf(out, out_size, "%s", g_redirect_paths[i].to);
        return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
      }
    }
  }

  // XRDroid guest package mappings take priority over the original generic
  // sandbox-root mapping below.
  // TSYNC is active during Framework bootstrap, before there is a
  // guest namespace. Do not cache a fallback root or redirect host I/O.
  if (!guest_paths_ready.load(std::memory_order_acquire)) return nullptr;
  if (read_library) {
    if (const char* entry = library_entry(path, out, out_size)) return entry;
  }
  {
    const XrGuestTable& table = guest_paths;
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

  // The host application's own private storage is never virtualized: the
  // host APK's runtime image (including .runtime/lib) and host files live
  // under /data/user/0/<host> (or /data/data/<host>).  Leave those syscalls
  // untouched so the linker and framework can open the host package's files.
  if (g_host_package[0]) {
    static const char* const kHostPrefixes[] = {"/data/data/", "/data/user/0/",
                                                "/data/user_de/0/"};
    const size_t pkg_len = strlen(g_host_package);
    for (const char* prefix : kHostPrefixes) {
      const size_t plen = strlen(prefix);
      if (strncmp(path, prefix, plen) == 0 &&
          strncmp(path + plen, g_host_package, pkg_len) == 0 &&
          (path[plen + pkg_len] == '\0' || path[plen + pkg_len] == '/'))
        return nullptr;
    }
  }

  // Never reinterpret an unrelated APK suffix as an absolute filesystem path.
  if (strstr(path, ".apk!")) return nullptr;

  if (strcmp(path, "/dev/socket/adbd") == 0) {
    n = snprintf(out, out_size, "/dev/null/adbd");
    return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
  }

  if (strncmp(path, "/proc/", 6) == 0 && strstr(path, "/cmdline")) {
    const char* rest = path + 6;
    int pid = 0;
    bool numeric = false;
    if (strcmp(rest, "self/cmdline") == 0 ||
        strcmp(rest, "thread-self/cmdline") == 0) {
      pid = static_cast<int>(getpid());
      numeric = true;
    } else {
      const char* p = rest;
      while (*p >= '0' && *p <= '9') {
        pid = pid * 10 + (*p - '0');
        if (pid > 100000000) {
          pid = 0;
          break;
        }
        ++p;
      }
      if (pid > 0 && strcmp(p, "/cmdline") == 0)
        numeric = true;
    }
    const int self = static_cast<int>(getpid());
    if (numeric && pid == self) {
      n = snprintf(out, out_size, "%s/.cmdline.%d", sandbox_root(), pid);
      return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
    }
    if (numeric) {
      char candidate[800];
      int c = snprintf(candidate, sizeof(candidate), "%s/.cmdline.%d",
                       sandbox_root(), pid);
      if (c > 0 && static_cast<size_t>(c) < sizeof(candidate)) {
        bool exists = false;
        exists = raw_path_exists(candidate);
        if (exists) {
          n = snprintf(out, out_size, "%s", candidate);
          return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
        }
      }
    }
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

namespace {
struct StubProcess {
  const char* role;
  int slot;
};

// Keep library dispatch and pool ownership distinct. The base component
// uses the native stub dispatcher but never leases numbered Activity slot 1.
constexpr StubProcess classify_process(std::string_view name) {
  const auto colon = name.find(':');
  if (colon == name.npos || !colon) return {"host", -1};
  const auto suffix = name.substr(colon);
  if (suffix == ":stub1") return {"stub", -1};
  if (suffix.size() == 5 && suffix.substr(0, 4) == ":wvr" &&
      suffix[4] >= '0' && suffix[4] <= '3') return {"wvr", -1};
  if (suffix.size() != 9 && suffix.size() != 10) return {"host", -1};
  const auto number = suffix.substr(8);
  const int slot = number == "10" ? 10 :
      number.size() == 1 && number[0] >= '1' && number[0] <= '9' ? number[0] - '0' : -1;
  if (slot > 0) {
    const auto prefix = suffix.substr(0, 8);
    if (prefix == ":actstub") return {"act", slot};
    if (prefix == ":svcstub") return {"svc", slot};
    if (prefix == ":rcvstub") return {"rcv", slot};
  }
  return {"host", -1};
}

const StubProcess& stub_process() {
  static const StubProcess process = [] {
    char cmd[256] = {};
    if (read_cmdline_raw(cmd, sizeof(cmd)) != 0) return StubProcess{"host", -1};
    return classify_process(cmd);
  }();
  return process;
}
}  // namespace

int parse_stub_pid_from_cmdline() {
  return stub_process().slot;
}

const char* stub_role_from_cmdline() {
  return stub_process().role;
}

// ===========================================================================
// Process role / runtime bootstrap (libnative 0x1a5ffc..0x23bbd8)
// ===========================================================================

// 0x2a5ffc - cached: true in the host application's main process.
int is_host_process() {
  static int cached = -1;
  if (cached < 0) {
    char buf[256] = {};
    if (read_cmdline_raw(buf, sizeof(buf)) != 0)
      cached = 0;
    else if (g_host_package[0])
      cached = strcmp(buf, g_host_package) == 0 ? 1 : 0;
    else
      cached = strchr(buf, ':') == nullptr ? 1 : 0;
  }
  return cached;
}

int host_probe() {
  return strcmp(stub_role_from_cmdline(), "wvr") == 0;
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
  char path[600];
  if (!build_private_path("diag/crashcap.until", path, sizeof(path)))
    return;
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
  return rewrite_data_path(path, out, out_size, false) != nullptr;
}


}  // namespace desk
