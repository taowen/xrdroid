// Seccomp-bpf syscall guard and PLT shield.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

#include <cstdarg>
#include <cstdio>
#include <atomic>

namespace desk {

thread_local int tls_virtual_uid = -1;
thread_local int tls_virtual_gid = -1;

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

// Seccomp-bpf syscall guard restored from libnative 0x2a9838 (arm_plt_shield)
// and 0x333c80 (init_seccomp_arm) with their helper chain 0x2a8130 / 0x2a8250 /
// 0x2a8640 / 0x2a88ec / 0x2a8b80 / 0x2e987c / 0x33346ec / 0x33357c / 0x333738 /
// 0x333904 / 0x33502c / 0x3350ac / 0x335138 / 0x33599c / 0x335a30 / 0x33b244.
//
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
// installed filters only allow IPs inside libnative's executable mapping
// (+ libc for the PLT shield), this stub is never re-trapped by its own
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

// 0x2a8250 - compile argument-matching rules (used by arm_plt_shield's
// prctl / rt_sigaction rules through 0x2a8130).
int sc_compile_arg_rules(const ScRule* rules, int nrules, sock_filter* out,
                         int maxins) {
  ScBuilder b{out, maxins, 0, true};
  sc_emit_prologue(b);
  for (int i = 0; i < nrules && b.ok; i++) {
    b.emit(kBpfLdAbs, 0, 0, 0);  // seccomp_data.nr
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
    b.emit(kBpfRet, 0, 0, rules[i].action);
    int next_rule = b.len;
    b.patch_jf(j_nr, next_rule);
    b.patch_jf(j_low, next_rule);
    b.patch_jf(j_high, next_rule);
  }
  b.emit(kBpfRet, 0, 0, kScRetAllow);
  return b.ok ? b.len : -1;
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

// 0x2ebfac - libc.so + libnative.so executable spans.
int sc_collect_libc_ranges(ScRange* out, int max) {
  static const char* const kLibs[] = {"libc.so", "libnative.so"};
  int n = 0;
  for (const char* name : kLibs) {
    ScRange r{};
    if (sc_lookup_library(name, &r) && n < max)
      out[n++] = r;
  }
  return n;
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
    if (tls_virtual_uid >= 0) {
      regs[0] = static_cast<uint64_t>(static_cast<uint32_t>(tls_virtual_uid));
      return;
    }
  } else if (nr == 0xb0 || nr == 0xb1) {
    if (tls_virtual_gid >= 0) {
      regs[0] = static_cast<uint64_t>(static_cast<uint32_t>(tls_virtual_gid));
      return;
    }
  } else if (nr == 0x94 || nr == 0x96) {
    int value = (nr == 0x94) ? tls_virtual_uid : tls_virtual_gid;
    if (value >= 0) {
      uint32_t v = static_cast<uint32_t>(value);
      for (int i = 0; i < 3; i++) {
        if (a[i] > 0x1000)
          memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(a[i])), &v, sizeof(v));
      }
      regs[0] = 0;
      return;
    }
  }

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
    const char* r = rewrite_data_path(orig, rewritten, sizeof(rewritten));
    if (!r)
      return;
    size_t rl = strlen(r);
    if (rl == 0 || rl >= 512)
      return;
    memcpy(buf, r, rl + 1);
    a[idx] = static_cast<long>(reinterpret_cast<uintptr_t>(buf));
  };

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
    case 0x4f:   // newfstatat(dirfd, path, statbuf, flags)
    case 0x58:   // utimensat(dirfd, path, times, flags)
    case 0x123:  // statx(dirfd, path, flags, mask, statxbuf)
      rewrite_path(1, path1);
      break;
    case 0x2b:   // statfs(path, buf)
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
  apply_quota_fixup(nr, a, ret);
  regs[0] = static_cast<uint64_t>(ret);
}

bool g_sc_handler_installed = false;   // DAT_017cb7a0
struct sigaction g_sc_saved_action {}; // DAT_017cb7a8
bool g_sc_probed = false;              // DAT_017cb7c8
bool g_sc_armed = false;               // DAT_0189f690
int g_sc_table_entries = 0;            // DAT_017cb780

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
enum class SyncState { Synchronized, Failed, ThreadConflict };
struct SyncResult {
  SyncState state;
  long conflict_tid;
  int error;
};

SyncResult classify_sc_sync(long libc_result, int saved_errno) {
  if (libc_result == 0)
    return SyncResult{SyncState::Synchronized, 0, 0};
  if (libc_result > 0)
    return SyncResult{SyncState::ThreadConflict, libc_result, 0};
  return SyncResult{SyncState::Failed, 0, saved_errno};
}

// Structured installation state kept alongside the original return values.
struct ScInstallDiagnostics {
  bool attempted;
  bool partial;
  bool armed;
  int result;
  int layers;
  int allowances;
  int error;
  int conflict_tid;
  int no_new_privs_result;
  int no_new_privs_errno;
  int sync_state;
};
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
int sc_install_program(const sock_filter* prog, int count, int mode) {
  if (!prog || count <= 0 || count > 0xffff) {
    errno = EINVAL;
    g_sc_diag.result = -1;
    g_sc_diag.error = EINVAL;
    return -1;
  }
  if (sc_install_handler() != 0) {
    g_sc_diag.result = -1;
    g_sc_diag.error = errno;
    return -1;
  }
  struct sock_fprog fp;
  fp.len = static_cast<unsigned short>(count);
  fp.filter = const_cast<sock_filter*>(prog);
  errno = 0;
  errno = 0;
  int nn = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
  g_sc_diag.no_new_privs_result = nn;
  g_sc_diag.no_new_privs_errno = nn < 0 ? errno : 0;
  if (mode & 1) {
    // TSYNC can transiently report a thread id that is inside seccomp/signal
    // exit or return EINTR/EAGAIN; retry a bounded number of times.  Never
    // fall back to a single-thread filter except for real EINVAL (old kernel).
    long rc = 0;
    for (int attempt = 0; attempt < 64; ++attempt) {
      rc = raw_syscall6(kNrSeccomp, 1 /* SECCOMP_SET_MODE_FILTER */,
                        1 /* SECCOMP_FILTER_FLAG_TSYNC */,
                        static_cast<long>(reinterpret_cast<uintptr_t>(&fp)),
                        0, 0, 0);
      if (rc == 0) {
        SyncResult sr = classify_sc_sync(0, 0);
        g_sc_diag.sync_state = static_cast<int>(sr.state);
        g_sc_diag.conflict_tid = 0;
        g_sc_diag.error = 0;
        g_sc_diag.result = 0;
        return 0;
      }
      if (rc > 0) {
        SyncResult sr = classify_sc_sync(rc, 0);
        g_sc_diag.sync_state = static_cast<int>(sr.state);
        g_sc_diag.conflict_tid = static_cast<int>(sr.conflict_tid);
        g_sc_diag.result = static_cast<int>(rc);
        if (attempt + 1 < 64) {
          syscall(SYS_sched_yield);
          continue;
        }
        return static_cast<int>(rc);
      }
      const int e = static_cast<int>(-rc);
      if ((e == EINTR || e == EAGAIN) && attempt + 1 < 64) {
        syscall(SYS_sched_yield);
        continue;
      }
      SyncResult sr = classify_sc_sync(-1, e);
      g_sc_diag.sync_state = static_cast<int>(sr.state);
      g_sc_diag.error = sr.error;
      if (e == EINVAL) {
        // Compatibility fallback for kernels/libc without TSYNC.
        int frc = prctl(PR_SET_SECCOMP, 2 /* SECCOMP_MODE_FILTER */, &fp, 0, 0);
        if (frc == 0) {
          g_sc_diag.sync_state =
              static_cast<int>(SyncState::Synchronized);
          g_sc_diag.error = 0;
        } else {
          g_sc_diag.error = errno;
        }
        g_sc_diag.result = frc;
        return frc;
      }
      errno = e;
      g_sc_diag.result = -1;
      return -1;
    }
    errno = EBUSY;
    g_sc_diag.result = -1;
    return -1;
  }
  int rc = prctl(PR_SET_SECCOMP, 2, &fp, 0, 0);
  if (rc != 0)
    g_sc_diag.error = errno;
  g_sc_diag.result = rc;
  return rc;
}

// Probe block from the end of 0x2a9838: inspect the SIGSYS disposition after
// the first successful filter install.
void sc_probe_sigaction() {
  const uint64_t mark = 0xa5a5a5a5a5a5a5a5ULL;
  uint64_t buf[4] = {mark, mark, mark, mark};
  long rc = raw_syscall6(0x86, 31, 0,
                         static_cast<long>(reinterpret_cast<uintptr_t>(buf)), 8,
                         0, 0);
  (void)rc;
  uint64_t buf2[4] = {mark, mark, mark, mark};
  rc = raw_syscall6(0x86, 10, 0,
                    static_cast<long>(reinterpret_cast<uintptr_t>(buf2)), 8, 0,
                    0);
  (void)rc;
}

// 0x2a8130 - 0x2a8130 -> 0x2a8250 compile + 0x2a8640 table append/install.
int sc_install_simple_rules(const ScRule* rules, int nrules, int mode) {
  if (g_sc_table_entries + nrules >= 0x21) {
    errno = ENOSPC;
    return -1;
  }
  sock_filter prog[kScMaxInstructions];
  int len = sc_compile_arg_rules(rules, nrules, prog, kScMaxInstructions);
  if (len < 0) {
    errno = EINVAL;
    return -1;
  }
  g_sc_table_entries += nrules;
  int rc = sc_install_program(prog, len, mode);
  if (rc != 0)
    return rc;
  if (!g_sc_probed) {
    g_sc_probed = true;
    sc_probe_sigaction();
  }
  return 0;
}

// 0x2a88ec - single-syscall IP-range filter:
//   action = ERRNO(param_5) when param_4 == 4 else TRAP.
// The produced filter traps only when the syscall number matches and the
// caller IP is outside every supplied range.
int sc_install_range_action(uint32_t nr, const ScRange* ranges, int nranges,
                            int action_selector, int errno_value, int mode) {
  ScRange split[8];
  int nsp = sc_split_ranges(ranges, nranges, split, 8);
  if (nsp < 1) {
    errno = EINVAL;
    return -1;
  }
  uint32_t action = (action_selector == 4)
                        ? (kScRetErrno | (static_cast<uint32_t>(errno_value) & 0xffffu))
                        : kScRetTrap;
  ScRule rule{nr, -1, 0, action};
  sock_filter prog[kScMaxInstructions];
  int len = sc_compile_range_rules(&rule, 1, split, nsp, prog,
                                   kScMaxInstructions);
  if (len < 0) {
    errno = EINVAL;
    return -1;
  }
  return sc_install_program(prog, len, mode);
}

}  // namespace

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

// 0x2a9838 - PLT-mode seccomp shield arming.
// bits:
//   1 - virtualized prctl(PR_GET_DUMPABLE) -> 0 (ERRNO 0 rule on arg0 == 3)
//   2 - trap getuid/geteuid/getresuid from outside libc/libnative IP spans
//   4 - trap the path/fd syscall family from outside libc/libnative IP spans
//   6 - trap rt_sigaction(SIGSYS, ...) from outside the allowed IP spans
int arm_plt_shield(int bits, int mode) {
  ScRule rules[2];
  int nrules = 0;
  if (bits & 1)
    rules[nrules++] = ScRule{0xa7, 0, 3, kScRetErrno | 0u};

  if (bits & 2) {
    ScRange raw[8];
    int nraw = sc_collect_libc_ranges(raw, 8);
    if (nraw < 1) {
      errno = ENOENT;
      return -1;
    }
    static const uint32_t kUidSyscalls[3] = {0xae, 0xaf, 0x94};
    for (uint32_t nr : kUidSyscalls) {
      int rc = sc_install_range_action(nr, raw, nraw, 3, 0, mode & 1);
      if (rc != 0)
        return rc;
    }
  }

  if (bits & 6)
    rules[nrules++] = ScRule{0x86, 0, 0x1f, kScRetTrap};

  if (nrules == 0) {
    errno = EINVAL;
    return -1;
  }
  int rc = sc_install_simple_rules(rules, nrules, mode & 1);
  if (rc != 0)
    return rc;

  if (bits & 4) {
    ScRange raw[8];
    int nraw = sc_collect_libc_ranges(raw, 8);
    if (nraw < 1) {
      errno = ENOENT;
      return -1;
    }
    static const uint32_t kPathSyscalls[13] = {
        0x38, 0x08, 0x4e, 0x4f, 0x50, 0x30, 0x26, 0x114,
        0x3f, 0x40, 0x43, 0x44, 0x39};
    for (uint32_t nr : kPathSyscalls) {
      rc = sc_install_range_action(nr, raw, nraw, 5, 0, mode & 1);
      if (rc != 0)
        return rc;
    }
  }
  return 0;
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

int init_seccomp_arm() {
  load_quota_properties();
  g_sc_diag.attempted = true;
  g_sc_diag.partial = false;
  if (g_sc_armed) {
    g_sc_diag.armed = true;
    return 0;
  }

  ScRange raw[4];
  int nraw = sc_collect_init_ranges(raw, 4);
  if (nraw < 1) {
    g_sc_diag.result = -2;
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
    g_sc_diag.result = -22;
    return -22;
  }

  ScRange split[8];
  int nsp = sc_split_ranges(raw, nraw, split, 8);
  if (nsp < 1) {
    g_sc_diag.result = -22;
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
    g_sc_diag.result = -1;
    return -1;
  }
  if (!handler_ok) {
    g_sc_diag.result = -22;
    return -22;
  }

  int added = 0;
  if (!g_sc_base_done) {
    ScRule base[4];
    int nb = 0;
    base[nb++] = ScRule{0x86, 0, 0x1f, kScRetTrap};
    base[nb++] = ScRule{0xa7, 0, 3, kScRetErrno | 0u};
    base[nb++] = ScRule{0xa7, 0, 4, kScRetTrap};
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("debug.vdesk.sc2.procmask", prop) > 0 &&
        prop[0] == '1')
      base[nb++] = ScRule{0x87, -1, 0, kScRetTrap};

    sock_filter prog[kScMaxInstructions];
    int len = sc_compile_range_rules(base, nb, split, nsp, prog,
                                     kScMaxInstructions);
    if (len < 0) {
      g_sc_diag.result = -1;
      return -1;
    }
    int rc = sc_install_program(prog, len, 1);
    if (rc != 0) {
      g_sc_diag.result = rc;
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
  static const uint32_t kPathSyscalls[17] = {
      0x38, 0x4f, 0x50, 0x30, 0x35, 0x36, 0x22, 0x23, 0x26,
      0x114, 0x4e, 0x58, 0x08, 0x2b, 0x2c, 0xb3, 0x123};
  static const char* const kPathNames[17] = {
      "openat", "newfstatat", "fstat", "faccessat", "fchmodat", "fchownat",
      "mkdirat", "unlinkat", "renameat", "renameat2", "readlinkat",
      "utimensat", "getxattr", "statfs", "fstatfs", "syscall", "statx"};
  for (int pi = g_sc_paths_done; pi < 17; ++pi) {
    uint32_t nr = kPathSyscalls[pi];
    ScRule rule{nr, -1, 0, kScRetTrap};
    sock_filter layer[kScMaxInstructions];
    int llen = sc_compile_range_rules(&rule, 1, split, nsp, layer,
                                      kScMaxInstructions);
    if (llen < 0 || llen > 0x34) {
      // 0x333c80: layer compile failures return -2.
      g_sc_diag.partial = true;
      g_sc_diag.result = -2;
      return -2;
    }
    errno = 0;
    int rc = sc_install_program(layer, llen, 1);
    if (rc != 0) {
      sc_diag_log("arm FAIL: %s rc=%d errno=%d (layers=%d added=%d)\n",
                  kPathNames[pi], rc, rc < 0 ? errno : 0, layers, added);
      g_sc_diag.partial = true;
      g_sc_diag.layers = layers;
      g_sc_diag.result = rc;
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
      g_sc_diag.partial = true;
      g_sc_diag.layers = layers;
      g_sc_diag.result = -1;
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
      g_sc_diag.partial = true;
      g_sc_diag.result = -2;
      return -2;
    }
    int rc = sc_install_program(fd_prog, flen, 1);
    if (rc != 0) {
      release_virtual_descriptors();
      g_sc_diag.partial = true;
      g_sc_diag.layers = layers;
      g_sc_diag.result = rc;
      return rc;
    }
    g_sc_fds_done = true;
    ++layers;
    ++added;
  }

  g_sc_armed = true;
  g_sc_diag.armed = true;
  g_sc_diag.partial = false;
  g_sc_diag.layers = layers;
  g_sc_diag.allowances = nsp;
  g_sc_diag.result = layers;
  sc_diag_log("arm OK: layers=%d added=%d allow=%d [%#llx,%#llx) proc=%d\n", layers,
              added, nsp, static_cast<unsigned long long>(split[0].start),
              static_cast<unsigned long long>(split[nsp - 1].end), 1);
  return layers;
}

int init_seccomp_arm_with_diag(char* out, size_t size) {
  const int rc = init_seccomp_arm();
  if (out && size) {
    if (rc != 0)
      snprintf(out, size,
               "%s rc=%d result=%d sync=%d conflict=%d errno=%d nn=%d nne=%d",
               g_sc_last_diag, rc, g_sc_diag.result, g_sc_diag.sync_state,
               g_sc_diag.conflict_tid, g_sc_diag.error,
               g_sc_diag.no_new_privs_result, g_sc_diag.no_new_privs_errno);
    else
      snprintf(out, size, "%s", g_sc_last_diag);
  }
  return rc;
}


}  // namespace desk
