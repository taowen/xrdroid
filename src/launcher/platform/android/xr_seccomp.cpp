// SPDX-License-Identifier: GPL-3.0-or-later
//
// Readable port of the Sanbuff 1.6 seccomp-bpf engine for libventure.
//
// The original library (libnative.so) builds its policy out of small
// declarative rules and a SIGSYS handler that re-issues trapped syscalls
// from its own raw `svc #0` stub.  This file follows that layout function by
// function so each stage can be compared with the decompilation:
//
//   0x334904  rule compiler: arch gate, nr/argument compare, IP whitelist
//   0x335138  single-rule variant (one path layer per syscall)
//   0x334738  split IP ranges at 4 GiB boundaries (classic BPF is 32-bit)
//   0x33502c  install one compiled filter on every thread (TSYNC, retries,
//             PR_SET_SECCOMP fallback)
//   0x33599c  install the SIGSYS handler, keeping the previous action
//   0x35a30   SIGSYS handler: nested-trap guard, rt_sigaction(SIGSYS) proxy,
//             rt_sigprocmask mask sanitising, prctl(PR_SET_DUMPABLE),
//             /dev/pts filtering, two-path rewriting, descriptor traps
//   0x333c80  staged process-wide arming: handler -> base layer -> probes ->
//             17 path/stat layers (max 0x34 instructions each) -> fd layer
//
// XRDroid-specific hardening from the previous filter is kept: execve,
// execveat and ptrace return EPERM, and the optional
// debug.vdesk.sc2.procmask rt_sigprocmask trap is deliberately not installed
// (a thread that already has SIGSYS blocked dies while updating its mask).
#include "xr_seccomp.h"
#include "xr_seccomp_bpf.h"
#include "xr_guest_dirs.h"

#include "common/log.h"
#include "common/platform/android/jni.h"

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <ucontext.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifndef SYS_SECCOMP
#define SYS_SECCOMP 1
#endif
#ifndef F_DUPFD_CLOEXEC
#define F_DUPFD_CLOEXEC 1030
#endif
#ifndef PR_GET_DUMPABLE
#define PR_GET_DUMPABLE 3
#endif
#ifndef PR_SET_DUMPABLE
#define PR_SET_DUMPABLE 4
#endif

namespace venture::xr_seccomp {
namespace {

// ---------------------------------------------------------------------------
// Seccomp return values (shared with the pure BPF writer in xr_seccomp_bpf.h)
// ---------------------------------------------------------------------------
constexpr uint32_t kTrap = bpf::kRetTrap;
constexpr uint32_t kErrno = bpf::kRetErrno;
using bpf::Program;
using bpf::Range;
using bpf::Rule;
static_assert(sizeof(bpf::Instruction) == sizeof(sock_filter) &&
              offsetof(bpf::Instruction, code) == offsetof(sock_filter, code) &&
              offsetof(bpf::Instruction, jt) == offsetof(sock_filter, jt) &&
              offsetof(bpf::Instruction, jf) == offsetof(sock_filter, jf) &&
              offsetof(bpf::Instruction, k) == offsetof(sock_filter, k));

// Virtual descriptor numbers of the original engine: 0x2ee254 returns 4 and
// 0x2ee25c maps slot i to 900 + i.  The fd layer traps read/write/pread64/
// pwrite64/close on these descriptors from untrusted IPs.
constexpr int kVirtualFdBase = 900;
constexpr int kVirtualFdCount = 4;
// The original handler uses 0x400-byte path buffers (auStack_4bc / auStack_8bc).
constexpr std::size_t kPathMax = 1024;
// Per-layer instruction cap enforced by 0x333c80 for the 17 path layers.
constexpr int kPathLayerMaxInstructions = 0x34;

// ---------------------------------------------------------------------------
// 0x3357c4 - raw supervisor call inside libventure.so.
//
// Located in the library's own executable PT_LOAD range, so the rule
// compiler's PC whitelist lets it pass every IP-scoped layer and the SIGSYS
// handler can re-issue a trapped syscall without trapping itself.
// ---------------------------------------------------------------------------
#if defined(__aarch64__)
__attribute__((noinline, used)) long raw_syscall6(long nr, long a0, long a1, long a2,
                                                  long a3, long a4, long a5) {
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
}
#else
long raw_syscall6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
  return syscall(nr, a0, a1, a2, a3, a4, a5);
}
#endif

// ---------------------------------------------------------------------------
// Trusted executable ranges (0x33457c / 0x334738)
// ---------------------------------------------------------------------------
Range g_pieces[8];
int g_piece_count = 0;

struct RangeQuery {
  const char* soname;
  uint64_t begin = UINT64_MAX;
  uint64_t end = 0;
  bool found = false;
};

int find_executable_range(dl_phdr_info* info, std::size_t, void* data) {
  auto* query = static_cast<RangeQuery*>(data);
  if (!info || !info->dlpi_name || !info->dlpi_name[0]) return 0;
  const char* leaf = std::strrchr(info->dlpi_name, '/');
  leaf = leaf ? leaf + 1 : info->dlpi_name;
  if (std::strcmp(leaf, query->soname) != 0) return 0;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const ElfW(Phdr)& phdr = info->dlpi_phdr[i];
    if (phdr.p_type != PT_LOAD || (phdr.p_flags & PF_X) == 0) continue;
    const uint64_t begin = static_cast<uint64_t>(info->dlpi_addr) + phdr.p_vaddr;
    const uint64_t end = begin + phdr.p_memsz;
    if (begin < query->begin) query->begin = begin;
    if (end > query->end) query->end = end;
    query->found = true;
  }
  return query->found ? 1 : 0;
}

void init_trusted_ranges() {
  if (g_piece_count > 0) return;
  RangeQuery query{"libventure.so"};
  dl_iterate_phdr(find_executable_range, &query);
  if (!query.found) throw std::runtime_error("seccomp: libventure.so executable range not found");
  g_piece_count = bpf::split_4g(query.begin, query.end, g_pieces,
                                static_cast<int>(std::size(g_pieces)));
  if (g_piece_count < 1) throw std::runtime_error("seccomp: empty trusted range");
  // 0x333c80 sanity check: the raw syscall helper must itself sit inside the
  // whitelisted executable span or every re-issued syscall would recurse.
  const uintptr_t helper = reinterpret_cast<uintptr_t>(&raw_syscall6);
  bool contained = false;
  for (int i = 0; i < g_piece_count; ++i)
    if (g_pieces[i].begin <= helper && helper < g_pieces[i].end) contained = true;
  if (!contained) throw std::runtime_error("seccomp: raw syscall helper outside trusted range");
}

// ---------------------------------------------------------------------------
// Guest path table (read by the SIGSYS handler, written from JNI)
// ---------------------------------------------------------------------------
struct Mapping {
  char from[256]{};
  uint16_t from_len = 0;
  char to[768]{};
  uint16_t to_len = 0;
};

struct PathTable {
  Mapping items[8];
  int count = 0;
};

PathTable g_tables[4];
std::atomic<int> g_table_index{-1};
std::mutex g_config_mutex;
int g_table_writer = 0;

// Virtual identity returned for getuid/geteuid/getgid/getegid/getresuid/
// getresgid traps.  -1 leaves the real process identity untouched.
std::atomic<int> g_virtual_uid{-1};
std::atomic<int> g_virtual_gid{-1};

// 0x402c30 / 0x402c38 (statfs/fstatfs) and 0x402c18 (sysinfo), all in MiB.
std::atomic<int> g_quota_statfs_data_mb{0};
std::atomic<int> g_quota_statfs_system_mb{0};
std::atomic<int> g_quota_memory_mb{0};
std::atomic<bool> g_quota_explicit{false};

void add_mapping(PathTable& table, std::string_view from, const std::string& to) {
  if (from.empty() || to.empty()) return;
  if (from.size() >= sizeof(Mapping::from) || to.size() >= sizeof(Mapping::to))
    throw std::runtime_error("seccomp: guest path mapping exceeds buffer");
  if (table.count >= static_cast<int>(std::size(table.items)))
    throw std::runtime_error("seccomp: too many guest path mappings");
  Mapping& m = table.items[table.count++];
  std::memcpy(m.from, from.data(), from.size());
  m.from[from.size()] = '\0';
  m.from_len = static_cast<uint16_t>(from.size());
  std::memcpy(m.to, to.data(), to.size());
  m.to[to.size()] = '\0';
  m.to_len = static_cast<uint16_t>(to.size());
}

}  // namespace

void configure(const GuestPaths& paths) {
  std::lock_guard lock(g_config_mutex);
  if (paths.package.empty()) {
    g_table_index.store(-1, std::memory_order_release);
    return;
  }
  const int slot = (g_table_writer + 1) % static_cast<int>(std::size(g_tables));
  PathTable& table = g_tables[slot];
  table.count = 0;
  const std::string& pkg = paths.package;
  if (paths.data.empty())
    throw std::runtime_error("seccomp: guest data directory is empty");
  add_mapping(table, "/data/data/" + pkg, paths.data);
  add_mapping(table, "/data/user/0/" + pkg, paths.data);
  if (!paths.device_data.empty()) add_mapping(table, "/data/user_de/0/" + pkg, paths.device_data);
  if (!paths.external.empty()) {
    add_mapping(table, "/storage/emulated/0/Android/data/" + pkg, paths.external);
    add_mapping(table, "/sdcard/Android/data/" + pkg, paths.external);
  }
  if (!paths.obb.empty()) {
    add_mapping(table, "/storage/emulated/0/Android/obb/" + pkg, paths.obb);
    add_mapping(table, "/sdcard/Android/obb/" + pkg, paths.obb);
  }
  if (table.count == 0)
    throw std::runtime_error("seccomp: no guest path mappings configured");
  g_table_writer = slot;
  g_table_index.store(slot, std::memory_order_release);
}

void configure_identity(int uid, int gid) {
  g_virtual_uid.store(uid, std::memory_order_relaxed);
  g_virtual_gid.store(gid, std::memory_order_relaxed);
}

namespace {
void set_quota_value(std::atomic<int>& target, int mb) {
  target.store(mb > 0 ? mb : 0, std::memory_order_relaxed);
}
}  // namespace

void configure_quota(const QuotaLimits& limits) {
  set_quota_value(g_quota_statfs_data_mb, limits.statfs_data_mb);
  set_quota_value(g_quota_statfs_system_mb, limits.statfs_system_mb);
  set_quota_value(g_quota_memory_mb, limits.memory_mb);
  g_quota_explicit.store(true, std::memory_order_release);
}

namespace {

// ---------------------------------------------------------------------------
// SIGSYS handler (0x335a30)
//
// Runs on the faulting thread in signal context.  Only plain memory, C-style
// string operations and raw_syscall6 are used so a trapped syscall can be
// re-issued from the trusted IP span.  Every trapped syscall ends with
// x0 = result and the saved PC advanced over the original `svc #0`.
// ---------------------------------------------------------------------------
struct sigaction g_previous_action{};  // action replaced when we installed ours
bool g_previous_valid = false;
uint64_t g_guest_sigaction = 0;         // guest rt_sigaction(SIGSYS) handler
thread_local int tls_trap_depth = 0;    // re-entrancy depth of this thread

// 0x337090 / 0x337e74 mask guest arguments with 0x00ffffffffffffff before
// use: arm64 heap pointers carry a top-byte tag (MTE/TBI) that the kernel
// ignores, but range checks must not.  Valid pointers are above the null page
// and inside the 56-bit address range.
constexpr uint64_t kAddressMask = 0x00ffffffffffffffULL;

uint64_t untag(uint64_t address) { return address & kAddressMask; }

bool is_user_pointer(uint64_t address) {
  address = untag(address);
  return address > 0xfff && (address >> 56) == 0;
}

// The original handler reads and writes guest memory directly inside signal
// context (for example `*pcVar2` in 0x337e74 and `*puVar3` in 0x33717c).
// process_vm_readv is not used: Android's per-app seccomp/vendor policy can
// reject it for the calling process itself.  Callers validate the pointer
// range first, exactly as the original does.
bool safe_read(uint64_t address, void* out, std::size_t size) {
  address = untag(address);
  if (!is_user_pointer(address) || size == 0 || !is_user_pointer(address + size - 1))
    return false;
  std::memcpy(out, reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), size);
  return true;
}

bool safe_write(uint64_t address, const void* in, std::size_t size) {
  address = untag(address);
  if (!is_user_pointer(address) || size == 0 || !is_user_pointer(address + size - 1))
    return false;
  std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(address)), in, size);
  return true;
}

// Copy a NUL-terminated guest string.  Returns the length including NUL, or 0
// when the pointer is outside the user range or not terminated in capacity.
std::size_t read_path(uint64_t address, char* out, std::size_t capacity) {
  address = untag(address);
  if (!is_user_pointer(address) || capacity == 0) return 0;
  const char* source = reinterpret_cast<const char*>(static_cast<uintptr_t>(address));
  for (std::size_t i = 0; i < capacity; ++i) {
    const char c = source[i];
    out[i] = c;
    if (c == '\0') return i + 1;
  }
  return 0;
}

bool mapping_matches(const Mapping& mapping, const char* path, std::size_t length) {
  if (length < mapping.from_len) return false;
  for (std::size_t i = 0; i < mapping.from_len; ++i)
    if (path[i] != mapping.from[i]) return false;
  // "/data/data/pkg2" must not match "/data/data/pkg".
  return length == mapping.from_len || path[mapping.from_len] == '/';
}

bool map_path(const char* path, std::size_t length, char* out, std::size_t capacity) {
  const int slot = g_table_index.load(std::memory_order_acquire);
  if (slot < 0) return false;
  const PathTable& table = g_tables[slot];
  const std::size_t plain = length - 1;  // without the NUL
  for (int i = 0; i < table.count; ++i) {
    const Mapping& mapping = table.items[i];
    if (!mapping_matches(mapping, path, plain)) continue;
    const std::size_t suffix = plain - mapping.from_len;
    const std::size_t total = mapping.to_len + suffix;
    if (total + 1 > capacity) return false;
    for (std::size_t j = 0; j < mapping.to_len; ++j) out[j] = mapping.to[j];
    for (std::size_t j = 0; j < suffix; ++j) out[mapping.to_len + j] = path[mapping.from_len + j];
    out[total] = '\0';
    return true;
  }
  return false;
}

// Read a guest string and, when its prefix is a configured guest root,
// rewrite that argument to point at the handler-owned mapped buffer.
// Returns 1 when rewritten, 0 when readable but unchanged, -1 when the
// pointer is not readable (0x337e74 / 0x337090 treat that as EACCES).
int rewrite_argument(__u64& argument, char* raw, char* mapped) {
  const std::size_t length = read_path(argument, raw, kPathMax);
  if (length == 0) return -1;
  if (map_path(raw, length, mapped, kPathMax)) {
    argument = reinterpret_cast<__u64>(mapped);
    return 1;
  }
  return 0;
}

// Re-issue a syscall with x[0..5] through the trusted raw call.
uint64_t forward(long nr, const __u64* x) {
  return static_cast<uint64_t>(raw_syscall6(
      nr, static_cast<long>(x[0]), static_cast<long>(x[1]), static_cast<long>(x[2]),
      static_cast<long>(x[3]), static_cast<long>(x[4]), static_cast<long>(x[5])));
}

struct PathSyscall {
  long nr;
  const char* name;
};

// 17-entry table at 0x34e8d8 / 0x34e8e0: one filter layer per entry, in
// this order (fstat/fstatfs/sysinfo carry no path argument).
constexpr PathSyscall kPathSyscalls[] = {
    {__NR_openat, "openat"},
    {__NR_newfstatat, "newfstatat"},
    {__NR_fstat, "fstat"},
    {__NR_faccessat, "faccessat"},
    {__NR_fchmodat, "fchmodat"},
    {__NR_fchownat, "fchownat"},
    {__NR_mkdirat, "mkdirat"},
    {__NR_unlinkat, "unlinkat"},
    {__NR_renameat, "renameat"},
    {__NR_renameat2, "renameat2"},
    {__NR_readlinkat, "readlinkat"},
    {__NR_utimensat, "utimensat"},
    {__NR_getxattr, "getxattr"},
    {__NR_statfs, "statfs"},
    {__NR_fstatfs, "fstatfs"},
    {__NR_sysinfo, "sysinfo"},
    {__NR_statx, "statx"},
};

// 0x336f64: index of the first path argument for a trapped syscall, or -1.
// 0x337048: renameat/renameat2 additionally carry a second path in x3.
// 0x337090 forces argument 0 for getxattr (nr 0x8).
int path_argument_index(long nr) {
  switch (nr) {
    case __NR_mkdirat:
    case __NR_unlinkat:
    case __NR_faccessat:
    case __NR_fchmodat:
    case __NR_fchownat:
    case __NR_openat:
    case __NR_readlinkat:
    case __NR_newfstatat:
    case __NR_utimensat:
    case __NR_statx:
      return 1;
    case __NR_statfs:
      return 0;
    default:
      return -1;
  }
}

bool is_path_syscall(long nr) {
  return nr == __NR_getxattr || path_argument_index(nr) >= 0;
}

bool is_second_path_syscall(long nr) {
  return nr == __NR_renameat || nr == __NR_renameat2;
}

bool is_identity_syscall(long nr) {
  return nr == __NR_getuid || nr == __NR_geteuid || nr == __NR_getgid ||
         nr == __NR_getegid || nr == __NR_getresuid || nr == __NR_getresgid;
}

// Instruction at the trapped PC is `svc #0`?  Linux sets the saved PC either
// to the syscall instruction or just past it depending on the signal path;
// only advance when the instruction there really is svc.
bool is_svc_instruction(uintptr_t pc) {
  if (!is_user_pointer(pc)) return false;
  const uint32_t word = *reinterpret_cast<const volatile uint32_t*>(pc);
  return (word & 0xffe0001fU) == 0xd4000001U;
}

void advance_pc(sigcontext& machine, uint64_t call_addr) {
  if (is_svc_instruction(call_addr)) {
    machine.pc = call_addr + 4;
    return;
  }
  if (is_svc_instruction(static_cast<uintptr_t>(machine.pc))) machine.pc += 4;
}

// 0x335a30 top block: a SIGSYS that is not our SECCOMP_RET_TRAP belongs to a
// guest-installed SIGSYS handler (0x33717c records it) or to the action that
// was installed before ours (0x33599c saves it).
void chain_saved_handler(siginfo_t* info, void* raw) {
  if (g_guest_sigaction && is_user_pointer(g_guest_sigaction)) {
    auto handler = reinterpret_cast<void (*)(int, siginfo_t*, void*)>(g_guest_sigaction);
    handler(info->si_signo, info, raw);
    return;
  }
  if (!g_previous_valid) return;
  if ((g_previous_action.sa_flags & SA_SIGINFO) && g_previous_action.sa_sigaction) {
    g_previous_action.sa_sigaction(info->si_signo, info, raw);
  } else if (g_previous_action.sa_handler) {
    __sighandler_t handler = g_previous_action.sa_handler;
    if (handler != SIG_DFL && handler != SIG_IGN) handler(info->si_signo);
  }
}

// 0x33717c: rt_sigaction(SIGSYS, act, oldact).  The guard keeps its own
// SIGSYS action; a guest action with SA_SIGINFO is remembered for chaining,
// and oldact reports the previously remembered action.
uint64_t emulate_rt_sigaction(__u64* x) {
  const int signum = static_cast<int>(x[0]);
  if (signum == SIGSYS) {
    const uint64_t act = x[1];
    const uint64_t oldact = x[2];
    if (is_user_pointer(act)) {
      uint64_t handler = 0;
      uint64_t flags = 0;
      if (safe_read(act, &handler, sizeof(handler)) &&
          safe_read(act + 8, &flags, sizeof(flags)) && is_user_pointer(handler) &&
          (flags & SA_SIGINFO) != 0) {
        g_guest_sigaction = handler;
      }
    }
    if (is_user_pointer(oldact)) {
      uint64_t reply[4] = {0, 0, 0, 0};
      if (g_guest_sigaction) {
        reply[0] = g_guest_sigaction;
        reply[1] = SA_SIGINFO;
      } else if (g_previous_valid && (g_previous_action.sa_flags & SA_SIGINFO) &&
                 is_user_pointer(reinterpret_cast<uintptr_t>(g_previous_action.sa_sigaction))) {
        reply[0] = reinterpret_cast<uintptr_t>(g_previous_action.sa_sigaction);
      }
      safe_write(oldact, reply, sizeof(reply));
    }
    return 0;
  }
  // 0x3372f4 / 0x337374: for the four synchronous fault signals, temporarily
  // clear the SIGSYS bit (bit 30 of sa_mask at offset 0x18) while the guest
  // installs its handler, then restore the guest's struct.
  const bool fault_signal =
      signum == SIGSEGV || signum == SIGBUS || signum == SIGILL || signum == SIGABRT;
  const uint64_t act = x[1];
  if (fault_signal && is_user_pointer(act)) {
    uint64_t mask = 0;
    if (safe_read(act + 0x18, &mask, sizeof(mask))) {
      const uint64_t trimmed = mask & ~(uint64_t{1} << (SIGSYS - 1));
      if (trimmed != mask) {
        safe_write(act + 0x18, &trimmed, sizeof(trimmed));
        const uint64_t result = forward(__NR_rt_sigaction, x);
        safe_write(act + 0x18, &mask, sizeof(mask));
        return result;
      }
    }
  }
  return forward(__NR_rt_sigaction, x);
}

// 0x335a30 rt_sigprocmask branch: never let guest code block SIGSYS.  Only
// SIG_BLOCK (0) and SIG_SETMASK (2) can add the signal to the mask; the
// first eight bytes of the new set are copied, SIGSYS (bit 30, byte 3 bit 6,
// mask 0xbf) is cleared when present, and the syscall is re-issued with the
// sanitised copy.
uint64_t emulate_rt_sigprocmask(__u64* x) {
  const long how = static_cast<long>(x[0]);
  const uint64_t set = x[1];
  const uint64_t oldset = x[2];
  const uint64_t size = x[3];
  if ((how == SIG_BLOCK || how == SIG_SETMASK) && is_user_pointer(set)) {
    char mask_bytes[8] = {};
    const std::size_t copied = size < sizeof(mask_bytes) ? static_cast<std::size_t>(size)
                                                         : sizeof(mask_bytes);
    if (copied > 0 && safe_read(set, mask_bytes, copied)) {
      if (copied > 3) mask_bytes[3] &= static_cast<char>(0xbf);
      __u64 forwarded[6] = {static_cast<__u64>(how),
                            reinterpret_cast<__u64>(mask_bytes), oldset, size, 0, 0};
      return forward(__NR_rt_sigprocmask, forwarded);
    }
  }
  return forward(__NR_rt_sigprocmask, x);
}

// 0x337474: virtual uid/gid answers.  Without a configured identity the
// syscall is re-issued normally; getresuid/getresgid write three identical
// ids to the three guest pointers or fail with EFAULT (-14).
int identity_value(long nr) {
  switch (nr) {
    case __NR_getuid:
    case __NR_geteuid:
    case __NR_getresuid:
      return g_virtual_uid.load(std::memory_order_relaxed);
    case __NR_getgid:
    case __NR_getegid:
    case __NR_getresgid:
      return g_virtual_gid.load(std::memory_order_relaxed);
    default:
      return -1;
  }
}

uint64_t emulate_identity(long nr, __u64* x) {
  const int value = identity_value(nr);
  if (value < 0) return forward(nr, x);
  if (nr != __NR_getresuid && nr != __NR_getresgid)
    return static_cast<uint64_t>(static_cast<long>(value));
  const int32_t written = value;
  for (int i = 0; i < 3; ++i) {
    if (!safe_write(x[i], &written, sizeof(written)))
      return static_cast<uint64_t>(static_cast<long>(-EFAULT));
  }
  return 0;
}

// 0x337580: openat on /dev/pts/<slave> is refused; only /dev/pts/ptmx is
// left to the kernel.
bool is_forbidden_devpts(uint64_t path_pointer) {
  char path[kPathMax];
  if (read_path(path_pointer, path, sizeof(path)) == 0) return false;
  return std::strncmp(path, "/dev/pts/", 9) == 0 && std::strcmp(path, "/dev/pts/ptmx") != 0;
}

void apply_quota_fixup(long nr, const __u64* x, uint64_t result);

// 0x337e74 path rewriting: getxattr carries its path in x0; the table
// syscalls in path_argument_index() carry it in x1 (statfs in x0);
// renameat/renameat2 carry a second path in x3.  A pointer that cannot be
// read is answered with EACCES as 0x337090 does.
uint64_t emulate_path(long nr, __u64* x, int path_arg) {
  if (nr == __NR_getxattr) {
    char raw[kPathMax], mapped[kPathMax];
    if (rewrite_argument(x[0], raw, mapped) < 0)
      return static_cast<uint64_t>(static_cast<long>(-EACCES));
    const uint64_t result = forward(nr, x);
    apply_quota_fixup(nr, x, result);
    return result;
  }
  if (path_arg < 0) {
    const uint64_t result = forward(nr, x);
    apply_quota_fixup(nr, x, result);
    return result;
  }
  char raw[kPathMax], mapped[kPathMax];
  if (rewrite_argument(x[path_arg], raw, mapped) < 0)
    return static_cast<uint64_t>(static_cast<long>(-EACCES));
  if (is_second_path_syscall(nr)) {
    char raw2[kPathMax], mapped2[kPathMax];
    // An unreadable second path is left for the kernel to reject (EFAULT).
    (void)rewrite_argument(x[3], raw2, mapped2);
  }
  const uint64_t result = forward(nr, x);
  // The rewritten path buffer is still alive here, so quota fixups that
  // inspect the path argument see the same text the kernel received.
  apply_quota_fixup(nr, x, result);
  return result;
}

// 0x3380ac: post-call quota reporting.  Runs only after a successful trapped
// statfs/fstatfs/sysinfo syscall, mirroring the original callback that is
// invoked with the syscall number, the (already rewritten) argument vector
// and a zero return value.
void apply_quota_fixup(long nr, const __u64* x, uint64_t result) {
  if (result != 0) return;
  const int data_mb = g_quota_statfs_data_mb.load(std::memory_order_relaxed);
  const int system_mb = g_quota_statfs_system_mb.load(std::memory_order_relaxed);
  if (nr == __NR_statfs || nr == __NR_fstatfs) {
    if (data_mb <= 0 && system_mb <= 0) return;
    bool is_data = false;
    if (nr == __NR_statfs) {
      char path[kPathMax];
      if (read_path(x[0], path, sizeof(path)) > 0)
        is_data = std::strncmp(path, "/data/", 6) == 0;
    } else {
      char fd_path[64];
      std::snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%ld", static_cast<long>(x[0]));
      char target[256] = {};
      const long length = raw_syscall6(
          __NR_readlinkat, AT_FDCWD, reinterpret_cast<long>(fd_path),
          reinterpret_cast<long>(target), static_cast<long>(sizeof(target) - 1), 0, 0);
      if (length > 0) {
        target[length] = '\0';
        is_data = std::strncmp(target, "/data/", 6) == 0;
      }
    }
    if (!is_data || !is_user_pointer(x[1])) return;
    uint64_t block_size = 0;
    if (!safe_read(x[1] + 8, &block_size, sizeof(block_size)) || block_size == 0) return;
    if (data_mb > 0) {
      const uint64_t blocks = (static_cast<uint64_t>(data_mb) << 20) / block_size;
      safe_write(x[1] + 0x10, &blocks, sizeof(blocks));
    }
    if (system_mb > 0) {
      const uint64_t blocks = (static_cast<uint64_t>(system_mb) << 20) / block_size;
      safe_write(x[1] + 0x18, &blocks, sizeof(blocks));
      safe_write(x[1] + 0x20, &blocks, sizeof(blocks));
    }
    return;
  }
  if (nr == __NR_sysinfo) {
    const int memory_mb = g_quota_memory_mb.load(std::memory_order_relaxed);
    if (memory_mb <= 0 || !is_user_pointer(x[0])) return;
    const uint64_t total = static_cast<uint64_t>(memory_mb) << 20;
    safe_write(x[0] + 0x20, &total, sizeof(total));
  }
}

uint64_t emulate_trapped(long nr, __u64* x, int path_arg) {
  if (nr == __NR_rt_sigaction) return emulate_rt_sigaction(x);
  if (nr == __NR_rt_sigprocmask) return emulate_rt_sigprocmask(x);
  if (nr == __NR_prctl && static_cast<int>(x[0]) == PR_SET_DUMPABLE) {
    // 0x335a30 prctl branch: force PR_SET_DUMPABLE(1) for the guest so
    // tools cannot clear dumpability.
    const __u64 forwarded[6] = {PR_SET_DUMPABLE, 1, x[2], x[3], x[4], x[5]};
    return forward(__NR_prctl, forwarded);
  }
  if (is_identity_syscall(nr)) return emulate_identity(nr, x);
  if (nr == __NR_openat && is_forbidden_devpts(x[1]))
    return static_cast<uint64_t>(static_cast<long>(-EACCES));
  return emulate_path(nr, x, path_arg);
}

void sigsys_handler(int, siginfo_t* info, void* raw) {
  if (!info) return;
  if (info->si_code != SYS_SECCOMP) {
    chain_saved_handler(info, raw);
    return;
  }
  if (!raw) return;
  auto* context = static_cast<ucontext_t*>(raw);
  sigcontext& machine = context->uc_mcontext;
  auto* x = machine.regs;  // x0..x30; PC lives in machine.pc

  // 0x335a30: prefer the kernel's si_syscall/si_call_addr; older kernels may
  // leave si_syscall zero, in which case x8 and the saved PC are used.
  long nr = static_cast<long>(info->si_syscall);
  uint64_t call_addr = reinterpret_cast<uint64_t>(info->si_call_addr);
  if (nr < 1) nr = static_cast<long>(x[8]);
  if (!is_user_pointer(call_addr)) call_addr = static_cast<uint64_t>(machine.pc);

  const int depth = tls_trap_depth;
  tls_trap_depth = depth + 1;
  const int path_arg = path_argument_index(nr);
  if (depth > 0 && (!is_path_syscall(nr) || depth > 7)) {
    // 0x335a30 nested branch: the handler itself triggered a trapped syscall
    // (logging, probes).  Re-issue it untouched up to depth 2, deeper calls
    // return -ENOSYS instead of recursing without bound.
    const long reissued = depth < 2
                              ? raw_syscall6(nr, static_cast<long>(x[0]),
                                             static_cast<long>(x[1]), static_cast<long>(x[2]),
                                             static_cast<long>(x[3]), static_cast<long>(x[4]),
                                             static_cast<long>(x[5]))
                              : static_cast<long>(-ENOSYS);
    x[0] = static_cast<uint64_t>(reissued);
  } else {
    x[0] = emulate_trapped(nr, x, path_arg);
  }
  advance_pc(machine, call_addr);
  tls_trap_depth = depth;
}

// 0x336ed0: is the installed SIGSYS action still ours?
bool sigsys_handler_active() {
  struct sigaction current {};
  if (sigaction(SIGSYS, nullptr, &current) != 0) return false;
  return (current.sa_flags & SA_SIGINFO) != 0 && current.sa_sigaction == sigsys_handler;
}

// 0x33599c: install our handler and remember the action it replaced.
void ensure_sigsys_handler() {
  if (sigsys_handler_active()) return;
  struct sigaction action {};
  action.sa_sigaction = sigsys_handler;
  sigemptyset(&action.sa_mask);
  action.sa_flags = SA_SIGINFO | SA_NODEFER;
  struct sigaction previous {};
  if (sigaction(SIGSYS, &action, &previous) != 0)
    throw std::runtime_error(std::string("seccomp: cannot install SIGSYS handler: ") + strerror(errno));
  g_previous_action = previous;
  g_previous_valid = true;
}

// ---------------------------------------------------------------------------
// 0x33502c - install one compiled filter on every thread.
//
// XRDroid requires a complete all-thread installation: every stage uses
// SECCOMP_FILTER_FLAG_TSYNC and a failure (including EINVAL) is reported as
// an error instead of falling back to a single-thread PR_SET_SECCOMP.
// ---------------------------------------------------------------------------
void install_filter(const Program& program, const char* stage) {
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
    throw std::runtime_error(std::string("seccomp ") + stage + ": no_new_privs: " + strerror(errno));
  // The kernel only reads the filter, but sock_fprog carries a mutable pointer.
  auto* instructions = const_cast<sock_filter*>(
      reinterpret_cast<const sock_filter*>(program.code));
  sock_fprog filter = {static_cast<unsigned short>(program.size), instructions};
  // TSYNC can transiently report the TID of a thread that was inside
  // seccomp/signal exit; the kernel documents a retry.  Bounded retries keep
  // strict all-thread installation without hanging on a stuck thread.
  for (int attempt = 0; attempt < 64; ++attempt) {
    errno = 0;
    const long rc = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER,
                            SECCOMP_FILTER_FLAG_TSYNC, &filter);
    if (rc == 0) return;
    if (rc > 0) {
      if (attempt + 1 < 64) {
        syscall(SYS_sched_yield);
        continue;
      }
      throw std::runtime_error(std::string("seccomp ") + stage + ": TSYNC conflict tid=" +
                               std::to_string(rc));
    }
    const int error = errno;
    throw std::runtime_error(std::string("seccomp ") + stage + ": TSYNC rejected: " +
                             strerror(error) + " (errno=" + std::to_string(error) + ")");
  }
  throw std::runtime_error(std::string("seccomp ") + stage + ": TSYNC retries exhausted");
}

// 0x333c80 base layer: rt_sigaction(SIGSYS) traps from untrusted IPs,
// prctl(PR_GET_DUMPABLE) answers 0, prctl(PR_SET_DUMPABLE) traps.  The
// original optional debug.vdesk.sc2.procmask rule (rt_sigprocmask TRAP) is
// omitted on purpose; execve/execveat/ptrace hardening is XRDroid's own.
Program build_base_program() {
  Program program;
  bpf::emit_prologue(program);
  const Rule rules[] = {
      {static_cast<uint32_t>(__NR_execve), -1, 0, kErrno | EPERM, false},
      {static_cast<uint32_t>(__NR_execveat), -1, 0, kErrno | EPERM, false},
      {static_cast<uint32_t>(__NR_ptrace), -1, 0, kErrno | EPERM, false},
      {static_cast<uint32_t>(__NR_rt_sigaction), 0, SIGSYS, kTrap, true},
      {static_cast<uint32_t>(__NR_prctl), 0, PR_GET_DUMPABLE, kErrno | 0, true},
      {static_cast<uint32_t>(__NR_prctl), 0, PR_SET_DUMPABLE, kTrap, true},
  };
  bpf::emit_rules(program, rules, static_cast<int>(std::size(rules)), g_pieces, g_piece_count);
  return program;
}

Program build_single_rule_program(const Rule& rule) {
  Program program;
  bpf::emit_prologue(program);
  bpf::emit_rules(program, &rule, 1, g_pieces, g_piece_count);
  return program;
}

// 0x2ee254 / 0x2ee25c: reserve descriptors 900..903 so the fd layer cannot
// collide with real application descriptors.  The descriptors stay open for
// the process lifetime once installed; if the descriptor filter cannot be
// installed they are released so a later call can reserve them again.
//
// Returns 0 on success or the error code describing why a slot could not be
// reserved: open errno when /dev/null is unavailable, fcntl errno on failure,
// or EBUSY when the requested descriptor number is already in use (so the
// caller never misreports an occupied slot as EMFILE).
int g_reserved_fds[kVirtualFdCount] = {-1, -1, -1, -1};

void release_virtual_descriptors() {
  for (int& fd : g_reserved_fds) {
    if (fd >= 0) close(fd);
    fd = -1;
  }
}

int reserve_virtual_descriptors() {
  if (g_reserved_fds[0] >= 0) return 0;
  errno = 0;
  const int source = open("/dev/null", O_RDONLY | O_CLOEXEC);
  if (source < 0) {
    const int error = errno;
    return error ? error : EIO;
  }
  for (int i = 0; i < kVirtualFdCount; ++i) {
    errno = 0;
    const int fd = fcntl(source, F_DUPFD_CLOEXEC, kVirtualFdBase + i);
    if (fd != kVirtualFdBase + i) {
      const int error = fd >= 0 ? EBUSY : (errno ? errno : EIO);
      if (fd >= 0) close(fd);
      close(source);
      release_virtual_descriptors();
      return error;
    }
    g_reserved_fds[i] = fd;
  }
  close(source);
  return 0;
}

// 0x333c80 fd layer: for each virtual descriptor and each of the five
// descriptor syscalls (read, write, pread64, pwrite64, close), TRAP from
// outside the trusted IP span; the handler answers -ENOSYS.
Program build_descriptor_program() {
  Rule rules[kVirtualFdCount * 5];
  int count = 0;
  for (int slot = 0; slot < kVirtualFdCount; ++slot) {
    const uint64_t fd = static_cast<uint64_t>(kVirtualFdBase + slot);
    for (long nr : {__NR_read, __NR_write, __NR_pread64, __NR_pwrite64, __NR_close})
      rules[count++] = Rule{static_cast<uint32_t>(nr), 0, fd, kTrap, true};
  }
  Program program;
  bpf::emit_prologue(program);
  bpf::emit_rules(program, rules, count, g_pieces, g_piece_count);
  return program;
}

// Per-process progress of the staged installation.  Only one thread runs the
// lambda body at a time (std::call_once; a thrown exception resets the flag
// so the next call resumes from the failing stage).
std::once_flag g_once;
bool g_base_installed = false;
int g_paths_installed = 0;
bool g_descriptors_done = false;

int property_mb(const char* name) {
  char value[PROP_VALUE_MAX] = {};
  if (__system_property_get(name, value) <= 0 || value[0] == '\0') return 0;
  return std::atoi(value);
}

void load_quota_properties() {
  // Sanbuff reads these limits from its per-app configuration; XRDroid has
  // no such profile module, so the same three values may be supplied with
  // debug.venture.quota.* properties or XrRuntime.configureQuota().
  if (g_quota_explicit.load(std::memory_order_acquire)) return;
  configure_quota(QuotaLimits{
      property_mb("debug.venture.quota.data_mb"),
      property_mb("debug.venture.quota.system_mb"),
      property_mb("debug.venture.quota.memory_mb"),
  });
}

void arm_all() {
  load_quota_properties();
  init_trusted_ranges();
  ensure_sigsys_handler();
  if (!sigsys_handler_active())
    throw std::runtime_error("seccomp: SIGSYS handler installation did not stick");
  log::info("xrdroid", "seccomp arm pid={} handler_ok=1 raw_svc={} allow_n={} [{:#x},{:#x})",
            static_cast<int>(getpid()), reinterpret_cast<uintptr_t>(&raw_syscall6),
            g_piece_count, g_pieces[0].begin, g_pieces[g_piece_count - 1].end);

  if (!g_base_installed) {
    const Program base = build_base_program();
    install_filter(base, "base");
    g_base_installed = true;
    // 0x333c80 after the base layer: keep the process dumpable, then probe
    // the four fault-signal dispositions and resolve their handlers with
    // dladdr (warms the linker cache for the handler's own signal paths).
    raw_syscall6(__NR_prctl, PR_SET_DUMPABLE, 1, 0, 0, 0, 0);
    static const int kProbeSignals[4] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT};
    for (int sig : kProbeSignals) {
      uint64_t old_action[4] = {0, 0, 0, 0};
      raw_syscall6(__NR_rt_sigaction, sig, 0, reinterpret_cast<long>(old_action),
                   static_cast<long>(sizeof(old_action)), 0, 0);
      if (old_action[0]) {
        Dl_info image {};
        dladdr(reinterpret_cast<void*>(static_cast<uintptr_t>(old_action[0])), &image);
      }
    }
    (void)raw_syscall6(__NR_prctl, PR_GET_DUMPABLE, 0, 0, 0, 0, 0);
  }

  // Layers already installed by an earlier call that failed at a later stage
  // stay in the cumulative total; `added` counts only this call's work.
  int added = 0;
  for (int i = g_paths_installed; i < static_cast<int>(std::size(kPathSyscalls)); ++i) {
    const PathSyscall& entry = kPathSyscalls[i];
    // 0x335138: one IP-scoped TRAP rule per path/stat syscall, compiled with
    // a 0x34-instruction ceiling as in 0x333c80.
    const Program layer =
        build_single_rule_program(Rule{static_cast<uint32_t>(entry.nr), -1, 0, kTrap, true});
    if (layer.size > kPathLayerMaxInstructions)
      throw std::runtime_error(std::string("seccomp path layer ") + entry.name +
                               " exceeds 0x34 instructions");
    errno = 0;
    try {
      install_filter(layer, entry.name);
    } catch (const std::exception&) {
      const int error = errno;
      log::warn("xrdroid", "seccomp arm FAIL: {} errno={} (layers={} added={})",
                entry.name, error, 1 + g_paths_installed + added + (g_descriptors_done ? 1 : 0),
                added);
      throw;
    }
    g_paths_installed = i + 1;
    ++added;
  }
  if (!g_descriptors_done) {
    if (const int error = reserve_virtual_descriptors(); error != 0)
      throw std::runtime_error(std::string("seccomp virtual descriptors: cannot reserve 900..903: ") +
                               strerror(error));
    try {
      const Program descriptors = build_descriptor_program();
      if (descriptors.size > 0x270)
        throw std::runtime_error("seccomp descriptor layer exceeds 0x270 instructions");
      install_filter(descriptors, "virtual descriptors");
    } catch (...) {
      // Installing failed after the slots were reserved: release them so the
      // next call does not collide with its own descriptors.
      release_virtual_descriptors();
      throw;
    }
    g_descriptors_done = true;
    ++added;
  }
  const long proc = raw_syscall6(__NR_prctl, PR_GET_DUMPABLE, 0, 0, 0, 0, 0);
  const int total = 1 + g_paths_installed + (g_descriptors_done ? 1 : 0);
  log::info("xrdroid",
            "seccomp arm OK: stages=4 sync=tsync layers={} added={} allow={} [{:#x},{:#x}) proc={}",
            total, added, g_piece_count, g_pieces[0].begin, g_pieces[g_piece_count - 1].end, proc);
}

}  // namespace

bool restrict_process() {
  bool first = false;
  std::call_once(g_once, [&first] {
    arm_all();
    first = true;
  });
  return first;
}

}  // namespace venture::xr_seccomp

// ---------------------------------------------------------------------------
// JNI entry points
// ---------------------------------------------------------------------------
extern "C" JNIEXPORT jboolean JNICALL Java_com_xrdroid_venture_XrRuntime_restrictProcess(
    JNIEnv* env, jclass) {
  try {
    return venture::xr_seccomp::restrict_process() ? JNI_TRUE : JNI_FALSE;
  } catch (const std::exception& e) {
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, (std::string("Private process: ") + e.what()).c_str());
    return JNI_FALSE;
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrComponentFactory_configureGuest(
    JNIEnv* env, jclass, jstring package, jstring data, jstring device_data,
    jstring external_files, jstring external_cache, jstring obb) {
  using venture::xr_guest_dirs::Layout;
  using venture::xr_seccomp::GuestPaths;
  try {
    Layout layout;
    layout.package = venture::android::utf8(env, package);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid package name");
    const auto data_dir = venture::android::utf8(env, data);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid data directory");
    const auto device_dir = venture::android::utf8(env, device_data);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid device data directory");
    const auto external_files_dir = venture::android::utf8(env, external_files);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid external files directory");
    const auto external_cache_dir = venture::android::utf8(env, external_cache);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid external cache directory");
    const auto obb_dir = venture::android::utf8(env, obb);
    if (env->ExceptionCheck()) throw std::runtime_error("invalid obb directory");

    layout.data_root = data_dir;
    layout.device_root = device_dir;
    layout.external_files_root = external_files_dir;
    layout.external_cache_root = external_cache_dir;
    layout.obb_root = obb_dir;
    // 0x17e238 equivalent: materialize the package tree before the filters
    // are armed and before any guest code can observe these paths.
    venture::xr_guest_dirs::prepare(layout);

    GuestPaths paths;
    paths.package = layout.package;
    paths.data = layout.data_root;
    paths.device_data = layout.device_root;
    paths.external = layout.external_files_root;
    paths.obb = layout.obb_root;
    venture::xr_seccomp::configure(paths);
  } catch (const std::exception& e) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (auto type = env->FindClass("java/lang/IllegalStateException"))
      env->ThrowNew(type, (std::string("Guest layout: ") + e.what()).c_str());
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrRuntime_configureQuota(
    JNIEnv*, jclass, jint statfs_data_mb, jint statfs_system_mb, jint memory_mb) {
  venture::xr_seccomp::configure_quota(
      {static_cast<int>(statfs_data_mb), static_cast<int>(statfs_system_mb),
       static_cast<int>(memory_mb)});
}
