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
static int guest_sigsys_set;

// ARM64 TBI/Scudo pointer helpers (sanbuff-cpp 0033717c / 00337374).
static uintptr_t strip_tbi(unsigned long p) {
    return (uintptr_t)(p & 0x00ffffffffffffffULL);
}

SC_INTERNAL int valid_user_ptr(unsigned long p) {
    uintptr_t addr = strip_tbi(p);
    return addr > 0x1000UL && addr < 0x0001000000000000ULL;
}

struct sc_open_how {
    uint64_t flags;
    uint64_t mode;
    uint64_t resolve;
};

static const char *strip_data_alias(const char *p, size_t *out_len) {
    if (strncmp(p, "/data/user/0/", 13) == 0) {
        *out_len = 13;
        return p + 13;
    }
    if (strncmp(p, "/data/data/", 11) == 0) {
        *out_len = 11;
        return p + 11;
    }
    *out_len = 0;
    return p;
}

static int is_readonly_apk_path(unsigned long raw_path) {
    if (!valid_user_ptr(raw_path)) return 0;
    const char *p = (const char *)raw_path;
    if (strncmp(p, "/data/app/", 10) == 0) return 1;
    size_t p_pfx = 0;
    const char *p_tail = strip_data_alias(p, &p_pfx);
    for (size_t i = 0; i < ro_prefix_count; ++i) {
        const struct ro_prefix *r = &ro_prefixes[i];
        if (!r->enabled || r->len == 0) continue;
        const char *suf = NULL;
        if (strncmp(p, r->path, r->len) == 0 &&
            (p[r->len] == '\0' || p[r->len] == '/')) {
            suf = p + r->len;
        } else if (p_pfx > 0) {
            size_t r_pfx = 0;
            const char *r_tail = strip_data_alias(r->path, &r_pfx);
            if (r_pfx > 0) {
                size_t rt_len = r->len - r_pfx;
                if (strncmp(p_tail, r_tail, rt_len) == 0 &&
                    (p_tail[rt_len] == '\0' || p_tail[rt_len] == '/')) {
                    suf = p_tail + rt_len;
                }
            }
        }
        if (suf) {
            if (strcmp(suf, "/oat") == 0 || strncmp(suf, "/oat/", 5) == 0) return 0;
            return 1;
        }
    }
    return 0;
}

SC_INTERNAL int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

SC_INTERNAL int matches(int fd, const struct stat *file) {
    struct stat st;
    return raw_svc(__NR_fstat, fd, (long)&st, 0, 0, 0, 0) == 0 &&
           st.st_dev == file->st_dev && st.st_ino == file->st_ino;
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

static int is_expansion_at(long dirfd, long path) {
    if (!expansion_count) return 0;
    struct stat st;
    return raw_svc(__NR_newfstatat, dirfd, path, (long)&st, AT_SYMLINK_NOFOLLOW, 0, 0) == 0 &&
           expansion_for(&st) != NULL;
}

SC_INTERNAL int rewrite_save_path(unsigned long raw_path, char out[SC_BUF_MAX]) {
    if ((!save_map_count && !exact_map_count) || !valid_user_ptr(raw_path)) return 0;
    const char *path = (const char *)raw_path;
    // Normalize Unity root-relative storage paths (arctrl cd284a8f9).
    char norm[SC_BUF_MAX];
    if (strncmp(path, "sdcard/", 7) == 0 || strncmp(path, "storage/emulated/0/", 19) == 0) {
        size_t plen = strlen(path);
        if (plen + 2 <= SC_BUF_MAX) {
            norm[0] = '/';
            memcpy(norm + 1, path, plen + 1);
            path = norm;
        }
    }
    for (size_t i = 0; i < exact_map_count; ++i) {
        struct exact_map *em = &exact_maps[i];
        if (!em->enabled) continue;
        if (strcmp(path, em->from) == 0) {
            if (em->to_len + 1 > SC_BUF_MAX) return 0;
            memcpy(out, em->to, em->to_len + 1);
            __atomic_fetch_add(&em->rewrites, 1, __ATOMIC_RELAXED);
            return 1;
        }
    }
    for (size_t i = 0; i < expansion_count; ++i) {
        if (strcmp(path, expansions[i].path) == 0) return 0;
    }
    for (size_t i = 0; i < save_map_count; ++i) {
        struct save_map *m = &save_maps[i];
        if (!m->enabled) continue;
        if (strncmp(path, m->from, m->from_len) != 0) continue;
        char next = path[m->from_len];
        if (next != '/' && next != '\0') continue;
        const char *suffix = path + m->from_len;
        if (m->skip_venture &&
            (strcmp(suffix, "/virtual") == 0 || strncmp(suffix, "/virtual/", 9) == 0 ||
             strcmp(suffix, "/venture") == 0 || strncmp(suffix, "/venture/", 9) == 0 ||
             strcmp(suffix, "/plan.json") == 0))
            continue;
        size_t suffix_len = strlen(suffix);
        if (m->to_len + suffix_len >= SC_BUF_MAX) return 0;
        memcpy(out, m->to, m->to_len);
        memcpy(out + m->to_len, suffix, suffix_len + 1);
        __atomic_fetch_add(&m->rewrites, 1, __ATOMIC_RELAXED);
        return 1;
    }
    return 0;
}

SC_INTERNAL int reverse_translate_path(const char *host_path, size_t len, char out[SC_BUF_MAX]) {
    if (!save_map_count || len == 0 || len >= SC_BUF_MAX) return 0;
    // Pass 1: prefer guest-canonical mappings (!skip_venture) so paths never
    // reverse-translate back to the host package directory.
    // Pass 2: fall back to host alias mappings (skip_venture) only if no guest match.
    for (int pass = 0; pass < 2; ++pass) {
        int want_skip = (pass == 1);
        for (size_t i = 0; i < save_map_count; ++i) {
            const struct save_map *m = &save_maps[i];
            if (!m->enabled || m->to_len == 0 || len < m->to_len) continue;
            if ((m->skip_venture != 0) != want_skip) continue;
            if (strncmp(host_path, m->to, m->to_len) != 0) continue;
            if (len > m->to_len && host_path[m->to_len] != '/') continue;
            size_t suffix_len = len - m->to_len;
            if (m->from_len + suffix_len >= SC_BUF_MAX) continue;
            memcpy(out, m->from, m->from_len);
            if (suffix_len > 0) memcpy(out + m->from_len, host_path + m->to_len, suffix_len);
            out[m->from_len + suffix_len] = '\0';
            return (int)(m->from_len + suffix_len);
        }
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

static int is_linker_pc(uintptr_t pc) {
    for (size_t i = 0; i < linker_range_count; ++i) {
        if (pc >= linker_ranges[i].start && pc < linker_ranges[i].end) return 1;
    }
    return 0;
}

static struct linker_map *linker_map_for(const struct stat *st) {
    for (size_t i = 0; i < linker_map_count; ++i) {
        struct linker_map *lm = &linker_maps[i];
        if (lm->enabled && same_file(st, &lm->guest)) return lm;
    }
    return NULL;
}

static __attribute__((noinline)) long handle_newfstatat(const unsigned long *args, int from_linker) {
    char mapped[SC_BUF_MAX];
    struct stat *out = (struct stat *)args[2];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)(int)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    struct stat resolved;
    long rc = raw_svc(__NR_newfstatat, dirfd, path, (long)&resolved, (long)args[3], 0, 0);
    if (rc) return rc;
    const struct expansion *obb = expansion_for(&resolved);
    const struct save_map *sm = find_save_map_by_inode(&resolved);
    const struct linker_map *lm = from_linker ? linker_map_for(&resolved) : NULL;
    if (lm) {
        return raw_svc(__NR_newfstatat, AT_FDCWD, (long)lm->to, (long)out,
                       AT_SYMLINK_NOFOLLOW, 0, 0);
    }
    if (sm) {
        return raw_svc(__NR_newfstatat, AT_FDCWD, (long)sm->to, (long)out,
                       AT_SYMLINK_NOFOLLOW, 0, 0);
    }
    if (obb) {
        __atomic_fetch_add(&expansion_stats, 1, __ATOMIC_RELAXED);
        if (obb->has_source_fd)
            return raw_svc(__NR_fstat, obb->source_fd, (long)out, 0, 0, 0, 0);
        return raw_svc(__NR_newfstatat, AT_FDCWD, (long)obb->target, (long)out,
                       AT_SYMLINK_NOFOLLOW, 0, 0);
    }
    if (!valid_user_ptr(args[2])) return -EFAULT;
    memcpy(out, &resolved, sizeof(resolved));
    return 0;
}

static __attribute__((noinline)) long redirect_opened_fd(long result, int flags, int from_linker) {
    struct stat opened;
    if (raw_svc(__NR_fstat, (int)result, (long)&opened, 0, 0, 0, 0) != 0) return result;
    struct linker_map *lm = (from_linker && !(flags & O_PATH)) ? linker_map_for(&opened) : NULL;
    if (lm) {
        __atomic_fetch_add(&lm->hits, 1, __ATOMIC_RELAXED);
        (void)raw_svc(__NR_close, (int)result, 0, 0, 0, 0, 0);
        result = raw_svc(__NR_openat, AT_FDCWD, (long)lm->to,
                         flags & ~O_NOFOLLOW, 0, 0, 0);
        if (result >= 0 && !matches((int)result, &lm->host)) {
            (void)raw_svc(__NR_close, (int)result, 0, 0, 0, 0, 0);
            result = -ESTALE;
        }
        return result;
    }
    const struct save_map *sm = find_save_map_by_inode(&opened);
    if (sm) {
        (void)raw_svc(__NR_close, (int)result, 0, 0, 0, 0, 0);
        result = raw_svc(__NR_openat, AT_FDCWD, (long)sm->to,
                         flags | O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
        if (result >= 0 && !matches((int)result, &sm->guest)) {
            (void)raw_svc(__NR_close, (int)result, 0, 0, 0, 0, 0);
            result = -ESTALE;
        }
        if (result >= 0) __atomic_fetch_add((unsigned int *)&sm->opens, 1, __ATOMIC_RELAXED);
        return result;
    }
    const struct expansion *obb = !(flags & O_PATH) ? expansion_for(&opened) : NULL;
    if (obb) {
        __atomic_fetch_add(&expansion_reads, 1, __ATOMIC_RELAXED);
        (void)raw_svc(__NR_close, (int)result, 0, 0, 0, 0, 0);
        long open_flags = obb->has_source_fd ? (flags & ~O_NOFOLLOW) : (flags | O_NOFOLLOW);
        result = raw_svc(__NR_openat, AT_FDCWD, (long)obb->target,
                         open_flags, 0, 0, 0);
        if (result >= 0 && !matches((int)result, &obb->source)) {
            (void)raw_svc(__NR_close, (int)result, 0, 0, 0, 0, 0);
            result = -ESTALE;
        }
    }
    return result;
}

static __attribute__((noinline)) long handle_openat(const unsigned long *args, int from_linker) {
    int flags = (int)args[2];
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)(int)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    int read_only = !(flags & (O_ACCMODE | O_CREAT | O_TRUNC));
    if (!read_only) {
        if (is_readonly_apk_path(args[1]) || is_readonly_apk_path((unsigned long)path)) {
            return -EACCES;
        }
        if (is_expansion_at(dirfd, path)) {
            // Unity/.NET File.Open(path, FileMode.Open) defaults to O_RDWR (and
            // OpenOrCreate adds O_CREAT) even when only reading an asset pack
            // (e.g. H3VR2 footlong.base.hdog). Downgrade non-truncating O_RDWR
            // / O_RDONLY|O_CREAT opens on mounted expansions to O_RDONLY while
            // keeping write/truncate attempts rejected.
            int acc = flags & O_ACCMODE;
            if ((acc == O_RDONLY || acc == O_RDWR) && !(flags & (O_TRUNC | O_APPEND))) {
                flags = (flags & ~(O_ACCMODE | O_CREAT)) | O_RDONLY;
                read_only = 1;
            } else {
                return -EACCES;
            }
        }
    }
    long result = raw_svc(__NR_openat, dirfd, path, flags, (long)args[3], 0, 0);
    if (result < 0 || !read_only) return result;
    return redirect_opened_fd(result, flags, from_linker);
}

static __attribute__((noinline)) long handle_statx(const unsigned long *args, int from_linker) {
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)(int)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    long probe_flags = (long)(args[2] & (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH));
    struct stat resolved;
    long rc = raw_svc(__NR_newfstatat, dirfd, path, (long)&resolved, probe_flags, 0, 0);
    if (!rc) {
        long nofollow_flags = ((long)args[2] & ~AT_EMPTY_PATH) | AT_SYMLINK_NOFOLLOW;
        const struct linker_map *lm = from_linker ? linker_map_for(&resolved) : NULL;
        const struct save_map *sm = find_save_map_by_inode(&resolved);
        const struct expansion *obb = expansion_for(&resolved);
        if (lm) {
            return raw_svc(__NR_statx, AT_FDCWD, (long)lm->to, nofollow_flags,
                           (long)args[3], (long)args[4], 0);
        }
        if (sm) {
            return raw_svc(__NR_statx, AT_FDCWD, (long)sm->to, nofollow_flags,
                           (long)args[3], (long)args[4], 0);
        }
        if (obb) {
            __atomic_fetch_add(&expansion_stats, 1, __ATOMIC_RELAXED);
            if (obb->has_source_fd)
                return raw_svc(__NR_statx, obb->source_fd, (long)"", AT_EMPTY_PATH,
                               (long)args[3], (long)args[4], 0);
            return raw_svc(__NR_statx, AT_FDCWD, (long)obb->target, nofollow_flags,
                           (long)args[3], (long)args[4], 0);
        }
    }
    return raw_svc(__NR_statx, dirfd, path, (long)args[2],
                   (long)args[3], (long)args[4], 0);
}

static __attribute__((noinline)) long handle_path0(int nr, const unsigned long *args) {
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[0], mapped);
    long path = rw ? (long)mapped : (long)args[0];
    if (nr == __NR_truncate &&
        (is_readonly_apk_path(args[0]) || is_readonly_apk_path((unsigned long)path) ||
         is_expansion_at(AT_FDCWD, path))) {
        return -EACCES;
    }
    return raw_svc(nr, path, (long)args[1], 0, 0, 0, 0);
}

static __attribute__((noinline)) long handle_getcwd(const unsigned long *args) {
    long rc = raw_svc(__NR_getcwd, (long)args[0], (long)args[1], 0, 0, 0, 0);
    if (rc > 0 && valid_user_ptr(args[0]) && args[1] > 0) {
        char raw[SC_BUF_MAX];
        char rev[SC_BUF_MAX];
        size_t len = strnlen((const char *)args[0], SC_BUF_MAX - 1);
        memcpy(raw, (const char *)args[0], len);
        raw[len] = '\0';
        int rev_len = reverse_translate_path(raw, len, rev);
        if (rev_len > 0) {
            size_t need = (size_t)rev_len + 1;
            if (need > (size_t)args[1]) return -ERANGE;
            memcpy((void *)args[0], rev, need);
            return (long)need;
        }
    }
    return rc;
}

static __attribute__((noinline)) long handle_inotify_watch(const unsigned long *args) {
    char mapped[SC_BUF_MAX];
    if (rewrite_save_path(args[1], mapped))
        return raw_svc(__NR_inotify_add_watch, (long)args[0], (long)mapped, (long)args[2], 0, 0, 0);
    return raw_svc(__NR_inotify_add_watch, (long)args[0], (long)args[1], (long)args[2], 0, 0, 0);
}

static __attribute__((noinline)) long handle_symlinkat(const unsigned long *args) {
    char target_mapped[SC_BUF_MAX];
    char link_mapped[SC_BUF_MAX];
    int target_rw = rewrite_save_path(args[0], target_mapped);
    int link_rw = rewrite_save_path(args[2], link_mapped);
    long target = target_rw ? (long)target_mapped : (long)args[0];
    long newdirfd = link_rw ? AT_FDCWD : (long)(int)args[1];
    long linkpath = link_rw ? (long)link_mapped : (long)args[2];
    if (is_readonly_apk_path(args[2]) || is_readonly_apk_path((unsigned long)linkpath)) {
        return -EACCES;
    }
    return raw_svc(__NR_symlinkat, target, newdirfd, linkpath, 0, 0, 0);
}

static __attribute__((noinline)) long handle_openat2(const unsigned long *args, int from_linker) {
    if (!valid_user_ptr(args[2])) return -EFAULT;
    if (args[3] < sizeof(struct sc_open_how)) return -EINVAL;
    struct sc_open_how how;
    memcpy(&how, (const void *)args[2], sizeof(how));
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)(int)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    int flags = (int)how.flags;
    int read_only = !(flags & (O_ACCMODE | O_CREAT | O_TRUNC));
    if (!read_only) {
        if (is_readonly_apk_path(args[1]) || is_readonly_apk_path((unsigned long)path)) {
            return -EACCES;
        }
        if (is_expansion_at(dirfd, path)) {
            int acc = flags & O_ACCMODE;
            if ((acc == O_RDONLY || acc == O_RDWR) && !(flags & (O_TRUNC | O_APPEND))) {
                flags = (flags & ~(O_ACCMODE | O_CREAT)) | O_RDONLY;
                how.flags = (uint64_t)flags;
                read_only = 1;
            } else {
                return -EACCES;
            }
        }
    }
    // Zygote's seccomp filter on Android 16 may block openat2; when resolve == 0,
    // dispatch directly through the allowed openat syscall.
    long result = (how.resolve == 0)
        ? raw_svc(__NR_openat, dirfd, path, flags, (long)how.mode, 0, 0)
        : raw_svc(__NR_openat2, dirfd, path, (long)&how, sizeof(how), 0, 0);
    if (result < 0 || !read_only) return result;
    return redirect_opened_fd(result, flags, from_linker);
}

static __attribute__((noinline)) long handle_readlinkat(const unsigned long *args) {
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)(int)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    long rc = raw_svc(__NR_readlinkat, dirfd, path, (long)args[2], (long)args[3], 0, 0);
    if (rc > 0 && rc < SC_BUF_MAX && valid_user_ptr(args[2]) && (size_t)args[3] > 0) {
        char tmp[SC_BUF_MAX];
        char rev[SC_BUF_MAX];
        size_t got = (size_t)rc;
        memcpy(tmp, (const void *)args[2], got);
        tmp[got] = '\0';
        int rev_len = reverse_translate_path(tmp, got, rev);
        if (rev_len > 0) {
            size_t copy = (size_t)rev_len < (size_t)args[3] ? (size_t)rev_len : (size_t)args[3];
            memcpy((void *)args[2], rev, copy);
            return (long)copy;
        }
    }
    return rc;
}

static __attribute__((noinline)) long handle_path_at(int nr, const unsigned long *args) {
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[1], mapped);
    long dirfd = rw ? AT_FDCWD : (long)(int)args[0];
    long path = rw ? (long)mapped : (long)args[1];
    int ro_apk = is_readonly_apk_path(args[1]) || is_readonly_apk_path((unsigned long)path);
    if ((nr == __NR_faccessat || nr == __NR_faccessat2) &&
        ((int)args[2] & W_OK) && (ro_apk || is_expansion_at(dirfd, path))) {
        return -EACCES;
    }
    if ((nr == __NR_unlinkat || nr == __NR_utimensat || nr == __NR_mkdirat) &&
        (ro_apk || (nr != __NR_mkdirat && is_expansion_at(dirfd, path)))) {
        return -EACCES;
    }
    if ((nr == __NR_fchmodat || nr == __NR_fchmodat2 || nr == __NR_fchownat) &&
        (ro_apk || is_expansion_at(dirfd, path))) {
        return -EPERM;
    }
    if (nr == __NR_faccessat2 && (long)args[3] == 0) {
        return raw_svc(__NR_faccessat, dirfd, path, (long)args[2], 0, 0, 0);
    }
    if (nr == __NR_fchmodat2 && (long)args[3] == 0) {
        return raw_svc(__NR_fchmodat, dirfd, path, (long)args[2], 0, 0, 0);
    }
    return raw_svc(nr, dirfd, path, (long)args[2], (long)args[3], 0, 0);
}

static void format_proc_fd(char buf[48], int fd) {
    static const char kPrefix[] = "/proc/self/fd/";
    size_t pos = sizeof(kPrefix) - 1U;
    memcpy(buf, kPrefix, pos);
    char rev[16];
    size_t rlen = 0;
    unsigned int v = (unsigned int)fd;
    do {
        rev[rlen++] = (char)('0' + (v % 10U));
        v /= 10U;
    } while (v != 0U && rlen < sizeof(rev));
    while (rlen > 0U) buf[pos++] = rev[--rlen];
    buf[pos] = '\0';
}

static __attribute__((noinline)) long handle_fchmod(const unsigned long *args) {
    int fd = (int)args[0];
    if (fd >= 0) {
        char fd_link[48];
        char target[SC_BUF_MAX];
        format_proc_fd(fd_link, fd);
        long rl = raw_svc(__NR_readlinkat, AT_FDCWD, (long)fd_link,
                          (long)target, (long)(sizeof(target) - 1U), 0, 0);
        if (rl > 0) {
            target[rl < (long)sizeof(target) ? rl : (long)(sizeof(target) - 1U)] = '\0';
            if (is_readonly_apk_path((unsigned long)target)) return -EPERM;
        }
    }
    return raw_svc(__NR_fchmod, (long)fd, (long)args[1], 0, 0, 0, 0);
}

static __attribute__((noinline)) long handle_xattr(int nr, const unsigned long *args) {
    char mapped[SC_BUF_MAX];
    int rw = rewrite_save_path(args[0], mapped);
    long path = rw ? (long)mapped : (long)args[0];
    return raw_svc(nr, path, (long)args[1], (long)args[2], (long)args[3], 0, 0);
}

static __attribute__((noinline)) long handle_dual_path(int nr, const unsigned long *args) {
    char old_mapped[SC_BUF_MAX], new_mapped[SC_BUF_MAX];
    int old_rw = rewrite_save_path(args[1], old_mapped);
    int new_rw = rewrite_save_path(args[3], new_mapped);
    long old_dir = old_rw ? AT_FDCWD : (long)(int)args[0];
    long old_p = old_rw ? (long)old_mapped : (long)args[1];
    long new_dir = new_rw ? AT_FDCWD : (long)(int)args[2];
    long new_p = new_rw ? (long)new_mapped : (long)args[3];
    if (is_readonly_apk_path(args[1]) || is_readonly_apk_path((unsigned long)old_p) ||
        is_readonly_apk_path(args[3]) || is_readonly_apk_path((unsigned long)new_p)) {
        return -EACCES;
    }
    if ((nr == __NR_renameat || nr == __NR_renameat2) &&
        (is_expansion_at(old_dir, old_p) || is_expansion_at(new_dir, new_p))) {
        return -EACCES;
    }
    long rflags = (nr == __NR_renameat2 || nr == __NR_linkat) ? (long)args[4] : 0;
    return raw_svc(nr, old_dir, old_p, new_dir, new_p, rflags, 0);
}

static void handle_sigaction_trap(unsigned long *args) {
    long signum = (long)args[0];
    if (signum == SIGSYS) {
        if (valid_user_ptr(args[1])) {
            const struct k_sigaction *in = (const struct k_sigaction *)args[1];
            guest_sigsys_handler = in->handler;
            guest_sigsys_flags = in->flags;
            guest_sigsys_set = 1;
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
        if (info->si_code == SYS_SECCOMP && context != NULL) {
            ucontext_t *f = (ucontext_t *)context;
            if ((uintptr_t)f->uc_mcontext.pc == (uintptr_t)raw_svc_resume) {
                f->uc_mcontext.regs[0] = (unsigned long)(-ENOSYS);
                return;
            }
        }
        if (guest_sigsys_set) {
            if (guest_sigsys_handler == (unsigned long)SIG_IGN) return;
            if (guest_sigsys_handler > 1UL) {
                if (guest_sigsys_flags & SA_SIGINFO) {
                    ((void (*)(int, siginfo_t *, void *))guest_sigsys_handler)(sig, info, context);
                } else {
                    ((void (*)(int))guest_sigsys_handler)(sig);
                }
                return;
            }
        }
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
    int from_linker = (linker_map_count > 0)
        && is_linker_pc(strip_tbi((unsigned long)frame->uc_mcontext.pc));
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
        args[0] = (unsigned long)handle_newfstatat(args, from_linker);
    } else if (nr == __NR_statx) {
        args[0] = (unsigned long)handle_statx(args, from_linker);
    } else if (nr == __NR_openat) {
        args[0] = (unsigned long)handle_openat(args, from_linker);
    } else if (nr == __NR_openat2) {
        args[0] = (unsigned long)handle_openat2(args, from_linker);
    } else if (nr == __NR_readlinkat) {
        args[0] = (unsigned long)handle_readlinkat(args);
    } else if (nr == __NR_mkdirat || nr == __NR_unlinkat || nr == __NR_faccessat ||
               nr == __NR_faccessat2 || nr == __NR_fchmodat || nr == __NR_fchmodat2 ||
               nr == __NR_fchownat || nr == __NR_utimensat) {
        args[0] = (unsigned long)handle_path_at(nr, args);
    } else if (nr == __NR_statfs || nr == __NR_truncate || nr == __NR_chdir) {
        args[0] = (unsigned long)handle_path0(nr, args);
    } else if (nr == __NR_fchmod) {
        args[0] = (unsigned long)handle_fchmod(args);
    } else if (nr == __NR_getxattr || nr == __NR_lgetxattr) {
        args[0] = (unsigned long)handle_xattr(nr, args);
    } else if (nr == __NR_getcwd) {
        args[0] = (unsigned long)handle_getcwd(args);
    } else if (nr == __NR_inotify_add_watch) {
        args[0] = (unsigned long)handle_inotify_watch(args);
    } else if (nr == __NR_symlinkat) {
        args[0] = (unsigned long)handle_symlinkat(args);
    } else if (nr == __NR_renameat || nr == __NR_renameat2 || nr == __NR_linkat) {
        args[0] = (unsigned long)handle_dual_path(nr, args);
    } else if (nr == __NR_clone) {
        // Convert vfork()/posix_spawn() clone into COW fork() so interactive
        // built-in shell execve never deadlocks a frozen parent.
        unsigned long cf = args[0] & ~0x4900UL;
        long rc = raw_svc(__NR_clone, (long)cf, 0L, (long)args[2],
                          (long)args[3], (long)args[4], 0L);
        args[0] = (unsigned long)rc;
        if (rc == 0 && args[1] != 0UL) {
            frame->uc_mcontext.sp = args[1];
        }
    } else if (nr == __NR_execve) {
        args[0] = (unsigned long)handle_execve_trap(args[0],
                                                    (const char *const *)args[1],
                                                    (const char *const *)args[2]);
    } else if (nr == __NR_execveat) {
        args[0] = (unsigned long)handle_execve_trap(args[1],
                                                    (const char *const *)args[2],
                                                    (const char *const *)args[3]);
    } else {
        args[0] = (unsigned long)raw_svc(nr, (long)args[0], (long)args[1], (long)args[2],
                                          (long)args[3], (long)args[4], (long)args[5]);
    }
    errno = saved;
}

#ifdef XRDROID_SECCOMP_SINGLE_TU
#include "seccomp_exec.c"
#endif
