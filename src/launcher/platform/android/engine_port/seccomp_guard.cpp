// Seccomp-bpf syscall guard.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "seccomp_status.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <atomic>

namespace desk {
static int init_seccomp_arm();

std::atomic<int> g_virtual_uid_value{-1};
std::atomic<int> g_virtual_gid_value{-1};

// Virtual storage/memory quota reported after successful statfs/fstatfs/sysinfo
// traps (libnative 0x3380ac).  Values are MiB; zero disables the override.
// Configured by XrRuntime.configureQuota() or debug.venture.quota.* properties.
std::atomic<int> g_quota_statfs_data_mb{0};
std::atomic<int> g_quota_statfs_system_mb{0};
std::atomic<int> g_quota_memory_mb{0};
std::atomic<bool> g_quota_explicit{false};

// Staged installation progress so a retry after a failure resumes from the
// failing layer instead of re-installing earlier layers.
bool g_sc_base_done = false;
int g_sc_paths_done = 0;
bool g_sc_fds_done = false;
int g_sc_reserved_fds[4] = {-1, -1, -1, -1};

void configure_quota(int statfs_data_mb, int statfs_system_mb, int memory_mb) {
  g_quota_statfs_data_mb.store(statfs_data_mb > 0 ? statfs_data_mb : 0,
                               std::memory_order_relaxed);
  g_quota_statfs_system_mb.store(statfs_system_mb > 0 ? statfs_system_mb : 0,
                                 std::memory_order_relaxed);
  g_quota_memory_mb.store(memory_mb > 0 ? memory_mb : 0,
                          std::memory_order_relaxed);
  g_quota_explicit.store(true, std::memory_order_release);
}

void load_quota_properties() {
  if (g_quota_explicit.load(std::memory_order_acquire))
    return;
  auto read_mb = [](const char* name) {
    char value[PROP_VALUE_MAX] = {};
    if (__system_property_get(name, value) <= 0 || value[0] == '\0')
      return 0;
    return atoi(value);
  };
  const int data = read_mb("debug.venture.quota.data_mb");
  const int system = read_mb("debug.venture.quota.system_mb");
  const int memory = read_mb("debug.venture.quota.memory_mb");
  g_quota_statfs_data_mb.store(data > 0 ? data : 0, std::memory_order_relaxed);
  g_quota_statfs_system_mb.store(system > 0 ? system : 0, std::memory_order_relaxed);
  g_quota_memory_mb.store(memory > 0 ? memory : 0, std::memory_order_relaxed);
}

namespace {

// BPF engine from libnative 0x333c80.
// Rule layout matches the original 24-byte entries:
//   { uint32 nr; int32 arg_index (-1 = no arg compare); uint64 value;
//     uint32 action (SECCOMP_RET_*); uint32 reserved; }
//
// The filter builders compile the same verifier-friendly sock_filter graph:
//   * arch gate (AUDIT_ARCH_AARCH64; non-arm64 passes through),
//   * syscall-number dispatch with optional argument low/high word match,
//   * 4 GB-split instruction-pointer allow ranges,
//   * SECCOMP_RET_TRAP / SECCOMP_RET_ERRNO actions and a final ALLOW.

constexpr uint32_t kScRetAllow = 0x7fff0000u;  // SECCOMP_RET_ALLOW
constexpr uint32_t kScRetTrap = 0x00030000u;   // SECCOMP_RET_TRAP
constexpr uint32_t kScRetErrno = 0x00050000u;  // SECCOMP_RET_ERRNO
constexpr uint32_t kAuditArchAarch64 = 0xc00000b7u;
constexpr long kNrSeccomp = 277;               // __NR_seccomp on arm64
constexpr int kScMaxInstructions = 0x270;      // 624 sock_filter entries

struct ScRule {
  uint32_t nr;
  int32_t arg_idx;
  uint64_t value;
  uint32_t action;
};

struct ScRange {
  uint64_t start;
  uint64_t end;
};

// 0x3357c4 - raw supervisor call used inside the library.  Because the
// installed filters only allow IPs inside libnative's executable mapping,
// this stub is never re-trapped by its own
// filters and serves both the SIGSYS emulation path and the containment check.
__attribute__((noinline)) long raw_syscall6(long nr, long a0, long a1, long a2,
                                            long a3, long a4, long a5) {
#if defined(__aarch64__)
  register long x0 __asm__("x0") = a0;
  register long x1 __asm__("x1") = a1;
  register long x2 __asm__("x2") = a2;
  register long x3 __asm__("x3") = a3;
  register long x4 __asm__("x4") = a4;
  register long x5 __asm__("x5") = a5;
  register long x8 __asm__("x8") = nr;
  __asm__ volatile("svc #0"
                   : "+r"(x0)
                   : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                   : "memory", "cc");
  return x0;
#else
  return syscall(nr, a0, a1, a2, a3, a4, a5);
#endif
}

struct ScBuilder {
  sock_filter* out;
  int max;
  int len;
  bool ok;

  void emit(uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
    if (!ok)
      return;
    if (len >= max) {
      ok = false;
      return;
    }
    out[len].code = code;
    out[len].jt = jt;
    out[len].jf = jf;
    out[len].k = k;
    ++len;
  }
  int jump(uint16_t code, uint32_t k) {
    if (!ok)
      return -1;
    int idx = len;
    emit(code, 0, 0, k);
    return ok ? idx : -1;
  }
  void patch_jt(int idx, int target) {
    if (!ok || idx < 0)
      return;
    int d = target - (idx + 1);
    if (d < 0 || d > 255) {
      ok = false;
      return;
    }
    out[idx].jt = static_cast<uint8_t>(d);
  }
  void patch_jf(int idx, int target) {
    if (!ok || idx < 0)
      return;
    int d = target - (idx + 1);
    if (d < 0 || d > 255) {
      ok = false;
      return;
    }
    out[idx].jf = static_cast<uint8_t>(d);
  }
};

// BPF_LD|BPF_W|BPF_ABS = 0x20, BPF_JMP|BPF_JEQ|BPF_K = 0x15,
// BPF_JMP|BPF_JGE|BPF_K = 0x35, BPF_RET|BPF_K = 0x06.
constexpr uint16_t kBpfLdAbs = 0x20;
constexpr uint16_t kBpfJeq = 0x15;
constexpr uint16_t kBpfJge = 0x35;
constexpr uint16_t kBpfRet = 0x06;

void sc_emit_prologue(ScBuilder& b) {
  b.emit(kBpfLdAbs, 0, 0, 4);                      // load seccomp_data.arch
  b.emit(kBpfJeq, 1, 0, kAuditArchAarch64);       // aarch64 -> continue
  b.emit(kBpfRet, 0, 0, kScRetAllow);             // other arch -> allow
}

// 0x2a8b80 / 0x3334904 / 0x3335138 - compile rules that only fire when the
// syscall matches (nr, optional arg value) AND seccomp_data.instruction_pointer
// lies outside every 4 GB-split allow range.  Ranges are compared as two
// 32-bit halves so the BPF program stays verifier-friendly on 64-bit arm64.
int sc_compile_range_rules(const ScRule* rules, int nrules,
                           const ScRange* ranges, int nranges,
                           sock_filter* out, int maxins) {
  ScBuilder b{out, maxins, 0, true};
  sc_emit_prologue(b);
  for (int i = 0; i < nrules && b.ok; i++) {
    b.emit(kBpfLdAbs, 0, 0, 0);
    int j_nr = b.jump(kBpfJeq, rules[i].nr);
    int j_low = -1, j_high = -1;
    if (rules[i].arg_idx >= 0 && rules[i].arg_idx <= 5) {
      uint32_t off = 16 + static_cast<uint32_t>(rules[i].arg_idx) * 8;
      b.emit(kBpfLdAbs, 0, 0, off);
      j_low = b.jump(kBpfJeq, static_cast<uint32_t>(rules[i].value));
      b.emit(kBpfLdAbs, 0, 0, off + 4);
      j_high = b.jump(kBpfJeq,
                      static_cast<uint32_t>(rules[i].value >> 32));
    }
    int allow_jumps[16];
    int nallow = 0;
    for (int k = 0; k < nranges && b.ok; k++) {
      uint32_t hi32 = static_cast<uint32_t>(ranges[k].start >> 32);
      uint32_t lo32 = static_cast<uint32_t>(ranges[k].start);
      uint32_t end_hi = static_cast<uint32_t>(ranges[k].end >> 32);
      uint32_t end_lo = static_cast<uint32_t>(ranges[k].end);
      // seccomp_data.instruction_pointer is a 64-bit field at offset 8:
      // high word at 12, low word at 8.
      b.emit(kBpfLdAbs, 0, 0, 12);
      int j_hi = b.jump(kBpfJeq, hi32);
      b.emit(kBpfLdAbs, 0, 0, 8);
      int j_lo = b.jump(kBpfJge, lo32);
      if (end_hi != hi32) {
        // This piece ends on a 4 GB boundary: every low word >= lo32 is in
        // range, so allow immediately.
        b.emit(kBpfRet, 0, 0, kScRetAllow);
      } else {
        int j_end = b.jump(kBpfJge, end_lo);
        int next_piece = b.len;
        b.patch_jt(j_end, next_piece);  // ip_lo >= end_lo -> not this piece
        if (nallow < 16)
          allow_jumps[nallow++] = j_end;  // ip_lo < end_lo -> allow
        else
          b.ok = false;
      }
      int next_piece = b.len;
      b.patch_jf(j_hi, next_piece);
      b.patch_jf(j_lo, next_piece);
    }
    b.emit(kBpfRet, 0, 0, rules[i].action);
    int allow_label = b.len;
    b.emit(kBpfRet, 0, 0, kScRetAllow);
    for (int k = 0; k < nallow; k++)
      b.patch_jf(allow_jumps[k], allow_label);
    int rule_end = b.len;
    b.patch_jf(j_nr, rule_end);
    b.patch_jf(j_low, rule_end);
    b.patch_jf(j_high, rule_end);
  }
  b.emit(kBpfRet, 0, 0, kScRetAllow);
  return b.ok ? b.len : -1;
}

// 0x334738 / 0x2a88ec chunking: split ranges at 4 GB boundaries.
int sc_split_ranges(const ScRange* in, int n, ScRange* out, int max) {
  int m = 0;
  for (int i = 0; i < n; i++) {
    uint64_t s = in[i].start;
    uint64_t e = in[i].end;
    if (s >= e)
      continue;
    while (s < e) {
      uint32_t shi = static_cast<uint32_t>(s >> 32);
      uint32_t ehi = static_cast<uint32_t>((e - 1) >> 32);
      if (shi == ehi) {
        if (m >= max)
          return -1;
        out[m].start = s;
        out[m].end = e;
        ++m;
        break;
      }
      uint64_t boundary = static_cast<uint64_t>(shi + 1) << 32;
      if (boundary <= s)
        break;
      if (m >= max)
        return -1;
      out[m].start = s;
      out[m].end = boundary;
      ++m;
      s = boundary;
    }
  }
  return m;
}

// 0x2ebc88 / 0x2ebd5c - resolve a loaded library's executable PT_LOAD span.
bool sc_lookup_library(const char* name, ScRange* out) {
  struct Query {
    const char* name;
    ScRange range;
    bool found;
  };
  Query q{name, {0, 0}, false};
  dl_iterate_phdr(
      [](struct dl_phdr_info* info, size_t, void* data) -> int {
        Query* query = static_cast<Query*>(data);
        if (!info || !info->dlpi_name || !info->dlpi_name[0])
          return 0;
        const char* base = strrchr(info->dlpi_name, '/');
        base = base ? base + 1 : info->dlpi_name;
        if (!query->name || strcmp(base, query->name) != 0)
          return 0;
        uint64_t lo = UINT64_MAX;
        uint64_t hi = 0;
        for (int i = 0; i < info->dlpi_phnum; i++) {
          const Elf64_Phdr* ph = &info->dlpi_phdr[i];
          if (ph->p_type != PT_LOAD || (ph->p_flags & PF_X) == 0)
            continue;
          uint64_t start = static_cast<uint64_t>(info->dlpi_addr) + ph->p_vaddr;
          uint64_t end = start + ph->p_memsz;
          if (start < lo)
            lo = start;
          if (end > hi)
            hi = end;
        }
        if (lo < hi) {
          query->range.start = lo;
          query->range.end = hi;
          query->found = true;
          return 1;
        }
        return 0;
      },
      &q);
  if (q.found && out)
    *out = q.range;
  return q.found;
}

// 0x3355f4 / 0x335680 - executable PT_LOAD segment containing `pc`.
bool sc_lookup_pc_range(const void* pc, ScRange* out) {
  struct Query {
    uintptr_t pc;
    ScRange range;
    bool found;
  };
  Query q{reinterpret_cast<uintptr_t>(pc), {0, 0}, false};
  dl_iterate_phdr(
      [](struct dl_phdr_info* info, size_t, void* data) -> int {
        Query* query = static_cast<Query*>(data);
        if (!info)
          return 0;
        for (int i = 0; i < info->dlpi_phnum; i++) {
          const Elf64_Phdr* ph = &info->dlpi_phdr[i];
          if (ph->p_type != PT_LOAD || (ph->p_flags & PF_X) == 0)
            continue;
          uint64_t start = static_cast<uint64_t>(info->dlpi_addr) + ph->p_vaddr;
          uint64_t end = start + ph->p_memsz;
          if (start <= query->pc && query->pc < end) {
            query->range.start = start;
            query->range.end = end;
            query->found = true;
            return 1;
          }
        }
        return 0;
      },
      &q);
  if (q.found && out)
    *out = q.range;
  return q.found;
}

// 0x33457c - executable span containing init_seccomp_arm plus the loaded
// libnative.so span (and any registered extra libraries, none by default).
int sc_collect_init_ranges(ScRange* out, int max) {
  int n = 0;
  ScRange r{};
  if (sc_lookup_pc_range(reinterpret_cast<const void*>(&init_seccomp_arm), &r) &&
      n < max)
    out[n++] = r;
  if (sc_lookup_library("libnative.so", &r) && n < max)
    out[n++] = r;
  return n;
}

// 0x3380ac post-call quota fixups used by the SIGSYS handler.
constexpr uint64_t kQuotaAddressMask = 0x00ffffffffffffffULL;
uint64_t quota_untag(uint64_t address) { return address & kQuotaAddressMask; }
bool quota_user_pointer(uint64_t address) {
  address = quota_untag(address);
  return address > 0xfff && (address >> 56) == 0;
}
bool quota_read(uint64_t address, void* out, size_t size) {
  address = quota_untag(address);
  if (!quota_user_pointer(address) || size == 0 ||
      !quota_user_pointer(address + size - 1))
    return false;
  memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)),
         size);
  return true;
}
bool quota_write(uint64_t address, const void* in, size_t size) {
  address = quota_untag(address);
  if (!quota_user_pointer(address) || size == 0 ||
      !quota_user_pointer(address + size - 1))
    return false;
  memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(address)), in, size);
  return true;
}
bool quota_read_path(uint64_t address, char* out, size_t capacity) {
  address = quota_untag(address);
  if (!quota_user_pointer(address) || capacity == 0)
    return false;
  const char* p = reinterpret_cast<const char*>(static_cast<uintptr_t>(address));
  for (size_t i = 0; i < capacity; ++i) {
    out[i] = p[i];
    if (p[i] == '\0')
      return true;
  }
  return false;
}

void apply_quota_fixup(long nr, const long* x, long result) {
  if (result != 0)
    return;
  const int data_mb = g_quota_statfs_data_mb.load(std::memory_order_relaxed);
  const int system_mb = g_quota_statfs_system_mb.load(std::memory_order_relaxed);
  if (nr == 0x2b || nr == 0x2c) {  // statfs(path, buf) / fstatfs(fd, buf)
    if (data_mb <= 0 && system_mb <= 0)
      return;
    bool is_data = false;
    if (nr == 0x2b) {
      char path[4096];
      if (quota_read_path(static_cast<uint64_t>(x[0]), path, sizeof(path)))
        is_data = strncmp(path, "/data/", 6) == 0;
    } else {
      char fd_path[64];
      snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%ld", x[0]);
      char target[256] = {};
      const long length = raw_syscall6(
          0x4e, AT_FDCWD, reinterpret_cast<long>(fd_path),
          reinterpret_cast<long>(target), static_cast<long>(sizeof(target) - 1),
          0, 0);
      if (length > 0) {
        target[length] = '\0';
        is_data = strncmp(target, "/data/", 6) == 0;
      }
    }
    if (!is_data || !quota_user_pointer(static_cast<uint64_t>(x[1])))
      return;
    uint64_t block_size = 0;
    if (!quota_read(static_cast<uint64_t>(x[1]) + 8, &block_size,
                    sizeof(block_size)) ||
        block_size == 0)
      return;
    if (data_mb > 0) {
      const uint64_t blocks =
          (static_cast<uint64_t>(data_mb) << 20) / block_size;
      quota_write(static_cast<uint64_t>(x[1]) + 0x10, &blocks, sizeof(blocks));
    }
    if (system_mb > 0) {
      const uint64_t blocks =
          (static_cast<uint64_t>(system_mb) << 20) / block_size;
      quota_write(static_cast<uint64_t>(x[1]) + 0x18, &blocks, sizeof(blocks));
      quota_write(static_cast<uint64_t>(x[1]) + 0x20, &blocks, sizeof(blocks));
    }
    return;
  }
  if (nr == 0xb3) {  // sysinfo(struct sysinfo*)
    const int memory_mb = g_quota_memory_mb.load(std::memory_order_relaxed);
    if (memory_mb <= 0 || !quota_user_pointer(static_cast<uint64_t>(x[0])))
      return;
    const uint64_t total = static_cast<uint64_t>(memory_mb) << 20;
    quota_write(static_cast<uint64_t>(x[0]) + 0x20, &total, sizeof(total));
  }
}

// Emulate the "pm" helper inside the forked child.  The child inherits the
// path filter, so execing the dynamic shell script would kill it with SIGSYS
// in the linker.  Answer the package-list query on the child's stdout pipe
// and exit cleanly instead, matching the real command's observable result.
bool emulate_pm_exec(const long* a) {
  if (!a) return false;
  uintptr_t uptr = static_cast<uintptr_t>(a[0]) & 0x00ffffffffffffffULL;
  if (uptr < 0x1000 || uptr >= 0x0000800000000000ULL) return false;
  const char* p = reinterpret_cast<const char*>(uptr);
  size_t len = 0;
  while (len < 400 && p[len] != '\0') ++len;
  if (len == 0 || len >= 400 || len < 3) return false;
  if (strcmp(p + len - 3, "/pm") != 0 && strcmp(p, "pm") != 0) return false;
  static const char kList[] =
      "package:android\n"
      "package:com.android.systemui\n"
      "package:com.android.settings\n"
      "package:com.android.shell\n";
  raw_syscall6(0x40, 1, reinterpret_cast<long>(kList),
               static_cast<long>(sizeof(kList) - 1), 0, 0, 0);
  raw_syscall6(SYS_exit_group, 0, 0, 0, 0, 0, 0);
  return true;
}

// 0x2380b0: virtual uid/gid is only visible when the syscall's caller (LR)
// resides in a mapping belonging to the guest target. Framework/bionic
// callers keep seeing the real host uid (e.g. StrictMode's NetworkManagement
// check compares Process.myUid() with Binder.getCallingUid()).
bool uid_caller_is_guest(uintptr_t lr) {
  if (lr < 0x1000 || !g_target_package[0]) return false;
  static char maps[128 * 1024];
  static int busy = 0;
  if (__sync_lock_test_and_set(&busy, 1)) return false;
  bool guest = false;
  long fd = raw_syscall6(0x38, AT_FDCWD,
                         reinterpret_cast<long>("/proc/self/maps"),
                         O_RDONLY | O_CLOEXEC, 0, 0, 0);
  if (fd >= 0) {
    size_t used = 0;
    while (used + 1 < sizeof(maps)) {
      long n = raw_syscall6(0x3f, fd, reinterpret_cast<long>(maps + used),
                            static_cast<long>(sizeof(maps) - 1 - used), 0, 0, 0);
      if (n <= 0) break;
      used += static_cast<size_t>(n);
    }
    raw_syscall6(0x39, fd, 0, 0, 0, 0, 0);
    maps[used] = '\0';
    const char* line = maps;
    while (line && *line) {
      const char* nl = strchr(line, '\n');
      const size_t len = nl ? static_cast<size_t>(nl - line) : strlen(line);
      // Parse "start-end ... path".
      char* end = nullptr;
      const unsigned long long start = strtoull(line, &end, 16);
      if (end && *end == '-') {
        const unsigned long long finish = strtoull(end + 1, nullptr, 16);
        if (static_cast<unsigned long long>(lr) >= start &&
            static_cast<unsigned long long>(lr) < finish) {
          const char* p = line;
          const char* line_end = line + len;
          int field = 0;
          while (p < line_end && field < 5) {
            while (p < line_end && (*p == ' ' || *p == '\t')) ++p;
            while (p < line_end && *p != ' ' && *p != '\t') ++p;
            ++field;
          }
          while (p < line_end && (*p == ' ' || *p == '\t')) ++p;
          if (p < line_end) {
            const size_t glen = strlen(g_target_package);
            for (const char* q = p; q + glen <= line_end; ++q) {
              if (memcmp(q, g_target_package, glen) == 0) { guest = true; break; }
            }
          }
          break;
        }
      }
      if (!nl) break;
      line = nl + 1;
    }
  }
  __sync_lock_release(&busy);
  return guest;
}


// Virtual /proc metadata (libnative 0x2e7398 / 0x238a90): the synthetic
// .status/.maps/.attr files written under f_tmp_f must report a procfs
// superblock so stat/fstat results match a real /proc entry.
// /data/user/0/<pkg> and /data/data/<pkg> are the same directory; fd
// readlinks may report either alias while the configured temp root uses the
// other one (libnative 0x238b68 checks both prefixes, 0x23a5ec).
const char* temp_root_alias(const char* root, char* alt, size_t size) {
  const char* user = "/data/user/0/";
  const char* data = "/data/data/";
  const size_t ul = strlen(user), dl = strlen(data);
  if (strncmp(root, user, ul) == 0) {
    snprintf(alt, size, "%s%s", data, root + ul);
    return alt;
  }
  if (strncmp(root, data, dl) == 0) {
    snprintf(alt, size, "%s%s", user, root + dl);
    return alt;
  }
  return nullptr;
}

const char* under_temp_root(const char* path) {
  if (!path || !*path) return nullptr;
  char temp[720];
  guest_temp_root(temp, sizeof(temp));
  const size_t tl = strlen(temp);
  if (tl == 0) return nullptr;
  if (strncmp(path, temp, tl) == 0 && path[tl] == '/') return path + tl + 1;
  char alt[720];
  const char* alias = temp_root_alias(temp, alt, sizeof(alt));
  if (alias && strncmp(path, alias, strlen(alias)) == 0 && path[strlen(alias)] == '/')
    return path + strlen(alias) + 1;
  return nullptr;
}

bool is_virtual_proc_file(const char* path) {
  const char* base = under_temp_root(path);
  if (!base) return false;
  return strncmp(base, ".status.", 8) == 0 || strncmp(base, ".maps.", 6) == 0 ||
         strncmp(base, ".attr.", 6) == 0;
}

bool fd_is_virtual_proc(long fd) {
  if (fd < 0) return false;
  char fd_path[48];
  snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%ld", fd);
  char target[600];
  const long length = raw_syscall6(0x4e, AT_FDCWD, reinterpret_cast<long>(fd_path),
      reinterpret_cast<long>(target), static_cast<long>(sizeof(target) - 1), 0, 0);
  if (length <= 0) return false;
  size_t n = static_cast<size_t>(length);
  if (n >= sizeof(target)) n = sizeof(target) - 1;
  target[n] = '\0';
  char* deleted = strstr(target, " (deleted)");
  if (deleted && deleted[10] == '\0') *deleted = '\0';
  const char* base = under_temp_root(target);
  if (!base) return false;
  return strncmp(base, ".status.", 8) == 0 || strncmp(base, ".maps.", 6) == 0 ||
         strncmp(base, ".attr.", 6) == 0;
}

uint64_t procfs_device() {
  static std::atomic<uint64_t> cached{0};
  uint64_t value = cached.load(std::memory_order_relaxed);
  if (value) return value;
  unsigned char st[128] = {};
  const long rc = raw_syscall6(SYS_newfstatat, AT_FDCWD,
      reinterpret_cast<long>("/proc"), reinterpret_cast<long>(st), 0, 0, 0);
  if (rc == 0) memcpy(&value, st, sizeof(value));
  if (!value) value = 5;  // 0x2e7398 fallback when /proc is unavailable
  cached.store(value, std::memory_order_relaxed);
  return value;
}

bool forge_virtual_proc_stat(long address) {
  uintptr_t p = static_cast<uintptr_t>(address) & 0x00ffffffffffffffULL;
  if (p < 0x1000 || p >= 0x0000800000000000ULL) return false;
  unsigned char st[128] = {};
  const uint64_t dev = procfs_device();
  const uint32_t mode = 0x81a4, nlink = 1, blksize = 0x1000;
  memcpy(st + 0x00, &dev, sizeof(dev));
  memcpy(st + 0x10, &mode, sizeof(mode));
  memcpy(st + 0x14, &nlink, sizeof(nlink));
  memcpy(st + 0x38, &blksize, sizeof(blksize));
  memcpy(reinterpret_cast<void*>(p), st, sizeof(st));
  return true;
}

bool forge_virtual_proc_statx(long address) {
  uintptr_t p = static_cast<uintptr_t>(address) & 0x00ffffffffffffffULL;
  if (p < 0x1000 || p >= 0x0000800000000000ULL) return false;
  unsigned char st[256] = {};
  const uint64_t dev = procfs_device();
  const uint32_t mask = 0x7ff;  // STATX_BASIC_STATS
  const uint32_t blksize = 0x1000, nlink = 1, major = 0;
  const uint32_t minor = static_cast<uint32_t>(dev & 0xff) |
                         static_cast<uint32_t>((dev >> 12) & 0xfff00);
  const uint16_t mode = 0x81a4;
  memcpy(st + 0x00, &mask, 4);
  memcpy(st + 0x04, &blksize, 4);
  memcpy(st + 0x10, &nlink, 4);
  memcpy(st + 0x1c, &mode, 2);
  memcpy(st + 0x88, &major, 4);
  memcpy(st + 0x8c, &minor, 4);
  memcpy(reinterpret_cast<void*>(p), st, sizeof(st));
  return true;
}

bool empty_path_argument(long address) {
  uintptr_t u = static_cast<uintptr_t>(address) & 0x00ffffffffffffffULL;
  if (u < 0x1000 || u >= 0x0000800000000000ULL) return false;
  return *reinterpret_cast<const char*>(u) == '\0';
}

// 0x2a8f64 / 0x335a30 - unified SIGSYS handler for SECCOMP_RET_TRAP.
// Virtualisation happens here: trapped path syscalls are rewritten through
// the sandbox path mapper (0x2ec4e8) and re-issued from libnative's allowed
// IP span via raw_syscall6; protected signal/credential queries are answered
// without touching the host process state; guarded descriptor operations fail
// with ENOSYS as in the original handler.
void sc_sigsys_handler(int, siginfo_t*, void* uctx) {
  if (!uctx)
    return;
  ucontext_t* uc = static_cast<ucontext_t*>(uctx);
  __u64* regs = uc->uc_mcontext.regs;
  long nr = static_cast<long>(regs[8]);
  long a[6] = {static_cast<long>(regs[0]), static_cast<long>(regs[1]),
               static_cast<long>(regs[2]), static_cast<long>(regs[3]),
               static_cast<long>(regs[4]), static_cast<long>(regs[5])};
  char path1[512];
  char path2[512];
  char sigset_buf[32];

  // rt_sigaction: keep the guard's SIGSYS disposition immutable.
  if (nr == 0x86) {
    if (a[0] == 31) {
      regs[0] = 0;
      return;
    }
  } else if (nr == 0x87) {
    // rt_sigprocmask: clear SIGSYS (signal 31 -> bit 30) from the new mask.
    if (a[1] != 0 && a[3] >= 8) {
      size_t n = static_cast<size_t>(a[3]);
      if (n > sizeof(sigset_buf))
        n = sizeof(sigset_buf);
      memcpy(sigset_buf, reinterpret_cast<const void*>(static_cast<uintptr_t>(a[1])), n);
      uint64_t word = 0;
      memcpy(&word, sigset_buf, sizeof(word));
      word &= ~(1ULL << 30);
      memcpy(sigset_buf, &word, sizeof(word));
      a[1] = static_cast<long>(reinterpret_cast<uintptr_t>(sigset_buf));
    }
  } else if (nr == 0xa7) {
    // prctl: PR_GET_DUMPABLE returns 0, PR_SET_DUMPABLE is silently accepted.
    if (a[0] == 3) {
      regs[0] = 0;
      return;
    }
    if (a[0] == 4) {
      regs[0] = 0;
      return;
    }
  } else if (nr == 0xae || nr == 0xaf) {
    const int uid = g_virtual_uid_value.load(std::memory_order_relaxed);
    if (uid >= 0 && uid_caller_is_guest(static_cast<uintptr_t>(regs[30]))) {
      regs[0] = static_cast<uint64_t>(static_cast<uint32_t>(uid));
      return;
    }
  } else if (nr == 0xb0 || nr == 0xb1) {
    const int gid = g_virtual_gid_value.load(std::memory_order_relaxed);
    if (gid >= 0 && uid_caller_is_guest(static_cast<uintptr_t>(regs[30]))) {
      regs[0] = static_cast<uint64_t>(static_cast<uint32_t>(gid));
      return;
    }
  } else if (nr == 0x94 || nr == 0x96) {
    const int value = (nr == 0x94) ? g_virtual_uid_value.load(std::memory_order_relaxed)
                                   : g_virtual_gid_value.load(std::memory_order_relaxed);
    if (value >= 0 && uid_caller_is_guest(static_cast<uintptr_t>(regs[30]))) {
      uint32_t v = static_cast<uint32_t>(value);
      for (int i = 0; i < 3; i++) {
        if (a[i] > 0x1000)
          memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(a[i])), &v, sizeof(v));
      }
      regs[0] = 0;
      return;
    }
  }

  // fstat on a descriptor for one of the virtual /proc files reports the
  // procfs superblock instead of the data partition (0x238a90 / 0x238b68).
  if (nr == SYS_fstat) {
    const bool virt = fd_is_virtual_proc(a[0]);
    if (virt && forge_virtual_proc_stat(a[1])) {
      regs[0] = 0;
      return;
    }
  }

  // The extracted library alias is for reads and metadata only. Mutating
  // operations must never target a real file through a synthetic APK entry.
  const bool read_library = nr == SYS_newfstatat || nr == SYS_statx ||
      nr == SYS_getxattr || nr == SYS_statfs ||
      (nr == SYS_faccessat && !(a[2] & W_OK)) ||
      (nr == SYS_openat && !(a[2] & (O_ACCMODE | O_CREAT | O_TRUNC | O_APPEND)));
  bool proc_virtual = false;
  auto rewrite_path = [&](int idx, char* buf) {
    if (idx < 0 || idx > 5)
      return;
    // Android heap pointers may carry a top-byte tag (e.g. 0xb4......).
    // Strip it before validating and dereferencing the user string.
    uintptr_t uptr = static_cast<uintptr_t>(a[idx]) & 0x00ffffffffffffffULL;
    if (uptr < 0x1000 || uptr >= 0x0000800000000000ULL)
      return;
    const char* p = reinterpret_cast<const char*>(uptr);
    size_t len = 0;
    while (len < 500 && p[len] != '\0')
      ++len;
    if (len == 0 || len >= 500)
      return;
    char orig[501];
    memcpy(orig, p, len);
    orig[len] = '\0';
    char rewritten[512];
    const char* r = rewrite_data_path(orig, rewritten, sizeof(rewritten), read_library);
    if (idx == 1 && (is_virtual_proc_file(orig) || (r && is_virtual_proc_file(r))))
      proc_virtual = true;
    if (!r)
      return;
    size_t rl = strlen(r);
    if (rl == 0 || rl >= 512)
      return;
    memcpy(buf, r, rl + 1);
    a[idx] = static_cast<long>(reinterpret_cast<uintptr_t>(buf));
  };

  // Remember /proc/.../fd/<n> readlink targets so the result can be mapped
  // back to the guest-visible path (libnative 0x237414 / 0x2ed7f8).
  bool fd_readlink = false;
  if (nr == 0x4e) {
    uintptr_t uptr = static_cast<uintptr_t>(a[1]) & 0x00ffffffffffffffULL;
    if (uptr >= 0x1000 && uptr < 0x0000800000000000ULL) {
      const char* p = reinterpret_cast<const char*>(uptr);
      if (strncmp(p, "/proc/", 6) == 0) {
        const char* q = p + 6;
        if (strncmp(q, "self/fd/", 8) == 0 || strncmp(q, "thread-self/fd/", 15) == 0) {
          fd_readlink = true;
        } else {
          while (*q >= '0' && *q <= '9') ++q;
          if (strncmp(q, "/fd/", 4) == 0) {
            int pid = atoi(p + 6);
            if (pid == static_cast<int>(getpid())) fd_readlink = true;
          }
        }
      }
    }
  }

  // 0x36f64 / 0x37090 path argument selection for the virtualized calls.
  switch (nr) {
    case 0x8:    // getxattr(path, ...)
      rewrite_path(0, path1);
      break;
    case 0x22:   // mkdirat(dirfd, path, mode)
    case 0x23:   // unlinkat(dirfd, path, flags)
    case 0x30:   // faccessat(dirfd, path, mode, flags)
    case 0x35:   // fchmodat(dirfd, path, mode, flags)
    case 0x36:   // fchownat(dirfd, path, uid, gid, flags)
    case 0x38:   // openat(dirfd, path, flags, mode)
    case 0x4e:   // readlinkat(dirfd, path, buf, bufsiz)
    case 0x58:   // utimensat(dirfd, path, times, flags)
      rewrite_path(1, path1);
      break;
    case 0x4f: {  // newfstatat(dirfd, path, statbuf, flags)
      const bool empty = empty_path_argument(a[1]);
      rewrite_path(1, path1);
      if ((proc_virtual || (empty && (a[3] & 0x1000) && fd_is_virtual_proc(a[0]))) &&
          forge_virtual_proc_stat(a[2])) {
        regs[0] = 0;
        return;
      }
      break;
    }
    case 0x123: {  // statx(dirfd, path, flags, mask, statxbuf)
      const bool empty = empty_path_argument(a[1]);
      rewrite_path(1, path1);
      if ((proc_virtual || (empty && (a[2] & 0x1000) && fd_is_virtual_proc(a[0]))) &&
          forge_virtual_proc_statx(a[4])) {
        regs[0] = 0;
        return;
      }
      break;
    }
    case 0x2b:   // statfs(path, buf)
      rewrite_path(0, path1);
      break;
    case 0xdd:   // execve(path, argv, envp)
      if (emulate_pm_exec(a)) {
        regs[0] = 0;
        return;
      }
      rewrite_path(0, path1);
      break;
    case 0x26:   // renameat(olddirfd, oldpath, newdirfd, newpath)
    case 0x114:  // renameat2(olddirfd, oldpath, newdirfd, newpath, flags)
      rewrite_path(1, path1);
      rewrite_path(3, path2);
      break;
    default:
      break;
  }

  // Guarded descriptor I/O (virtual descriptors 900..903 installed by the
  // fd layer) is denied to syscalls outside libnative's trusted IP span.
  if (nr == 0x39 || nr == 0x3f || nr == 0x40 || nr == 0x43 || nr == 0x44) {
    regs[0] = static_cast<uint64_t>(static_cast<long>(-ENOSYS));
    return;
  }

  long ret = raw_syscall6(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
  if (ret > 0 && fd_readlink && a[2] > 0x1000 && a[3] > 1) {
    uintptr_t dst = static_cast<uintptr_t>(a[2]) & 0x00ffffffffffffffULL;
    if (dst >= 0x1000 && dst < 0x0000800000000000ULL) {
      char target[1024], virt[1024];
      size_t n = static_cast<size_t>(ret);
      if (n >= sizeof(target)) n = sizeof(target) - 1;
      memcpy(target, reinterpret_cast<const void*>(dst), n);
      target[n] = '\0';
      const char* mapped = virtualize_host_path(target, virt, sizeof(virt));
      if (mapped) {
        size_t m = strlen(mapped);
        if (m < static_cast<size_t>(a[3])) {
          memcpy(reinterpret_cast<void*>(dst), mapped, m);
          ret = static_cast<long>(m);
        }
      }
    }
  }
  apply_quota_fixup(nr, a, ret);
  regs[0] = static_cast<uint64_t>(ret);
}

bool g_sc_handler_installed = false;   // DAT_017cb7a0
struct sigaction g_sc_saved_action {}; // DAT_017cb7a8
bool g_sc_armed = false;               // DAT_0189f690

bool sc_handler_active() {
  struct sigaction cur;
  memset(&cur, 0, sizeof(cur));
  if (sigaction(SIGSYS, nullptr, &cur) != 0)
    return false;
  return (cur.sa_flags & SA_SIGINFO) != 0 &&
         cur.sa_sigaction == sc_sigsys_handler;
}

int sc_install_handler() {
  if (sc_handler_active()) {
    g_sc_handler_installed = true;
    return 0;
  }
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = sc_sigsys_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  if (sigaction(SIGSYS, &sa, &g_sc_saved_action) != 0)
    return -1;
  g_sc_handler_installed = true;
  return 0;
}

// Diagnostic classification for a TSYNC request (no NEW_LISTENER): 0 means
// synchronized, a positive value is the conflicting thread id, -1 is a
// failure with errno captured at the syscall boundary.
struct ScInstallDiagnostics {
  int error;
  int no_new_privs_result;
  int no_new_privs_errno;
};
// Keep fallback history across retries of a partially installed filter stack.
int g_sc_local_layers = 0;
ScInstallDiagnostics g_sc_diag = {};

// 0x3346ec: diagnostics sink.  The shipped build keeps this call boundary;
// retaining the formatted message also preserves failure stage/errno context
// for later inspection.
char g_sc_last_diag[256] = {};
__attribute__((noinline)) void sc_diag_log(const char* format, ...) {
  va_list ap;
  va_start(ap, format);
  vsnprintf(g_sc_last_diag, sizeof(g_sc_last_diag), format, ap);
  va_end(ap);
}

// 0x2e987c / 0x33502c - prctl(PR_SET_NO_NEW_PRIVS) followed by the seccomp
// syscall (TSYNC when requested) with the PR_SET_SECCOMP fallback.
int sc_install_program(const sock_filter* prog, int count) {
  if (!prog || count <= 0 || count > 0xffff) {
    errno = EINVAL;
    g_sc_diag.error = EINVAL;
    return -1;
  }
  if (sc_install_handler() != 0) {
    g_sc_diag.error = errno;
    return -1;
  }
  struct sock_fprog fp;
  fp.len = static_cast<unsigned short>(count);
  fp.filter = const_cast<sock_filter*>(prog);
  errno = 0;
  int nn = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
  g_sc_diag.no_new_privs_result = nn;
  g_sc_diag.no_new_privs_errno = nn < 0 ? errno : 0;
  // libnative 0x23502c issues one TSYNC request per layer. A positive
  // result is the conflicting TID, never success or a reason to downgrade.
  const long rc = raw_syscall6(kNrSeccomp, 1 /* SECCOMP_SET_MODE_FILTER */,
                               1 /* SECCOMP_FILTER_FLAG_TSYNC */,
                               reinterpret_cast<long>(&fp), 0, 0, 0);
  g_sc_diag.error = rc < 0 ? static_cast<int>(-rc) : 0;
  if (rc >= 0) return static_cast<int>(rc);
  if (rc != -EINVAL) {
    errno = g_sc_diag.error;
    return -1;
  }

  // Same BPF program on kernels without TSYNC. Record thread-only scope.
  const int local = prctl(PR_SET_SECCOMP, 2 /* SECCOMP_MODE_FILTER */, &fp, 0, 0);
  g_sc_diag.error = local < 0 ? errno : 0;
  if (local == 0) ++g_sc_local_layers;
  return local;
}

}  // namespace

long raw_syscall(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
  return raw_syscall6(nr, a0, a1, a2, a3, a4, a5);
}

int current_virtual_uid() {
  return g_virtual_uid_value.load(std::memory_order_relaxed);
}

int current_virtual_gid() {
  return g_virtual_gid_value.load(std::memory_order_relaxed);
}

void set_virtual_uid(int uid) {
  g_virtual_uid_value.store(uid, std::memory_order_release);
}

void set_virtual_gid(int gid) {
  g_virtual_gid_value.store(gid, std::memory_order_release);
}

int real_uid() {
  const long rc = raw_syscall6(0xae, 0, 0, 0, 0, 0, 0);
  return rc < 0 ? -1 : static_cast<int>(rc);
}

// Probe a host path from inside the SIGSYS handler without issuing a trapped
// libc call.  Used for the per-process /proc/<pid>/cmdline markers.
bool raw_path_exists(const char* path) {
  if (!path || !*path)
    return false;
#if defined(SYS_newfstatat)
  struct stat st {};
  long rc = raw_syscall6(SYS_newfstatat, AT_FDCWD,
                         reinterpret_cast<long>(path),
                         reinterpret_cast<long>(&st), 0, 0, 0);
  return rc == 0;
#else
  return false;
#endif
}

// 0x333c80 - default seccomp-bpf syscall redirection engine init.
// Stages:
//   1. resolve the executable ranges of init_seccomp_arm + libnative.so,
//      verify raw_syscall6 is contained and split them into 4 GB pieces;
//   2. install the SA_SIGINFO SIGSYS handler and verify it;
//   3. install the base layer (rt_sigaction(SIGSYS)/prctl rules + optional
//      rt_sigprocmask trap from debug.vdesk.sc2.procmask);
//   4. install one IP-range layer per path/stat syscall in the 17-entry table;
//   5. install the per-virtual-fd layer (fds 900..903 x read/write/pread64/
//      pwrite64/close).
void release_virtual_descriptors() {
  for (int& fd : g_sc_reserved_fds) {
    if (fd >= 0)
      close(fd);
    fd = -1;
  }
}

// 0x2ee254 / 0x2ee25c: reserve descriptors 900..903 so real application
// descriptors never collide with the fd trap layer.  Returns 0 or the error
// code for the failure (EBUSY when the number is already occupied).
int reserve_virtual_descriptors() {
  if (g_sc_reserved_fds[0] >= 0)
    return 0;
  errno = 0;
  const int source = open("/dev/null", O_RDONLY | O_CLOEXEC);
  if (source < 0) {
    const int error = errno;
    return error ? error : EIO;
  }
  for (int i = 0; i < 4; ++i) {
    errno = 0;
    const int fd = fcntl(source, F_DUPFD_CLOEXEC, 900 + i);
    if (fd != 900 + i) {
      const int error = fd >= 0 ? EBUSY : (errno ? errno : EIO);
      if (fd >= 0)
        close(fd);
      close(source);
      release_virtual_descriptors();
      return error;
    }
    g_sc_reserved_fds[i] = fd;
  }
  close(source);
  return 0;
}

static int init_seccomp_arm() {
  g_sc_diag = {};
  g_sc_last_diag[0] = 0;
  load_quota_properties();
  if (g_sc_armed) {
    return 0;
  }

  ScRange raw[4];
  int nraw = sc_collect_init_ranges(raw, 4);
  if (nraw < 1) {
    return -2;
  }

  uintptr_t svc = reinterpret_cast<uintptr_t>(&raw_syscall6);
  bool contained = false;
  for (int i = 0; i < nraw; i++) {
    if (raw[i].start <= svc && svc < raw[i].end)
      contained = true;
  }
  if (!contained) {
    sc_diag_log("arm FAIL: raw_svc %#lx not in [%#llx,%#llx)\n",
                static_cast<unsigned long>(svc),
                static_cast<unsigned long long>(raw[0].start),
                static_cast<unsigned long long>(raw[0].end));
    return -22;
  }

  ScRange split[8];
  int nsp = sc_split_ranges(raw, nraw, split, 8);
  if (nsp < 1) {
    return -22;
  }

  int handler_rc = sc_install_handler();
  bool handler_ok = handler_rc == 0 && sc_handler_active();
  sc_diag_log("arm pid=%d handler_ok=%d raw_svc=%#lx allow_n=%d "
              "[%#llx,%#llx) log=%d\n",
              static_cast<int>(getpid()), handler_ok ? 1 : 0,
              static_cast<unsigned long>(svc), nsp,
              static_cast<unsigned long long>(split[0].start),
              static_cast<unsigned long long>(split[nsp - 1].end), 0);
  if (handler_rc != 0) {
    g_sc_diag.error = errno;
    return -1;
  }
  if (!handler_ok) {
    return -22;
  }

  int added = 0;
  if (!g_sc_base_done) {
    ScRule base[12];
    int nb = 0;
    base[nb++] = ScRule{0x86, 0, 0x1f, kScRetTrap};
    base[nb++] = ScRule{0xa7, 0, 3, kScRetErrno | 0u};
    base[nb++] = ScRule{0xa7, 0, 4, kScRetTrap};
    // Credential queries always trap so the virtual per-process identity
    // (getpid()%1000+99000) is visible to bionic, ART and native libraries.
    // The handler only substitutes the virtual values when the caller (LR)
    // belongs to the guest mapping (0x335a30 / 0x2380b0).
    for (uint32_t nr : {0xaeu, 0xafu, 0xb0u, 0xb1u, 0x94u, 0x96u})
      base[nb++] = ScRule{nr, -1, 0, kScRetTrap};
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.vdesk.sc2.procmask", prop) > 0 &&
        prop[0] == '1')
      base[nb++] = ScRule{0x87, -1, 0, kScRetTrap};

    sock_filter prog[kScMaxInstructions];
    int len = sc_compile_range_rules(base, nb, split, nsp, prog,
                                     kScMaxInstructions);
    if (len < 0) {
      return -1;
    }
    int rc = sc_install_program(prog, len);
    if (rc != 0) {
      return rc;
    }
    g_sc_base_done = true;
    ++added;
    (void)raw_syscall6(0xa7, 4, 1, 0, 0, 0, 0);  // prctl(PR_SET_DUMPABLE, 1)
    static const int kProbeSigs[4] = {0x0b, 0x07, 0x04, 0x06};
    for (int sig : kProbeSigs) {
      uint64_t buf[4] = {0, 0, 0, 0};
      (void)raw_syscall6(0x86, sig, 0,
                         static_cast<long>(reinterpret_cast<uintptr_t>(buf)), 8,
                         0, 0);
    }
  }

  int layers = 1 + g_sc_paths_done + (g_sc_fds_done ? 1 : 0);
  // libnative 0x24e8d8 pairs each ARM64 syscall number with its diagnostic name.
  struct PathCall {
    uint32_t nr;
    const char* name;
  };
  static constexpr PathCall calls[] = {
      {SYS_openat, "openat"},       {SYS_newfstatat, "newfstatat"},
      {SYS_fstat, "fstat"},         {SYS_faccessat, "faccessat"},
      {SYS_fchmodat, "fchmodat"},   {SYS_fchownat, "fchownat"},
      {SYS_mkdirat, "mkdirat"},     {SYS_unlinkat, "unlinkat"},
      {SYS_renameat, "renameat"},   {SYS_renameat2, "renameat2"},
      {SYS_readlinkat, "readlinkat"}, {SYS_utimensat, "utimensat"},
      {SYS_getxattr, "getxattr"},   {SYS_statfs, "statfs"},
      {SYS_fstatfs, "fstatfs"},     {SYS_sysinfo, "sysinfo"},
      {SYS_statx, "statx"},         {SYS_execve, "execve"},
  };
  constexpr int count = sizeof(calls) / sizeof(calls[0]);
  for (int pi = g_sc_paths_done; pi < count; ++pi) {
    const auto [nr, name] = calls[pi];
    ScRule rule{nr, -1, 0, kScRetTrap};
    sock_filter layer[kScMaxInstructions];
    int llen = sc_compile_range_rules(&rule, 1, split, nsp, layer,
                                      kScMaxInstructions);
    if (llen < 0 || llen > 0x34) {
      // 0x333c80: layer compile failures return -2.
      return -2;
    }
    errno = 0;
    int rc = sc_install_program(layer, llen);
    if (rc != 0) {
      sc_diag_log("arm FAIL: %s rc=%d errno=%d (layers=%d added=%d)\n",
                  name, rc, rc < 0 ? errno : 0, layers, added);
      return rc;
    }
    g_sc_paths_done = pi + 1;
    ++layers;
    ++added;
  }

  if (!g_sc_fds_done) {
    // 0x2ee254 returns 4; 0x2ee25c maps slot i to fd 900+i.
    const int reserved = reserve_virtual_descriptors();
    if (reserved != 0) {
      sc_diag_log("arm FAIL: cannot reserve descriptors 900..903: %d (layers=%d)\n",
                  reserved, layers);
      g_sc_diag.error = reserved;
      errno = reserved;
      return -1;
    }
    static const uint32_t kFdSyscalls[5] = {0x3f, 0x40, 0x43, 0x44, 0x39};
    ScRule fd_rules[20];
    int nfd = 0;
    for (int i = 0; i < 4; i++) {
      uint64_t fd = static_cast<uint64_t>(900 + i);
      for (uint32_t nr : kFdSyscalls)
        fd_rules[nfd++] = ScRule{nr, 0, fd, kScRetTrap};
    }
    sock_filter fd_prog[kScMaxInstructions];
    int flen = sc_compile_range_rules(fd_rules, nfd, split, nsp, fd_prog,
                                      kScMaxInstructions);
    if (flen < 0) {
      release_virtual_descriptors();
      return -2;
    }
    int rc = sc_install_program(fd_prog, flen);
    if (rc != 0) {
      release_virtual_descriptors();
      return rc;
    }
    g_sc_fds_done = true;
    ++layers;
    ++added;
  }

  g_sc_armed = true;
  sc_diag_log("arm OK: layers=%d added=%d allow=%d [%#llx,%#llx) proc=%d\n", layers,
              added, nsp, static_cast<unsigned long long>(split[0].start),
              static_cast<unsigned long long>(split[nsp - 1].end), 1);
  return 0;
}

bool init_seccomp_arm_with_diag(char* out, size_t size) {
  const int rc = init_seccomp_arm();
  const int layers = int(g_sc_base_done) + g_sc_paths_done + int(g_sc_fds_done);
  const SeccompStatus status{rc, layers, g_sc_local_layers, g_sc_armed};
  if (out && size) {
    snprintf(out, size,
             "state=%s scope=%s layers=%d local=%d conflict=%d rc=%d errno=%d nn=%d nne=%d %s",
             status.state(), status.scope(), layers, status.local_layers,
             status.conflict_tid(), rc, g_sc_diag.error, g_sc_diag.no_new_privs_result,
             g_sc_diag.no_new_privs_errno, g_sc_last_diag);
  }
  return status.complete();
}

}  // namespace desk
