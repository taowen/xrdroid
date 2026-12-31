// SPDX-License-Identifier: GPL-3.0-or-later
// ARM64 seccomp SIGSYS trap dispatcher and raw SVC helper.
// Port of sanbuff-cpp 00333c80, 003357c4, 0033717c, 00337374.
// Never dereference an untrusted pathname from a signal frame for non-rewritten
// paths; let the kernel resolve it under the calling thread's normal credentials.
#include "seccomp_internal.h"

// Single raw SVC helper whose return PC is allowed by the BPF layer so internal
// handler syscalls never re-trap.
__asm__(".text\n"
        ".balign 16\n"
        ".globl raw_svc\n"
        ".hidden raw_svc\n"
        ".type raw_svc,%function\n"
        "raw_svc:\n"
        "mov x8, x0\n"
        "mov x0, x1\n"
        "mov x1, x2\n"
        "mov x2, x3\n"
        "mov x3, x4\n"
        "mov x4, x5\n"
        "mov x5, x6\n"
        "svc #0\n"
        ".globl raw_svc_resume\n"
        ".hidden raw_svc_resume\n"
        "raw_svc_resume:\n"
        "ret\n"
        ".size raw_svc, .-raw_svc\n");

static unsigned long guest_sigsys_handler;
static unsigned long guest_sigsys_flags;

// ARM64 TBI/Scudo pointer helpers (sanbuff-cpp 0033717c / 00337374).
static uintptr_t strip_tbi(unsigned long p) {
    return (uintptr_t)(p & 0x00ffffffffffffffULL);
}

static int valid_user_ptr(unsigned long p) {
    uintptr_t addr = strip_tbi(p);
    return addr > 0x1000UL && addr < 0x0001000000000000ULL;
}

SC_INTERNAL int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

SC_INTERNAL int matches(int fd, const struct stat *file) {
    struct stat st;
    return fstat(fd, &st) == 0 && st.st_dev == file->st_dev && st.st_ino == file->st_ino;
}

SC_INTERNAL const struct expansion *expansion_for(const struct stat *st) {
    for (size_t i = 0; i < expansion_count; ++i)
        if (same_file(st, &expansions[i].marker)) return &expansions[i];
    return NULL;
}

static const struct save_map *find_save_map_by_inode(const struct stat *st) {
    for (size_t i = 0; i < save_map_count; ++i) {
        const struct save_map *m = &save_maps[i];
        if (m->enabled && m->has_inode && same_file(st, &m->host)) return m;
    }
    return NULL;
}

static int rewrite_save_path(unsigned long raw_path, char out[PATH_MAX]) {
    if (!save_map_count || !valid_user_ptr(raw_path)) return 0;
    const char *path = (const char *)raw_path;
    for (size_t i = 0; i < expansion_count; ++i) {
        if (strcmp(path, expansions[i].path) == 0) return 0;
    }
    for (size_t i = 0; i < save_map_count; ++i) {
        struct save_map *m = &save_maps[i];
        if (!m->enabled) continue;
        if (strncmp(path, m->from, m->from_len) != 0) continue;
        char next = path[m->from_len];
        if (m->has_inode ? (next != '/') : (next != '/' && next != '\0')) continue;
        const char *suffix = path + m->from_len;
        if (m->skip_venture &&
            (strcmp(suffix, "/virtual") == 0 || strncmp(suffix, "/virtual/", 9) == 0 ||
             strcmp(suffix, "/venture") == 0 || strncmp(suffix, "/venture/", 9) == 0 ||
             strcmp(suffix, "/plan.json") == 0))
            continue;
        size_t suffix_len = strlen(suffix);
        if (m->to_len + suffix_len >= PATH_MAX) return 0;
        memcpy(out, m->to, m->to_len);
        memcpy(out + m->to_len, suffix, suffix_len + 1);
        __atomic_fetch_add(&m->rewrites, 1, __ATOMIC_RELAXED);
        return 1;
    }
    return 0;
}

SC_INTERNAL void scrub_sigsys_handlers(void) {
    unsigned long unblock = SIGSYS_BIT;
    (void)raw_svc(__NR_rt_sigprocmask, SIG_UNBLOCK, (long)&unblock, 0, 8, 0, 0);
    for (int sig = 1; sig <= 64; ++sig) {
        if (sig == SIGKILL || sig == SIGSTOP || sig == SIGSYS) continue;
        struct k_sigaction kact;
        memset(&kact, 0, sizeof(kact));
        if (raw_svc(__NR_rt_sigaction, sig, 0, (long)&kact, 8, 0, 0) == 0 &&
            kact.handler > 1UL && (kact.mask & SIGSYS_BIT) != 0) {
            kact.mask &= ~SIGSYS_BIT;
            (void)raw_svc(__NR_rt_sigaction, sig, (long)&kact, 0, 8, 0, 0);
        }
    }
}

// dup shares its source's seek offset. Keep a separate Android proxy
// description for each live Unity reader, and reset it on reuse.
static long open_asset(int flags) {
    for (unsigned int i = 0; i < reader_count; ++i) {
        if (__atomic_exchange_n(&busy[i], 1, __ATOMIC_ACQUIRE)) continue;
        if (clients[i] >= 0 && matches(clients[i], &reader_info[i])) {
            __atomic_store_n(&busy[i], 0, __ATOMIC_RELEASE);
            continue;
        }
        long fd = lseek(readers[i], 0, SEEK_SET) < 0 ? -1 :
            fcntl(readers[i], (flags & O_CLOEXEC) ? F_DUPFD_CLOEXEC : F_DUPFD, 0);
        if (fd < 0) fd = -errno;
        clients[i] = (int)fd;
        __atomic_store_n(&busy[i], 0, __ATOMIC_RELEASE);
        return fd;
    }
    __atomic_fetch_add(&exhausted, 1, __ATOMIC_RELAXED);
    return -EMFILE;
}

static __attribute__((noinline)) long handle_newfstatat(const unsigned long *args) {
    char mapped[PATH_MAX];
    struct stat *out = (struct stat *)args[2];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    struct stat resolved;
    long rc = raw_svc(__NR_newfstatat, dirfd, path, (long)&resolved, (long)args[3], 0, 0);
    const struct expansion *obb = !rc ? expansion_for(&resolved) : NULL;
    const struct save_map *sm = !rc ? find_save_map_by_inode(&resolved) : NULL;
    if (sm) {
        rc = raw_svc(__NR_newfstatat, AT_FDCWD, (long)sm->to, (long)out,
                     AT_SYMLINK_NOFOLLOW, 0, 0);
    } else if (obb) {
        rc = raw_svc(__NR_newfstatat, AT_FDCWD, (long)obb->target, (long)out,
                     AT_SYMLINK_NOFOLLOW, 0, 0);
        __atomic_fetch_add(&expansion_stats, 1, __ATOMIC_RELAXED);
    } else if (!rc && map_apk && same_file(&resolved, &host_archive)) {
        rc = reader_count ? raw_svc(__NR_newfstatat, readers[0], (long)"", (long)out,
                                    AT_EMPTY_PATH, 0, 0)
                          : raw_svc(__NR_newfstatat, AT_FDCWD, (long)archive_path, (long)out,
                                    AT_SYMLINK_NOFOLLOW, 0, 0);
        __atomic_fetch_add(&archive_stats, 1, __ATOMIC_RELAXED);
    } else if (!rc) {
        rc = raw_svc(__NR_newfstatat, dirfd, path, (long)out, (long)args[3], 0, 0);
    }
    return rc;
}

static __attribute__((noinline)) long handle_openat(const unsigned long *args) {
    int flags = (int)args[2];
    char mapped[PATH_MAX];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    long result = raw_svc(__NR_openat, dirfd, path, flags, (long)args[3], 0, 0);
    int read_only = !(flags & (O_ACCMODE | O_CREAT | O_TRUNC));
    struct stat opened;
    int resolved = result >= 0 && fstat((int)result, &opened) == 0;
    const struct expansion *obb = (resolved && read_only) ? expansion_for(&opened) : NULL;
    const struct save_map *sm = (resolved && read_only) ? find_save_map_by_inode(&opened) : NULL;
    if (sm) {
        close((int)result);
        result = raw_svc(__NR_openat, AT_FDCWD, (long)sm->to,
                         flags | O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
        if (result >= 0 && !matches((int)result, &sm->guest)) {
            close((int)result);
            result = -ESTALE;
        }
        if (result >= 0) __atomic_fetch_add((unsigned int *)&sm->opens, 1, __ATOMIC_RELAXED);
    } else if (resolved && read_only && !(flags & O_PATH) &&
               (obb || (map_apk && same_file(&opened, &host_archive)))) {
        __atomic_fetch_add(obb ? &expansion_reads : &archive_reads, 1, __ATOMIC_RELAXED);
        close((int)result);
        if (!obb && reader_count) {
            result = open_asset(flags);
        } else {
            result = raw_svc(__NR_openat, AT_FDCWD,
                             (long)(obb ? obb->target : archive_path),
                             flags | O_NOFOLLOW, 0, 0, 0);
        }
        if (result >= 0 && (obb || !reader_count) &&
            !matches((int)result, obb ? &obb->source : &guest_archive)) {
            close((int)result);
            result = -ESTALE;
        }
    }
    return result;
}

static __attribute__((noinline)) long handle_statx(const unsigned long *args) {
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[1], mapped)) {
        return raw_svc(__NR_statx, AT_FDCWD, (long)mapped, (long)args[2],
                       (long)args[3], (long)args[4], 0);
    }
    return raw_svc(__NR_statx, (long)args[0], (long)args[1], (long)args[2],
                   (long)args[3], (long)args[4], 0);
}

static __attribute__((noinline)) long handle_path0(int nr, const unsigned long *args) {
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[0], mapped))
        return raw_svc(nr, (long)mapped, (long)args[1], 0, 0, 0, 0);
    return raw_svc(nr, (long)args[0], (long)args[1], 0, 0, 0, 0);
}

static __attribute__((noinline)) long handle_inotify_watch(const unsigned long *args) {
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[1], mapped))
        return raw_svc(__NR_inotify_add_watch, (long)args[0], (long)mapped, (long)args[2], 0, 0, 0);
    return raw_svc(__NR_inotify_add_watch, (long)args[0], (long)args[1], (long)args[2], 0, 0, 0);
}

static __attribute__((noinline)) long handle_symlinkat(const unsigned long *args) {
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[2], mapped))
        return raw_svc(__NR_symlinkat, (long)args[0], AT_FDCWD, (long)mapped, 0, 0, 0);
    return raw_svc(__NR_symlinkat, (long)args[0], (long)args[1], (long)args[2], 0, 0, 0);
}

static __attribute__((noinline)) long handle_path_at(int nr, const unsigned long *args) {
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[1], mapped))
        return raw_svc(nr, AT_FDCWD, (long)mapped, (long)args[2], (long)args[3], 0, 0);
    return raw_svc(nr, (long)args[0], (long)args[1], (long)args[2], (long)args[3], 0, 0);
}

static __attribute__((noinline)) long handle_dual_path(int nr, const unsigned long *args) {
    char old_mapped[PATH_MAX], new_mapped[PATH_MAX];
    int old_rw = rewrite_save_path(args[1], old_mapped);
    int new_rw = rewrite_save_path(args[3], new_mapped);
    long old_dir = old_rw ? AT_FDCWD : (long)args[0];
    long old_p = old_rw ? (long)old_mapped : (long)args[1];
    long new_dir = new_rw ? AT_FDCWD : (long)args[2];
    long new_p = new_rw ? (long)new_mapped : (long)args[3];
    long rflags = (nr == __NR_renameat2 || nr == __NR_linkat) ? (long)args[4] : 0;
    return raw_svc(nr, old_dir, old_p, new_dir, new_p, rflags, 0);
}

static void handle_sigaction_trap(unsigned long *args) {
    long signum = (long)args[0];
    if (signum == SIGSYS) {
        if (valid_user_ptr(args[1])) {
            const struct k_sigaction *in = (const struct k_sigaction *)args[1];
            if (in->handler > 1UL) {
                guest_sigsys_handler = in->handler;
                guest_sigsys_flags = in->flags;
            }
        }
        if (valid_user_ptr(args[2])) {
            struct k_sigaction *old = (struct k_sigaction *)args[2];
            memset(old, 0, sizeof(*old));
            old->handler = guest_sigsys_handler;
            old->flags = (guest_sigsys_flags & SA_SIGINFO);
        }
        args[0] = 0;
    } else if (signum > 0 && signum <= 64 && valid_user_ptr(args[1])) {
        struct k_sigaction kact;
        memcpy(&kact, (const void *)args[1], sizeof(kact));
        kact.mask &= ~SIGSYS_BIT;
        args[0] = (unsigned long)raw_svc(__NR_rt_sigaction, signum, (long)&kact,
                                          (long)args[2], (long)args[3], 0, 0);
    } else {
        args[0] = (unsigned long)raw_svc(__NR_rt_sigaction, signum, (long)args[1],
                                          (long)args[2], (long)args[3], 0, 0);
    }
}

static void handle_sigprocmask_trap(unsigned long *args, ucontext_t *frame) {
    long how = (long)args[0];
    if (args[3] == 8) {
        // Update frame->uc_sigmask directly so rt_sigreturn preserves the
        // caller's mask change while always keeping SIGSYS unblocked.
        unsigned long cur = 0;
        memcpy(&cur, &frame->uc_sigmask, sizeof(cur));
        cur &= ~SIGSYS_BIT;
        if (valid_user_ptr(args[2])) memcpy((void *)args[2], &cur, sizeof(cur));
        if (valid_user_ptr(args[1])) {
            unsigned long req = 0;
            memcpy(&req, (const void *)args[1], sizeof(req));
            if (how == SIG_BLOCK) cur |= req;
            else if (how == SIG_UNBLOCK) cur &= ~req;
            else if (how == SIG_SETMASK) cur = req;
            else {
                args[0] = (unsigned long)(-EINVAL);
                return;
            }
            cur &= ~SIGSYS_BIT;
            memcpy(&frame->uc_sigmask, &cur, sizeof(cur));
        }
        args[0] = 0;
    } else {
        args[0] = (unsigned long)raw_svc(__NR_rt_sigprocmask, how, (long)args[1],
                                          (long)args[2], (long)args[3], 0, 0);
    }
}

SC_INTERNAL void archive_dispatch(int sig, siginfo_t *info, void *context) {
    if (info->si_code != SYS_SECCOMP || info->si_errno != APK_TRAP) {
        if (previous_sys.sa_handler == SIG_IGN) return;
        if (previous_sys.sa_handler == SIG_DFL) _exit(128 + sig);
        if (previous_sys.sa_flags & SA_SIGINFO) previous_sys.sa_sigaction(sig, info, context);
        else previous_sys.sa_handler(sig);
        return;
    }
    int saved = errno;
    ucontext_t *frame = context;
    unsigned long *args = (unsigned long *)frame->uc_mcontext.regs;
    int nr = info->si_syscall;
    if (nr == __NR_rt_sigaction) {
        handle_sigaction_trap(args);
    } else if (nr == __NR_rt_sigprocmask) {
        handle_sigprocmask_trap(args, frame);
    } else if (nr == __NR_rt_sigsuspend) {
        if (args[1] == 8 && valid_user_ptr(args[0])) {
            unsigned long mask = 0;
            memcpy(&mask, (const void *)args[0], sizeof(mask));
            mask &= ~SIGSYS_BIT;
            args[0] = (unsigned long)raw_svc(__NR_rt_sigsuspend, (long)&mask, 8, 0, 0, 0, 0);
        } else {
            args[0] = (unsigned long)raw_svc(__NR_rt_sigsuspend, (long)args[0], (long)args[1],
                                              0, 0, 0, 0);
        }
    } else if (nr == __NR_newfstatat) {
        args[0] = (unsigned long)handle_newfstatat(args);
    } else if (nr == __NR_statx) {
        args[0] = (unsigned long)handle_statx(args);
    } else if (nr == __NR_openat) {
        args[0] = (unsigned long)handle_openat(args);
    } else if (nr == __NR_mkdirat || nr == __NR_unlinkat || nr == __NR_faccessat ||
               nr == __NR_faccessat2 || nr == __NR_fchmodat || nr == __NR_fchmodat2 ||
               nr == __NR_readlinkat || nr == __NR_utimensat) {
        args[0] = (unsigned long)handle_path_at(nr, args);
    } else if (nr == __NR_statfs || nr == __NR_truncate) {
        args[0] = (unsigned long)handle_path0(nr, args);
    } else if (nr == __NR_inotify_add_watch) {
        args[0] = (unsigned long)handle_inotify_watch(args);
    } else if (nr == __NR_symlinkat) {
        args[0] = (unsigned long)handle_symlinkat(args);
    } else if (nr == __NR_renameat || nr == __NR_renameat2 || nr == __NR_linkat) {
        args[0] = (unsigned long)handle_dual_path(nr, args);
    } else {
        args[0] = (unsigned long)raw_svc(nr, (long)args[0], (long)args[1], (long)args[2],
                                          (long)args[3], (long)args[4], (long)args[5]);
    }
    errno = saved;
}
