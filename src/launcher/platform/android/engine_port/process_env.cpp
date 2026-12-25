// Process environment: cmdline/sandbox paths, role probes and runtime bootstrap.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

#include "xr_guest_paths.h"
#include "xr_guest_dirs.h"
#include "service/process_slots.h"

#include <android/log.h>

#include <atomic>
#include <new>
#include <cerrno>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <string_view>

namespace desk {

// ---------------------------------------------------------------------------
// Per-process virtual identity and /proc virtualization (libnative 0x23abb4)
// ---------------------------------------------------------------------------
namespace {
struct VirtualRoots {
  char data[700] = {};
  char device[700] = {};
  char external[700] = {};
  char code[700] = {};
};
VirtualRoots g_roots{};
std::atomic<bool> g_identity_ready{false};
std::atomic<bool> g_identity_initializing{false};
}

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
             static_cast<int>(real_uid() / 100000), g_host_package);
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
               static_cast<int>(real_uid() / 100000), g_host_package);
    } else {
      snprintf(g_sandbox_root, sizeof(g_sandbox_root),
               "/data/user/%d/files/virtual",
               static_cast<int>(real_uid() / 100000));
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


namespace {
long raw_open(const char* path, int flags, int mode = 0) {
  return raw_syscall(SYS_openat, AT_FDCWD, reinterpret_cast<long>(path),
                     flags, mode, 0, 0);
}

bool raw_write_all(long fd, const char* data, size_t size) {
  size_t done = 0;
  while (done < size) {
    long n = raw_syscall(SYS_write, fd, reinterpret_cast<long>(data + done),
                         static_cast<long>(size - done), 0, 0, 0);
    if (n <= 0) return false;
    done += static_cast<size_t>(n);
  }
  return true;
}

bool raw_close(long fd) {
  return raw_syscall(SYS_close, fd, 0, 0, 0, 0, 0) == 0;
}

bool raw_write_atomic(const char* path, const char* data, size_t size) {
  char tmp[760];
  int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(tmp)) return false;
  long fd = raw_open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  bool ok = raw_write_all(fd, data, size);
  ok = raw_close(fd) && ok;
  if (!ok) { raw_syscall(SYS_unlinkat, AT_FDCWD, reinterpret_cast<long>(tmp), 0, 0, 0, 0); return false; }
  long rc = raw_syscall(SYS_renameat, AT_FDCWD, reinterpret_cast<long>(tmp),
                        AT_FDCWD, reinterpret_cast<long>(path), 0, 0);
  if (rc != 0) {
    raw_syscall(SYS_unlinkat, AT_FDCWD, reinterpret_cast<long>(tmp), 0, 0, 0, 0);
    return false;
  }
  return true;
}

void guest_data_root(char* out, size_t size) {
  if (g_engine_root[0] && g_target_package[0])
    snprintf(out, size, "%s/%s", g_engine_root, g_target_package);
  else if (g_roots.data[0])
    snprintf(out, size, "%s", g_roots.data);
  else
    out[0] = '\0';
}

void guest_temp_dir(char* out, size_t size) {
  char root[700];
  guest_data_root(root, sizeof(root));
  if (!root[0]) { out[0] = '\0'; return; }
  snprintf(out, size, "%s/f_tmp_f", root);
}

bool replace_prefix(const char* path, const char* prefix, const char* replacement,
                    char* out, size_t out_size) {
  if (!path || !prefix || !*prefix) return false;
  const size_t plen = strlen(prefix);
  if (strncmp(path, prefix, plen) != 0) return false;
  if (path[plen] != '\0' && path[plen] != '/' && path[plen] != ' ' && path[plen] != ':')
    return false;
  snprintf(out, out_size, "%s%s", replacement, path + plen);
  return true;
}

}  // namespace

void guest_temp_root(char* out, size_t size) { guest_temp_dir(out, size); }

const char* virtualize_host_path(const char* path, char* out, size_t out_size) {
  if (!path || !out || out_size < 2) return nullptr;
  out[0] = '\0';
  char pkg_base[320], pkg_lib[320], pkg_data[640];
  snprintf(pkg_base, sizeof(pkg_base), "/data/app/%s-1/base.apk", g_target_package);
  snprintf(pkg_lib, sizeof(pkg_lib), "/data/app/%s-1/lib", g_target_package);
  snprintf(pkg_data, sizeof(pkg_data), "/data/data/%s", g_target_package);
  char host_data[720];
  snprintf(host_data, sizeof(host_data), "%s", g_host_data_dir[0] ? g_host_data_dir : g_data_dir);
  // Most specific (guest image and code directory) first.
  if (g_target_apk[0] && replace_prefix(path, g_target_apk, pkg_base, out, out_size)) return out;
  if (g_target_lib[0] && replace_prefix(path, g_target_lib, pkg_lib, out, out_size)) return out;
  if (g_roots.code[0]) {
    const size_t clen = strlen(g_roots.code);
    if (strncmp(path, g_roots.code, clen) == 0 &&
        (path[clen] == '\0' || path[clen] == '/')) {
      char app_dir[320];
      snprintf(app_dir, sizeof(app_dir), "/data/app/%s-1", g_target_package);
      snprintf(out, out_size, "%s%s", app_dir, path + clen);
      return out;
    }
  }
  if (g_roots.data[0] && replace_prefix(path, g_roots.data, pkg_data, out, out_size)) return out;
  if (g_roots.device[0]) {
    char device_dir[640];
    snprintf(device_dir, sizeof(device_dir), "/data/user_de/0/%s", g_target_package);
    if (replace_prefix(path, g_roots.device, device_dir, out, out_size)) return out;
  }
  if (g_roots.external[0]) {
    char external_dir[640];
    snprintf(external_dir, sizeof(external_dir), "/storage/emulated/0/Android/data/%s",
             g_target_package);
    if (replace_prefix(path, g_roots.external, external_dir, out, out_size)) return out;
  }
  if (host_data[0] && replace_prefix(path, host_data, pkg_data, out, out_size)) return out;
  if (g_host_package[0]) {
    char host_link[640];
    snprintf(host_link, sizeof(host_link), "/data/data/%s", g_host_package);
    if (replace_prefix(path, host_link, pkg_data, out, out_size)) return out;
    snprintf(host_link, sizeof(host_link), "/data/user/0/%s", g_host_package);
    if (replace_prefix(path, host_link, pkg_data, out, out_size)) return out;
    // Hide the host package's installed APK and library directory.
    if (strncmp(path, "/data/app/", 10) == 0 && strstr(path, g_host_package)) {
      if (strstr(path, "/lib/")) {
        const char* leaf = strrchr(path, '/');
        snprintf(out, out_size, "/data/app/%s-1/lib/arm64-v8a%s",
                 g_target_package, leaf ? leaf : "/lib.so");
      } else {
        snprintf(out, out_size, "%s", pkg_base);
      }
      return out;
    }
  }
  return nullptr;
}

bool virtual_identity_active() {
  return g_identity_ready.load(std::memory_order_acquire);
}

bool init_process_identity() {
  if (g_identity_ready.load(std::memory_order_acquire)) return true;
  if (!g_target_package[0] || !g_engine_root[0]) return false;
  bool expected = false;
  if (!g_identity_initializing.compare_exchange_strong(expected, true)) return true;
  const int pid = static_cast<int>(getpid());
  const int uid = pid % 1000 + 99000;
  set_virtual_uid(uid);
  set_virtual_gid(uid);
  char temp[720];
  guest_temp_dir(temp, sizeof(temp));
  if (!temp[0]) { g_identity_initializing.store(false); return false; }
  mkdir(temp, 0770);

  // 0x23b148: copy /proc/self/status and rewrite Name/Uid/Gid.
  long fd = raw_open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  if (fd >= 0) {
    char in[16384];
    size_t used_in = 0;
    while (used_in + 1 < sizeof(in)) {
      long n = raw_syscall(SYS_read, fd, reinterpret_cast<long>(in + used_in),
                           static_cast<long>(sizeof(in) - 1 - used_in), 0, 0, 0);
      if (n <= 0) break;
      used_in += static_cast<size_t>(n);
    }
    raw_close(fd);
    in[used_in] = '\0';
    char out[20480];
    size_t used_out = 0;
    const char* line = in;
    while (line && *line) {
      const char* nl = strchr(line, '\n');
      const size_t len = nl ? static_cast<size_t>(nl - line + 1) : strlen(line);
      char buf[512];
      if (len >= 4 && strncmp(line, "Uid:", 4) == 0) {
        int n = snprintf(buf, sizeof(buf), "Uid:\t%d\t%d\t%d\t%d\n", uid, uid, uid, uid);
        if (n > 0 && used_out + static_cast<size_t>(n) < sizeof(out)) {
          memcpy(out + used_out, buf, static_cast<size_t>(n));
          used_out += static_cast<size_t>(n);
        }
      } else if (len >= 4 && strncmp(line, "Gid:", 4) == 0) {
        int n = snprintf(buf, sizeof(buf), "Gid:\t%d\t%d\t%d\t%d\n", uid, uid, uid, uid);
        if (n > 0 && used_out + static_cast<size_t>(n) < sizeof(out)) {
          memcpy(out + used_out, buf, static_cast<size_t>(n));
          used_out += static_cast<size_t>(n);
        }
      } else if (len >= 5 && strncmp(line, "Name:", 5) == 0) {
        int n = snprintf(buf, sizeof(buf), "Name:\t%s\n", g_target_package);
        if (n > 0 && used_out + static_cast<size_t>(n) < sizeof(out)) {
          memcpy(out + used_out, buf, static_cast<size_t>(n));
          used_out += static_cast<size_t>(n);
        }
      } else if (used_out + len < sizeof(out)) {
        memcpy(out + used_out, line, len);
        used_out += len;
      }
      if (!nl) break;
      line = nl + 1;
    }
    char status_path[760];
    snprintf(status_path, sizeof(status_path), "%s/.status.%d", temp, pid);
    raw_write_atomic(status_path, out, used_out);
  }

  // 0x23aae0: write the per-process attr/current marker.
  char attr_path[760];
  snprintf(attr_path, sizeof(attr_path), "%s/.attr.%d.current", temp, pid);
  register_selinux_context_path(attr_path);

  g_identity_ready.store(true, std::memory_order_release);
  g_identity_initializing.store(false);
  return true;
}

bool refresh_virtual_maps() {
  static char in[2 * 1024 * 1024];
  static char out[4 * 1024 * 1024];
  static int busy = 0;
  if (__sync_lock_test_and_set(&busy, 1)) return false;
  bool ok = false;
  long fd = raw_open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd >= 0) {
    size_t used_in = 0;
    while (used_in + 1 < sizeof(in)) {
      long n = raw_syscall(SYS_read, fd, reinterpret_cast<long>(in + used_in),
                           static_cast<long>(sizeof(in) - 1 - used_in), 0, 0, 0);
      if (n <= 0) break;
      used_in += static_cast<size_t>(n);
    }
    raw_close(fd);
    in[used_in] = '\0';
    size_t used_out = 0;
    const char* line = in;
    while (line && *line) {
      const char* nl = strchr(line, '\n');
      const size_t len = nl ? static_cast<size_t>(nl - line) : strlen(line);
      char line_copy[2048];
      const size_t copy_len = len < sizeof(line_copy) - 1 ? len : sizeof(line_copy) - 1;
      memcpy(line_copy, line, copy_len);
      line_copy[copy_len] = '\0';
      // Locate the path field: five whitespace-separated columns precede it.
      const char* p = line_copy;
      const char* endp = line_copy + copy_len;
      int field = 0;
      while (p < endp && field < 5) {
        while (p < endp && (*p == ' ' || *p == '\t')) ++p;
        while (p < endp && *p != ' ' && *p != '\t') ++p;
        ++field;
      }
      while (p < endp && (*p == ' ' || *p == '\t')) ++p;
      const size_t prefix_len = static_cast<size_t>(p - line_copy);
      char mapped_path[1024];
      const char* chosen = nullptr;
      if (p < endp && *p == '/') {
        char path_buf[1024];
        size_t p_len = static_cast<size_t>(endp - p);
        if (p_len >= sizeof(path_buf)) p_len = sizeof(path_buf) - 1;
        memcpy(path_buf, p, p_len);
        path_buf[p_len] = '\0';
        // 0x239a68: guest archive/code entries map to /data/app/<pkg>-1/,
        // host package entries (and engine libs) are hidden behind host
        // cache / system lib64 paths.
        char archive_root[760], archive_alias[760];
        snprintf(archive_root, sizeof(archive_root), "%s/files/xrdroid/%s",
                 g_data_dir, g_target_package);
        archive_alias[0] = '\0';
        if (strncmp(archive_root, "/data/user/0/", 13) == 0)
          snprintf(archive_alias, sizeof(archive_alias), "/data/data/%s", archive_root + 13);
        else if (strncmp(archive_root, "/data/data/", 11) == 0)
          snprintf(archive_alias, sizeof(archive_alias), "/data/user/0/%s", archive_root + 11);
        const char* app_prefix = nullptr;
        if (g_roots.code[0] && strncmp(path_buf, g_roots.code, strlen(g_roots.code)) == 0 &&
            (path_buf[strlen(g_roots.code)] == '\0' || path_buf[strlen(g_roots.code)] == '/'))
          app_prefix = g_roots.code;
        const char* roots[2] = {archive_root, archive_alias};
        for (const char* r : roots) {
          if (app_prefix || !r[0]) continue;
          const size_t rl = strlen(r);
          if (strncmp(path_buf, r, rl) == 0 &&
              (path_buf[rl] == '\0' || path_buf[rl] == '/'))
            app_prefix = r;
        }
        if (app_prefix) {
          const char* tail = path_buf + strlen(app_prefix);
          // .runtime/game.apk is the private runtime image of base.apk.
          if (strncmp(tail, "/.runtime/game.apk", 18) == 0 ||
              strncmp(tail, "/game.apk", 9) == 0 || strcmp(tail, "") == 0)
            tail = "/base.apk";
          snprintf(mapped_path, sizeof(mapped_path), "/data/app/%s-1%s",
                   g_target_package, tail);
          chosen = mapped_path;
        } else if (g_host_package[0] &&
                   (strstr(line_copy, g_host_package) || strstr(line_copy, "libfrida-gadget") ||
                    strstr(line_copy, "libnative.so"))) {
          const char* base = strrchr(path_buf, '/');
          base = base ? base + 1 : path_buf;
          if (strstr(line_copy, ".so") || strstr(line_copy, "libfrida-gadget") ||
              strstr(line_copy, "libnative.so"))
            snprintf(mapped_path, sizeof(mapped_path), "/system/lib64/%s", base);
          else
            snprintf(mapped_path, sizeof(mapped_path), "/data/user/0/%s/cache/%s",
                     g_target_package, base);
          chosen = mapped_path;
        } else {
          chosen = path_buf;
        }
      }
      if (chosen) {
        const size_t chosen_len = strlen(chosen);
        if (used_out + prefix_len + chosen_len + 2 < sizeof(out)) {
          memcpy(out + used_out, line_copy, prefix_len);
          used_out += prefix_len;
          memcpy(out + used_out, chosen, chosen_len);
          used_out += chosen_len;
        }
      } else if (used_out + copy_len + 2 < sizeof(out)) {
        memcpy(out + used_out, line_copy, copy_len);
        used_out += copy_len;
      }
      if (used_out + 1 < sizeof(out)) out[used_out++] = '\n';
      if (!nl) break;
      line = nl + 1;
    }
    char temp[720], path[760];
    guest_temp_dir(temp, sizeof(temp));
    if (temp[0]) {
      snprintf(path, sizeof(path), "%s/.maps.%d", temp, static_cast<int>(getpid()));
      ok = raw_write_atomic(path, out, used_out);
    }
  }
  __sync_lock_release(&busy);
  return ok;
}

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
  if (!layout.package.empty()) {
    const std::string app_dir = "/data/app/" + layout.package;
    // 0x2ed47c: the guest code path base.apk resolves to the real selected
    // image (which may live at an arbitrary host path). Keep this exact entry
    // ahead of the directory prefix below so class loading opens the image.
    if (!target.apk.empty()) {
      add_xr_guest_mapping(table, app_dir + "-1/base.apk", target.apk);
      add_xr_guest_mapping(table, app_dir + "/base.apk", target.apk);
    }
    // Guest nativeLibraryDir points at /data/app/<pkg>-1/lib. Map it to the
    // selected target library directory ahead of the generic code-dir prefix.
    if (!target.library.empty()) {
      add_xr_guest_mapping(table, app_dir + "-1/lib", target.library);
      add_xr_guest_mapping(table, app_dir + "/lib", target.library);
    }
  }
  const auto mappings = venture::xr_guest_paths::build_mappings(
      layout.package, layout.data_root, layout.device_root, external_root,
      layout.obb_root, code_dir);
  for (const auto& mapping : mappings)
    add_xr_guest_mapping(table, mapping.from, mapping.to);
  if (table.count == 0)
    throw std::runtime_error("Guest path mapping is empty");
  if (!engine_configure_target(target)) return false;
  snprintf(g_roots.data, sizeof(g_roots.data), "%s", layout.data_root.c_str());
  snprintf(g_roots.device, sizeof(g_roots.device), "%s", layout.device_root.c_str());
  snprintf(g_roots.external, sizeof(g_roots.external), "%s", layout.external_files_root.c_str());
  snprintf(g_roots.code, sizeof(g_roots.code), "%s", code_dir.c_str());
  if (!code_dir.empty()) {
    char code_apk[900];
    snprintf(code_apk, sizeof(code_apk), "%s/base.apk", code_dir.c_str());
    // Guest code path must behave like an installed, non-writable APK.
    chmod(code_apk, 0444);
  }
  if (!init_process_identity()) {
    // Identity setup failures must not publish guest paths without a matching
    // /proc view; the process falls back to host-visible paths.
    return false;
  }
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

  if (strncmp(path, "/proc/", 6) == 0) {
    const char* rest = path + 6;
    int pid = 0;
    bool self = false;
    const char* tail = nullptr;
    if (strncmp(rest, "self/", 5) == 0) {
      pid = static_cast<int>(getpid());
      self = true;
      tail = rest + 5;
    } else if (strncmp(rest, "thread-self/", 12) == 0) {
      pid = static_cast<int>(getpid());
      self = true;
      tail = rest + 12;
    } else {
      const char* p = rest;
      int value = 0;
      while (*p >= '0' && *p <= '9') {
        value = value * 10 + (*p - '0');
        if (value > 100000000) { value = 0; break; }
        ++p;
      }
      if (value > 0 && *p == '/') {
        pid = value;
        self = pid == static_cast<int>(getpid());
        tail = p + 1;
        // /proc/<pid>/task/<tid>/maps has a thread-scoped tail.
        if (self && strncmp(tail, "task/", 5) == 0) {
          const char* t = tail + 5;
          while (*t >= '0' && *t <= '9') ++t;
          if (*t == '/') tail = t + 1;
        }
      }
    }
    if (tail && self) {
      char temp[720];
      guest_temp_dir(temp, sizeof(temp));
      if (temp[0]) {
        if (strcmp(tail, "status") == 0) {
          n = snprintf(out, out_size, "%s/.status.%d", temp, pid);
          return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
        }
        if (strcmp(tail, "maps") == 0) {
          (void)refresh_virtual_maps();
          n = snprintf(out, out_size, "%s/.maps.%d", temp, pid);
          return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
        }
        if (strcmp(tail, "attr/current") == 0) {
          n = snprintf(out, out_size, "%s/.attr.%d.current", temp, pid);
          return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
        }
      }
    }
    if (strstr(path, "/cmdline")) {
      if (self && pid > 0) {
        n = snprintf(out, out_size, "%s/.cmdline.%d", sandbox_root(), pid);
        return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
      }
      if (pid > 0) {
        char candidate[800];
        int c = snprintf(candidate, sizeof(candidate), "%s/.cmdline.%d",
                         sandbox_root(), pid);
        if (c > 0 && static_cast<size_t>(c) < sizeof(candidate) &&
            raw_path_exists(candidate)) {
          n = snprintf(out, out_size, "%s", candidate);
          return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
        }
      }
      n = snprintf(out, out_size, "%s/.cmdline", sandbox_root());
      return (n > 0 && static_cast<size_t>(n) < out_size) ? out : nullptr;
    }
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

// 0x2a632c - slot suffix from /proc/self/cmdline. The original searches
// ":svcstub", ":rcvstub", ":actstub" anywhere and reads the following digits.
int engine_native_slot() {
  char cmd[256] = {};
  if (read_cmdline_raw(cmd, sizeof(cmd)) != 0) return -1;
  const char* p = strstr(cmd, ":svcstub");
  if (!p) p = strstr(cmd, ":rcvstub");
  if (!p) p = strstr(cmd, ":actstub");
  if (!p) return -1;
  p += 8;
  int value = 0;
  while (*p > '/' && *p < ':')
    value = value * 10 + (*p++ - '0');
  return value;
}

// 0x2a6588 - process role: ":actstub" -> "act", ":rcvstub" -> "rcv",
// everything else (including host and :wvr) -> "svc".
const char* engine_native_role() {
  char cmd[256] = {};
  if (read_cmdline_raw(cmd, sizeof(cmd)) != 0) return "svc";
  if (strstr(cmd, ":actstub")) return "act";
  if (strstr(cmd, ":rcvstub")) return "rcv";
  return "svc";
}

// 0x2a6198 - WebView renderer process probe (":wvr" in cmdline).
bool is_wvr_process() {
  char cmd[256] = {};
  if (read_cmdline_raw(cmd, sizeof(cmd)) != 0) return false;
  return strstr(cmd, ":wvr") != nullptr;
}

// 0x2a66f8: cached getTarget service class of the claimed slot.
const char* engine_slot_target() {
  return g_slot_target;
}

// 0x2a5e04: wait for the property/host bridge thread (0x2a5cdc) to report
// the process handshake complete. 30 second deadline as in the original.
namespace {
pthread_mutex_t g_app_init_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_app_init_cond = PTHREAD_COND_INITIALIZER;
int g_app_init_ready = 0;

struct HeartbeatArgs {
  char role[8];
  char suffix[32];
  char pool[600];
  int slot;
};

void* heartbeat_loop(void* data) {
  auto* args = static_cast<HeartbeatArgs*>(data);
  HeartbeatArgs copy = *args;
  delete args;
  for (;;) {
    desk::service::worker_heartbeat(copy.pool, copy.slot, copy.role);
    sleep(5);
  }
  return nullptr;
}
}  // namespace

void notify_app_init_ready() {
  pthread_mutex_lock(&g_app_init_mutex);
  g_app_init_ready = 1;
  pthread_cond_broadcast(&g_app_init_cond);
  pthread_mutex_unlock(&g_app_init_mutex);
}

bool wait_app_init(const char* name, int timeout_ms) {
  struct timespec deadline {};
  clock_gettime(CLOCK_REALTIME, &deadline);
  const long ms = timeout_ms > 0 ? timeout_ms : 0;
  deadline.tv_sec += ms / 1000;
  deadline.tv_nsec += (ms % 1000) * 1000000L;
  if (deadline.tv_nsec >= 1000000000L) {
    deadline.tv_sec += 1;
    deadline.tv_nsec -= 1000000000L;
  }
  pthread_mutex_lock(&g_app_init_mutex);
  while (!g_app_init_ready) {
    if (timeout_ms < 1) {
      pthread_cond_wait(&g_app_init_cond, &g_app_init_mutex);
      continue;
    }
    if (pthread_cond_timedwait(&g_app_init_cond, &g_app_init_mutex, &deadline) == ETIMEDOUT)
      break;
  }
  const bool ready = g_app_init_ready != 0;
  pthread_mutex_unlock(&g_app_init_mutex);
  if (!ready)
    __android_log_print(ANDROID_LOG_WARN, "XrGame", "nativeExc(1) %s timed out after %d ms",
                        name ? name : "app_init", timeout_ms);
  return ready;
}

// 0x2a40d0: spawn the 5 second slot liveness thread (role, ":<role>stub<slot>").
void start_worker_heartbeat(const char* role, const char* suffix, const char* pool_dir, int slot) {
  if (!role || !suffix || !pool_dir || !*pool_dir || slot <= 0) return;
  auto* args = new (std::nothrow) HeartbeatArgs{};
  if (!args) return;
  snprintf(args->role, sizeof(args->role), "%s", role);
  snprintf(args->suffix, sizeof(args->suffix), "%s", suffix);
  snprintf(args->pool, sizeof(args->pool), "%s", pool_dir);
  args->slot = slot;
  pthread_t thread;
  if (pthread_create(&thread, nullptr, heartbeat_loop, args) != 0) {
    delete args;
    return;
  }
  pthread_detach(thread);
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
  return is_wvr_process() ? 1 : 0;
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
