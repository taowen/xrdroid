// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

// The seccomp-bpf policy of a private Android process, ported from the
// Sanbuff 1.6 engine (libnative 0x333c80 and the 0x33xxxx rule helpers).
//
// The original engine compiles a small expression language into classic BPF:
//
//   rule      = { syscall number, optional argument match, action }
//   action    = ALLOW | ERRNO(errno) | TRAP (delivered as SIGSYS)
//   whitelist = executable PT_LOAD span of the owning library, split at 4 GiB
//               boundaries because classic BPF arithmetic is 32-bit only.
//
// A rule marked IP-scoped only fires when the trapping instruction pointer is
// outside that whitelist. The library's own raw `svc #0` helper therefore
// never trips its own filter and can safely re-issue a trapped syscall from
// the SIGSYS handler. The handler mirrors libnative 0x335a30: nested-trap
// guard, rt_sigaction(SIGSYS) proxy and previous-handler chaining,
// rt_sigprocmask mask sanitising, prctl(PR_SET_DUMPABLE) forcing, virtual
// uid/gid answers, /dev/pts filtering and two-path rewriting for renameat/
// renameat2. Path syscalls are re-issued with the guest's virtual package
// paths mapped to the private roots XRDroid actually uses; virtual descriptor
// slots 900..903 are reserved and trapped like the original fd layer. See
// xr_seccomp.cpp for the annotated implementation and original addresses.
namespace venture::xr_seccomp {

// Virtual Android paths of a guest package and the real directories behind
// them. Empty fields disable the corresponding mapping.
struct GuestPaths {
  std::string package;
  std::string data;         // /data/data/<pkg> and /data/user/0/<pkg>
  std::string device_data;  // /data/user_de/0/<pkg>
  std::string external;     // /storage/emulated/0/Android/data/<pkg> (and /sdcard/...)
  std::string obb;          // /storage/emulated/0/Android/obb/<pkg> (and /sdcard/...)
};

// Replace the path table read by the SIGSYS handler. Safe to call after the
// filter is armed: the handler sees either the old or the new complete table.
// An empty package clears the table.
void configure(const GuestPaths& paths);

// Virtual identity returned by the trapped getuid/geteuid/getgid/getegid/
// getresuid/getresgid syscalls (libnative 0x337474). -1 restores pass-through.
void configure_identity(int uid, int gid);

// Install the multi-stage policy once per process. Returns true when this
// call completed the installation and false when a previous call already
// armed it. Throws std::runtime_error naming the failing stage on error;
// std::call_once semantics let the next call resume from that stage.
bool restrict_process();

}  // namespace venture::xr_seccomp
