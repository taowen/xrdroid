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

#ifdef XRDROID_SECCOMP_SINGLE_TU
#define SC_INTERNAL static
#else
#define SC_INTERNAL __attribute__((visibility("hidden")))
#endif

enum { MAX_READERS = 32, MAX_EXPANSIONS = 48, MAX_SAVE_MAPS = 24, MAX_EXACT_MAPS = 8 };
#define APK_TRAP 0x5852
#define SIGSYS_BIT (1UL << (SIGSYS - 1))

// Populated before TSYNC, immutable once the process filter is installed.
struct expansion {
    struct stat marker, source;
    char path[PATH_MAX], target[PATH_MAX];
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

SC_DECL(struct stat host_archive);
SC_DECL(struct stat guest_archive);
SC_DECL(char archive_path[PATH_MAX]);
SC_DECL(struct sigaction previous_sys);
SC_DECL(int mounted);
SC_DECL(int map_apk);
SC_DECL(unsigned int archive_reads);
SC_DECL(unsigned int archive_stats);
SC_DECL(int readers[MAX_READERS]);
SC_DECL(int busy[MAX_READERS]);
SC_DECL(int clients[MAX_READERS]);
SC_DECL(struct stat reader_info[MAX_READERS]);
SC_DECL(unsigned int reader_count);
SC_DECL(unsigned int exhausted);
SC_DECL(struct expansion expansions[MAX_EXPANSIONS]);
SC_DECL(size_t expansion_count);
SC_DECL(unsigned int expansion_reads);
SC_DECL(unsigned int expansion_stats);
SC_DECL(struct save_map save_maps[MAX_SAVE_MAPS]);
SC_DECL(size_t save_map_count);
SC_DECL(struct exact_map exact_maps[MAX_EXACT_MAPS]);
SC_DECL(size_t exact_map_count);
// Preserve single-map alias for standalone tests/android/sandbox_assets/save_dir.c.
#define saves (save_maps[0])

extern __attribute__((visibility("hidden"))) long raw_svc(long nr, long a0, long a1, long a2,
                                                            long a3, long a4, long a5);
extern __attribute__((visibility("hidden"))) const char raw_svc_resume[];
SC_INTERNAL int same_file(const struct stat *a, const struct stat *b);
SC_INTERNAL int matches(int fd, const struct stat *file);
SC_INTERNAL const struct expansion *expansion_for(const struct stat *st);
SC_INTERNAL void scrub_sigsys_handlers(void);
SC_INTERNAL void archive_dispatch(int sig, siginfo_t *info, void *context);
