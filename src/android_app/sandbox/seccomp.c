// ARM64 Android guest policy. Loaded only in the dedicated stub process.
#include <android/log.h>
#include <errno.h>
#include <jni.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

// Port of sanbuff-cpp native/restored/libnative/src/0033502c_FUN_0033502c.c.
// TSYNC returns the offending TID on partial failure. A thread-only fallback
// would leave existing Android worker threads outside the guest policy.
static int install_filter(struct sock_fprog *program) {
    if (prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) < 0) return errno;
    long result = syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, program);
    if (result < 0) return errno;
    return result == 0 ? 0 : EBUSY;
}

#define DENY_CALL(number) \
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (number), 0, 1), \
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES)

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_StubActivity_installGuestFilter(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    struct sock_filter rules[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        DENY_CALL(__NR_execve),
        DENY_CALL(__NR_execveat),
        DENY_CALL(__NR_ptrace),
        DENY_CALL(__NR_process_vm_readv),
        DENY_CALL(__NR_process_vm_writev),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog program = {
        .len = sizeof(rules) / sizeof(rules[0]),
        .filter = rules,
    };
    int error = install_filter(&program);
    // An empty pathname can never execute. With the filter it must fail
    // before path lookup, even on devices already using Android seccomp.
    if (!error && (syscall(__NR_execve, "", NULL, NULL) != -1 || errno != EACCES))
        error = EPROTO;
    if (error) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "Guest seccomp failed: %d", error);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/SecurityException"),
                         "Cannot enforce the guest seccomp policy");
        return;
    }
    __android_log_print(ANDROID_LOG_INFO, "XRdroid", "Guest seccomp TSYNC active, execve denied");
}

// sanbuff 00333c80, table 0034e8d8, entry 0 (openat).
// This layer is for the DEX stub's read-only APK view, not access control.
// Never dereference an untrusted pathname from a signal frame. Let the
// kernel resolve it under the calling thread's normal credentials first.
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <sys/stat.h>
#include <ucontext.h>
#include <limits.h>
#include <string.h>

static struct stat host_archive, guest_archive;
static char archive_path[PATH_MAX];
static struct sigaction previous_sys;
static int mounted, map_apk;
static unsigned int archive_reads, archive_stats;
enum { MAX_READERS = 32 };
static int readers[MAX_READERS], busy[MAX_READERS], clients[MAX_READERS];
static struct stat reader_info[MAX_READERS];
static unsigned int reader_count, exhausted;
// Populated before TSYNC, immutable once the process filter is installed.
struct expansion {
    struct stat marker, source;
    char path[PATH_MAX], target[PATH_MAX];
};
static struct expansion expansions[16];
static size_t expansion_count;
static unsigned int expansion_reads, expansion_stats;

static int same_file(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

// vdesk_rebind.c builds <virtual root>/<package>/files. Bind Android's
// actual directory identities before TSYNC. Both directory handles and
// absolute paths beneath host files (excluding /virtual and /venture) are
// redirected to the active game's private files directory.
static struct {
    struct stat host, guest;
    char from[PATH_MAX], to[PATH_MAX];
    size_t from_len, to_len;
    unsigned int opens, rewrites;
    int enabled;
} saves;

static int prepare_saves(const char *host, const char *guest) {
    if (mounted || saves.enabled) return EBUSY;
    if (strlcpy(saves.from, host, PATH_MAX) >= PATH_MAX ||
        strlcpy(saves.to, guest, PATH_MAX) >= PATH_MAX) return ENAMETOOLONG;
    saves.from_len = strlen(saves.from);
    while (saves.from_len > 1 && saves.from[saves.from_len - 1] == '/')
        saves.from[--saves.from_len] = '\0';
    saves.to_len = strlen(saves.to);
    while (saves.to_len > 1 && saves.to[saves.to_len - 1] == '/')
        saves.to[--saves.to_len] = '\0';
    if (lstat(saves.from, &saves.host) || lstat(saves.to, &saves.guest)) return errno;
    if (!S_ISDIR(saves.host.st_mode) || !S_ISDIR(saves.guest.st_mode) ||
        saves.guest.st_uid != getuid() || saves.host.st_uid != getuid() ||
        same_file(&saves.host, &saves.guest)) return EINVAL;
    saves.enabled = 1;
    return 0;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_GuestFactory_registerSaveDirectory(
        JNIEnv *env, jclass clazz, jstring from, jstring to) {
    (void)clazz;
    const char *host = (*env)->GetStringUTFChars(env, from, NULL);
    if (!host) return;
    const char *guest = (*env)->GetStringUTFChars(env, to, NULL);
    int error = guest ? prepare_saves(host, guest) : ENOMEM;
    (*env)->ReleaseStringUTFChars(env, from, host);
    if (!guest) return;
    (*env)->ReleaseStringUTFChars(env, to, guest);
    if (error) (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"),
                               "Invalid guest save directories");
}

static const struct expansion *expansion_for(const struct stat *st) {
    for (size_t i = 0; i < expansion_count; ++i)
        if (same_file(st, &expansions[i].marker)) return &expansions[i];
    return NULL;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_GuestFactory_registerExpansion(
        JNIEnv *env, jclass clazz, jstring marker, jstring source) {
    (void)clazz;
    if (mounted || expansion_count == sizeof expansions / sizeof expansions[0]) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "OBB table unavailable");
        return;
    }
    struct expansion *entry = &expansions[expansion_count];
    const char *path = (*env)->GetStringUTFChars(env, marker, NULL);
    if (!path) return;
    int invalid = strlcpy(entry->path, path, PATH_MAX) >= PATH_MAX;
    (*env)->ReleaseStringUTFChars(env, marker, path);
    const char *target = (*env)->GetStringUTFChars(env, source, NULL);
    if (!target) return;
    invalid |= strlcpy(entry->target, target, PATH_MAX) >= PATH_MAX;
    (*env)->ReleaseStringUTFChars(env, source, target);
    if (invalid || lstat(entry->path, &entry->marker) || lstat(entry->target, &entry->source) ||
        !S_ISREG(entry->marker.st_mode) || !S_ISREG(entry->source.st_mode) ||
        entry->marker.st_size || !entry->source.st_size || expansion_for(&entry->marker)) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "Invalid OBB mapping");
        return;
    }
    ++expansion_count;
}
// Port of sanbuff-cpp FUN_003357c4: single raw SVC helper whose return PC
// is allowed by the BPF layer so internal handler syscalls never re-trap.
extern long raw_svc(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
extern const char raw_svc_resume[];
__asm__(".text\n"
        ".balign 16\n"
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
        ".hidden raw_svc_resume\n"
        "raw_svc_resume:\n"
        "ret\n"
        ".size raw_svc, .-raw_svc\n");

// ARM64 TBI/Scudo pointer helpers (sanbuff-cpp 0033717c / 00337374).
static uintptr_t strip_tbi(unsigned long p) {
    return (uintptr_t)(p & 0x00ffffffffffffffULL);
}

static int valid_user_ptr(unsigned long p) {
    uintptr_t addr = strip_tbi(p);
    return addr > 0x1000UL && addr < 0x0001000000000000ULL;
}

// Kernel ABI for ARM64 rt_sigaction (sanbuff-cpp 00333c80 / 00337374).
struct k_sigaction {
    unsigned long handler;
    unsigned long flags;
    unsigned long restorer;
    unsigned long mask;
};

#define SIGSYS_BIT (1UL << (SIGSYS - 1))
static unsigned long guest_sigsys_handler;
static unsigned long guest_sigsys_flags;

static int rewrite_save_path(unsigned long raw_path, char out[PATH_MAX]) {
    if (!saves.enabled || !valid_user_ptr(raw_path)) return 0;
    const char *path = (const char *)raw_path;
    if (strncmp(path, saves.from, saves.from_len) != 0 || path[saves.from_len] != '/')
        return 0;
    const char *suffix = path + saves.from_len;
    // Never redirect Venture's own metadata or virtual guest store.
    if (strcmp(suffix, "/virtual") == 0 || strncmp(suffix, "/virtual/", 9) == 0 ||
        strcmp(suffix, "/venture") == 0 || strncmp(suffix, "/venture/", 9) == 0)
        return 0;
    size_t suffix_len = strlen(suffix);
    if (saves.to_len + suffix_len >= PATH_MAX) return 0;
    memcpy(out, saves.to, saves.to_len);
    memcpy(out + saves.to_len, suffix, suffix_len + 1);
    __atomic_fetch_add(&saves.rewrites, 1, __ATOMIC_RELAXED);
    return 1;
}

static void scrub_sigsys_handlers(void) {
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

static int matches(int fd, const struct stat *file) {
    struct stat st;
    return fstat(fd, &st) == 0 && st.st_dev == file->st_dev && st.st_ino == file->st_ino;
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
    if (rewrite_save_path(args[1], mapped)) {
        return raw_svc(__NR_newfstatat, AT_FDCWD, (long)mapped,
                       (long)out, (long)args[3], 0, 0);
    }
    // Never inspect caller memory in a signal handler for non-rewritten paths.
    struct stat resolved;
    long rc = raw_svc(__NR_newfstatat, (long)args[0], (long)args[1],
                      (long)&resolved, (long)args[3], 0, 0);
    const struct expansion *obb = !rc ? expansion_for(&resolved) : NULL;
    if (!rc && saves.enabled && same_file(&resolved, &saves.host)) {
        rc = raw_svc(__NR_newfstatat, AT_FDCWD, (long)saves.to, (long)out,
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
        rc = raw_svc(__NR_newfstatat, (long)args[0], (long)args[1], (long)out,
                     (long)args[3], 0, 0);
    }
    return rc;
}

static __attribute__((noinline)) long handle_openat(const unsigned long *args) {
    int flags = (int)args[2];
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[1], mapped)) {
        return raw_svc(__NR_openat, AT_FDCWD, (long)mapped,
                       flags, (long)args[3], 0, 0);
    }
    long result = raw_svc(__NR_openat, (long)args[0], (long)args[1], flags,
                          (long)args[3], 0, 0);
    int read_only = !(flags & (O_ACCMODE | O_CREAT | O_TRUNC));
    struct stat opened;
    int resolved = result >= 0 && fstat((int)result, &opened) == 0;
    const struct expansion *obb = (resolved && read_only) ? expansion_for(&opened) : NULL;
    if (resolved && read_only && saves.enabled && same_file(&opened, &saves.host)) {
        close((int)result);
        result = raw_svc(__NR_openat, AT_FDCWD, (long)saves.to,
                         flags | O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
        if (result >= 0 && !matches((int)result, &saves.guest)) {
            close((int)result);
            result = -ESTALE;
        }
        if (result >= 0) __atomic_fetch_add(&saves.opens, 1, __ATOMIC_RELAXED);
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

static __attribute__((noinline)) long handle_path_at(int nr, const unsigned long *args) {
    char mapped[PATH_MAX];
    if (rewrite_save_path(args[1], mapped))
        return raw_svc(nr, AT_FDCWD, (long)mapped, (long)args[2], (long)args[3], 0, 0);
    return raw_svc(nr, (long)args[0], (long)args[1], (long)args[2], (long)args[3], 0, 0);
}

static __attribute__((noinline)) long handle_rename(int nr, const unsigned long *args) {
    char old_mapped[PATH_MAX], new_mapped[PATH_MAX];
    int old_rw = rewrite_save_path(args[1], old_mapped);
    int new_rw = rewrite_save_path(args[3], new_mapped);
    long old_dir = old_rw ? AT_FDCWD : (long)args[0];
    long old_p = old_rw ? (long)old_mapped : (long)args[1];
    long new_dir = new_rw ? AT_FDCWD : (long)args[2];
    long new_p = new_rw ? (long)new_mapped : (long)args[3];
    long rflags = (nr == __NR_renameat2) ? (long)args[4] : 0;
    return raw_svc(nr, old_dir, old_p, new_dir, new_p, rflags, 0);
}

#define APK_TRAP 0x5852
static void archive_dispatch(int sig, siginfo_t *info, void *context) {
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
        errno = saved;
        return;
    }
    if (nr == __NR_rt_sigprocmask) {
        long how = (long)args[0];
        if (args[3] == 8) {
            // Update frame->uc_sigmask directly so rt_sigreturn preserves the
            // caller's mask change while always keeping SIGSYS unblocked.
            unsigned long cur = 0;
            memcpy(&cur, &frame->uc_sigmask, sizeof(cur));
            cur &= ~SIGSYS_BIT;
            if (valid_user_ptr(args[2])) {
                memcpy((void *)args[2], &cur, sizeof(cur));
            }
            if (valid_user_ptr(args[1])) {
                unsigned long req = 0;
                memcpy(&req, (const void *)args[1], sizeof(req));
                if (how == SIG_BLOCK) cur |= req;
                else if (how == SIG_UNBLOCK) cur &= ~req;
                else if (how == SIG_SETMASK) cur = req;
                else {
                    args[0] = (unsigned long)(-EINVAL);
                    errno = saved;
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
        errno = saved;
        return;
    }
    if (nr == __NR_rt_sigsuspend) {
        if (args[1] == 8 && valid_user_ptr(args[0])) {
            unsigned long mask = 0;
            memcpy(&mask, (const void *)args[0], sizeof(mask));
            mask &= ~SIGSYS_BIT;
            args[0] = (unsigned long)raw_svc(__NR_rt_sigsuspend, (long)&mask, 8, 0, 0, 0, 0);
        } else {
            args[0] = (unsigned long)raw_svc(__NR_rt_sigsuspend, (long)args[0], (long)args[1],
                                              0, 0, 0, 0);
        }
        errno = saved;
        return;
    }
    if (nr == __NR_newfstatat) {
        args[0] = (unsigned long)handle_newfstatat(args);
        errno = saved;
        return;
    }
    if (nr == __NR_openat) {
        args[0] = (unsigned long)handle_openat(args);
        errno = saved;
        return;
    }
    if (nr == __NR_mkdirat || nr == __NR_unlinkat || nr == __NR_faccessat) {
        args[0] = (unsigned long)handle_path_at(nr, args);
        errno = saved;
        return;
    }
    if (nr == __NR_renameat || nr == __NR_renameat2) {
        args[0] = (unsigned long)handle_rename(nr, args);
        errno = saved;
        return;
    }
    args[0] = (unsigned long)raw_svc(nr, (long)args[0], (long)args[1], (long)args[2],
                                      (long)args[3], (long)args[4], (long)args[5]);
    errno = saved;
}

// Port of FUN_00335138 with SIGSYS mask protection and unified raw_svc_resume allow check.
// The architecture check is already installed in the first TSYNC layer.
static int mount_archive(const char *host, const char *guest, unsigned int count, int native_activity) {
    if (mounted) return strcmp(archive_path, guest) == 0 ? 0 : EBUSY;
    if (strlcpy(archive_path, guest, sizeof archive_path) >= sizeof archive_path) return ENAMETOOLONG;
    if (stat(host, &host_archive) || lstat(guest, &guest_archive)) return errno;
    // NativeActivity without expansions keeps its normal Android APK view.
    map_apk = !native_activity || expansion_count != 0;
    if (!S_ISREG(guest_archive.st_mode) || (guest_archive.st_mode & 0222)) return EINVAL;
    for (unsigned int i = 0; i < count; ++i) {
        int view = readers[i];
        char magic[4];
        if (!expansion_count || (fcntl(view, F_GETFL) & O_ACCMODE) != O_RDONLY ||
            pread(view, magic, 4, 0) != 4 || memcmp(magic, "PK\003\004", 4) ||
            fstat(view, &reader_info[i]) || !S_ISREG(reader_info[i].st_mode)) return EINVAL;
        clients[i] = -1;
    }
    reader_count = count;
    if (count) guest_archive = reader_info[0];
    uintptr_t svc_pc = (uintptr_t)raw_svc_resume;
    struct sock_filter rules[48];
    unsigned int n = 0;
    // Allow internal syscalls issued from raw_svc without re-trapping.
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer) + 4);
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(svc_pc >> 32), 0, 3);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer));
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)svc_pc, 0, 1);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    // Always protect SIGSYS from being blocked or replaced by guest code.
    static const unsigned int always_trap_nrs[] = {
        __NR_rt_sigaction, __NR_rt_sigprocmask, __NR_rt_sigsuspend, __NR_newfstatat
    };
    for (size_t i = 0; i < sizeof(always_trap_nrs) / sizeof(always_trap_nrs[0]); ++i) {
        rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, always_trap_nrs[i], 0, 1);
        rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
    }
    if (saves.enabled) {
        static const unsigned int save_nrs[] = {
            __NR_openat, __NR_mkdirat, __NR_unlinkat, __NR_faccessat, __NR_renameat, __NR_renameat2
        };
        for (size_t i = 0; i < sizeof(save_nrs) / sizeof(save_nrs[0]); ++i) {
            rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, save_nrs[i], 0, 1);
            rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
        }
    } else {
        rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_openat, 0, 3);
        rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2]));
        rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K,
                                                   O_ACCMODE | O_CREAT | O_TRUNC | O_PATH | O_DIRECTORY, 1, 0);
        rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
    }
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    struct sock_fprog program = {(unsigned short)n, rules};
    struct sigaction action = {.sa_sigaction = archive_dispatch, .sa_flags = SA_SIGINFO | SA_NODEFER};
    sigemptyset(&action.sa_mask);
    scrub_sigsys_handlers();
    if (sigaction(SIGSYS, &action, &previous_sys)) return errno;
    int error = install_filter(&program);
    if (error) {
        sigaction(SIGSYS, &previous_sys, NULL);
        return error;
    }
    scrub_sigsys_handlers();
    // Verify SIGSYS cannot be blocked or overwritten after filter installation.
    sigset_t block_set, cur_set;
    sigemptyset(&block_set);
    sigaddset(&block_set, SIGSYS);
    if (sigprocmask(SIG_BLOCK, &block_set, NULL) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: sigprocmask(SIG_BLOCK) errno=%d", errno);
        return EPROTO;
    }
    sigemptyset(&cur_set);
    if (sigprocmask(SIG_SETMASK, NULL, &cur_set) != 0 || sigismember(&cur_set, SIGSYS)) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: SIGSYS remained blocked");
        return EPROTO;
    }
    struct sigaction dummy, check_act;
    memset(&dummy, 0, sizeof(dummy));
    dummy.sa_handler = SIG_IGN;
    if (sigaction(SIGSYS, &dummy, &check_act) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: sigaction(SIGSYS) errno=%d", errno);
        return EPROTO;
    }
    int fd = open(host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    const struct stat *expected = map_apk ? &guest_archive : &host_archive;
    int ok = matches(fd, expected);
    close(fd);
    if (!ok) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: host APK open mismatch");
        return EPROTO;
    }
    struct stat host_archive_check;
    if (stat(host, &host_archive_check) || !same_file(&host_archive_check, expected)) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: host APK stat mismatch");
        return EPROTO;
    }
    // Prove unrelated paths still resolve normally, and errors survive
    // signal return. The absolute guest path must not map back to the host.
    fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    struct stat other;
    ok = fstat(fd, &other) == 0 && S_ISCHR(other.st_mode);
    close(fd);
    if (!ok || stat("/dev/null", &other) || !S_ISCHR(other.st_mode)) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: /dev/null");
        return EPROTO;
    }
    if (open("", O_RDONLY) != -1 || errno != ENOENT) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: open('') errno=%d", errno);
        return EPROTO;
    }
    if (stat("", &other) != -1 || errno != ENOENT) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: stat('') errno=%d", errno);
        return EPROTO;
    }
    if (!reader_count && (stat(guest, &other) || other.st_ino != guest_archive.st_ino)) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: guest APK stat");
        return EPROTO;
    }
    for (size_t i = 0; i < expansion_count; ++i) {
        const struct expansion *obb = &expansions[i];
        fd = open(obb->path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return errno;
        ok = matches(fd, &obb->source);
        close(fd);
        if (!ok || stat(obb->path, &other) || !same_file(&other, &obb->source) ||
            other.st_size != obb->source.st_size) {
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: OBB %zu", i);
            return EPROTO;
        }
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "OBB TRAP verified library inode, bytes=%lld",
                            (long long)other.st_size);
    }
    if (saves.enabled) {
        fd = open(saves.from, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
        if (fd < 0) return errno;
        ok = matches(fd, &saves.guest);
        close(fd);
        if (!ok || stat(saves.from, &other) || !same_file(&other, &saves.guest)) {
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: saves dir");
            return EPROTO;
        }
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "seccomp save directory TRAP verified (SIGSYS guard active)");
    }
    mounted = 1;
    return 0;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_GuestFactory_mountArchive(
        JNIEnv *env, jclass clazz, jstring host, jstring guest, jintArray views, jboolean native_activity) {
    (void)clazz;
    jsize count = (*env)->GetArrayLength(env, views);
    if (mounted || count > MAX_READERS) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "Invalid reader table");
        return;
    }
    if (count) (*env)->GetIntArrayRegion(env, views, 0, count, readers);
    if ((*env)->ExceptionCheck(env)) return;
    const char *src = (*env)->GetStringUTFChars(env, host, NULL);
    if (!src) return;
    const char *dst = (*env)->GetStringUTFChars(env, guest, NULL);
    int error = dst ? mount_archive(src, dst, count, native_activity) : ENOMEM;
    (*env)->ReleaseStringUTFChars(env, host, src);
    if (!dst) return;
    (*env)->ReleaseStringUTFChars(env, guest, dst);
    if (error) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "APK view failed: %d", error);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "APK view failed");
    } else if (map_apk) {
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "seccomp openat + newfstatat TRAP verified guest APK inode, /dev/null and ENOENT");
    }
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_GuestFactory_reportArchive(JNIEnv *env, jclass type) {
    (void)env;
    (void)type;
    if (reader_count)
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "Unity proxy readers=%u exhausted=%u",
            reader_count, __atomic_load_n(&exhausted, __ATOMIC_RELAXED));
    if (expansion_count)
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "OBB view openat=%u fstatat=%u (includes self-test)",
            __atomic_load_n(&expansion_reads, __ATOMIC_RELAXED), __atomic_load_n(&expansion_stats, __ATOMIC_RELAXED));
    if (saves.enabled)
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "Save dir view openat=%u rewrites=%u",
            __atomic_load_n(&saves.opens, __ATOMIC_RELAXED), __atomic_load_n(&saves.rewrites, __ATOMIC_RELAXED));
    __android_log_print(ANDROID_LOG_INFO, "XRdroid", "APK view openat=%u fstatat=%u (includes self-test)",
        __atomic_load_n(&archive_reads, __ATOMIC_RELAXED), __atomic_load_n(&archive_stats, __ATOMIC_RELAXED));
}
