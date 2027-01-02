// SPDX-License-Identifier: GPL-3.0-or-later
// Shared internals for the guest seccomp-BPF filter and SIGSYS trap handler.
#pragma once

#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <limits.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/stat.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef __NR_openat2
#define __NR_openat2 437
#endif
#ifndef __NR_faccessat2
#define __NR_faccessat2 439
#endif
#ifndef __NR_fchmodat2
#define __NR_fchmodat2 452
#endif
#ifndef __NR_getxattr
#define __NR_getxattr 8
#endif
#ifndef __NR_lgetxattr
#define __NR_lgetxattr 9
#endif
#ifndef __NR_fcntl
#define __NR_fcntl 25
#endif
#ifndef __NR_statfs
#define __NR_statfs 43
#endif
#ifndef __NR_fchmod
#define __NR_fchmod 52
#endif
#ifndef __NR_getdents64
#define __NR_getdents64 61
#endif
#ifndef __NR_exit_group
#define __NR_exit_group 94
#endif
#ifndef __NR_uname
#define __NR_uname 160
#endif
#ifndef __NR_getpid
#define __NR_getpid 172
#endif
#ifndef __NR_getuid
#define __NR_getuid 174
#endif
#ifndef __NR_getgid
#define __NR_getgid 176
#endif
#ifndef __NR_munmap
#define __NR_munmap 215
#endif
#ifndef __NR_clone
#define __NR_clone 220
#endif
#ifndef __NR_execve
#define __NR_execve 221
#endif
#ifndef __NR_mmap
#define __NR_mmap 222
#endif
#ifndef __NR_execveat
#define __NR_execveat 281
#endif

#ifdef XRDROID_SECCOMP_SINGLE_TU
#define SC_INTERNAL static
#else
#define SC_INTERNAL __attribute__((visibility("hidden")))
#endif

enum {
    MAX_EXPANSIONS = 256,
    MAX_SAVE_MAPS = 24,
    MAX_EXACT_MAPS = 16,
    MAX_RO_PREFIXES = 8,
    MAX_LINKER_MAPS = 16,
    MAX_LINKER_RANGES = 8,
    SC_BUF_MAX = 1024
};
#define APK_TRAP 0x5852
#define SIGSYS_BIT (1UL << (SIGSYS - 1))

// Populated before TSYNC, immutable once the process filter is installed.
struct expansion {
    struct stat marker, source;
    char path[PATH_MAX], target[PATH_MAX];
    int has_source_fd;
    int source_fd;
};

// vdesk_rebind.c builds <virtual root>/<package>/files. Bind Android's
// actual directory identities before TSYNC. Both directory handles and
// absolute paths beneath host files (excluding /virtual and /venture) are
// redirected to the active game's private files directory.
struct save_map {
    struct stat host, guest;
    char from[PATH_MAX], to[PATH_MAX];
    size_t from_len, to_len;
    unsigned int opens, rewrites;
    int has_inode;
    int skip_venture;
    int enabled;
};

struct exact_map {
    char from[PATH_MAX], to[PATH_MAX];
    size_t from_len, to_len;
    unsigned int rewrites;
    int enabled;
};

struct ro_prefix {
    char path[PATH_MAX];
    size_t len;
    int enabled;
};

struct linker_map {
    struct stat guest, host;
    char from[PATH_MAX], to[PATH_MAX];
    unsigned int hits;
    int enabled;
};

struct pc_range {
    uintptr_t start, end;
};

// Kernel ABI for ARM64 rt_sigaction (sanbuff-cpp 00333c80 / 00337374).
struct k_sigaction {
    unsigned long handler;
    unsigned long flags;
    unsigned long restorer;
    unsigned long mask;
};

#ifdef XRDROID_SECCOMP_SINGLE_TU
#define SC_DECL(decl) static decl
#else
#define SC_DECL(decl) extern SC_INTERNAL decl
#endif

SC_DECL(struct sigaction previous_sys);
SC_DECL(int mounted);
SC_DECL(struct expansion expansions[MAX_EXPANSIONS]);
SC_DECL(size_t expansion_count);
SC_DECL(unsigned int expansion_reads);
SC_DECL(unsigned int expansion_stats);
SC_DECL(struct save_map save_maps[MAX_SAVE_MAPS]);
SC_DECL(size_t save_map_count);
SC_DECL(struct exact_map exact_maps[MAX_EXACT_MAPS]);
SC_DECL(size_t exact_map_count);
SC_DECL(struct ro_prefix ro_prefixes[MAX_RO_PREFIXES]);
SC_DECL(size_t ro_prefix_count);
SC_DECL(struct linker_map linker_maps[MAX_LINKER_MAPS]);
SC_DECL(size_t linker_map_count);
SC_DECL(struct pc_range linker_ranges[MAX_LINKER_RANGES]);
SC_DECL(size_t linker_range_count);
// Preserve single-map alias for standalone tests/android/sandbox_assets/save_dir.c.
#define saves (save_maps[0])

extern __attribute__((visibility("hidden"))) long raw_svc(long nr, long a0, long a1, long a2,
                                                            long a3, long a4, long a5);
extern __attribute__((visibility("hidden"))) const char raw_svc_resume[];
SC_INTERNAL int same_file(const struct stat *a, const struct stat *b);
SC_INTERNAL int matches(int fd, const struct stat *file);
SC_INTERNAL const struct expansion *expansion_for(const struct stat *st);
SC_INTERNAL int valid_user_ptr(unsigned long p);
SC_INTERNAL int rewrite_save_path(unsigned long raw_path, char out[SC_BUF_MAX]);
SC_INTERNAL int reverse_translate_path(const char *host_path, size_t len, char out[SC_BUF_MAX]);
SC_INTERNAL long handle_execve_trap(unsigned long raw_path, const char *const *argv,
                                    const char *const *envp);
SC_INTERNAL void scrub_sigsys_handlers(void);
SC_INTERNAL void archive_dispatch(int sig, siginfo_t *info, void *context);
