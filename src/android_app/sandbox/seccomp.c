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
static int mounted;
static unsigned int archive_reads, archive_stats;
extern long archive_stat(int, const char *, struct stat *, int);
extern const char stat_resume[];
__asm__(".text\n"
        ".balign 16\n"
        ".hidden archive_stat\n"
        ".type archive_stat,%function\n"
        "archive_stat:\n"
        "mov x8, #79\n"
        "svc #0\n"
        ".hidden stat_resume\n"
        "stat_resume:\n"
        "ret\n"
        ".size archive_stat, .-archive_stat\n");

// One local openat instruction, with its return PC used by the filter.
// Return the raw kernel result, including negative errno, to the caller.
extern long archive_open(int, const char *, int, int);
extern const char archive_resume[];
__asm__(".text\n"
        ".balign 16\n"
        ".hidden archive_open\n"
        ".type archive_open,%function\n"
        "archive_open:\n"
        "mov x8, #56\n"
        "svc #0\n"
        ".hidden archive_resume\n"
        "archive_resume:\n"
        "ret\n"
        ".size archive_open, .-archive_open\n");

static int matches(int fd, const struct stat *file) {
    struct stat st;
    return fstat(fd, &st) == 0 && st.st_dev == file->st_dev && st.st_ino == file->st_ino;
}

#define APK_TRAP 0x5852
static void archive_dispatch(int sig, siginfo_t *info, void *context) {
    if (info->si_code != SYS_SECCOMP || info->si_errno != APK_TRAP ||
        (info->si_syscall != __NR_openat && info->si_syscall != __NR_newfstatat)) {
        if (previous_sys.sa_handler == SIG_IGN) return;
        if (previous_sys.sa_handler == SIG_DFL) _exit(128 + sig);
        if (previous_sys.sa_flags & SA_SIGINFO) previous_sys.sa_sigaction(sig, info, context);
        else previous_sys.sa_handler(sig);
        return;
    }
    int saved = errno;
    ucontext_t *frame = context;
    unsigned long *args = (unsigned long *)frame->uc_mcontext.regs;
    if (info->si_syscall == __NR_newfstatat) {
        struct stat *out = (struct stat *)args[2];
        // Never inspect caller memory in a signal handler.
        struct stat resolved;
        long rc = archive_stat(args[0], (const char *)args[1], &resolved, args[3]);
        if (!rc && resolved.st_dev == host_archive.st_dev && resolved.st_ino == host_archive.st_ino) {
            rc = archive_stat(AT_FDCWD, archive_path, out, AT_SYMLINK_NOFOLLOW);
            __atomic_fetch_add(&archive_stats, 1, __ATOMIC_RELAXED);
        } else if (!rc) {
            rc = archive_stat(args[0], (const char *)args[1], out, args[3]);
        }
        args[0] = rc;
        errno = saved;
        return;
    }
    int flags = args[2];
    long result = archive_open(args[0], (const char *)args[1], flags, args[3]);
    if (result >= 0 && matches(result, &host_archive)) {
        __atomic_fetch_add(&archive_reads, 1, __ATOMIC_RELAXED);
        close(result);
        result = archive_open(AT_FDCWD, archive_path, flags | O_NOFOLLOW, 0);
        if (result >= 0 && !matches(result, &guest_archive)) {
            close(result);
            result = -ESTALE;
        }
    }
    args[0] = result;
    errno = saved;
}

// Port of FUN_00335138 narrowed to one return PC per syscall for read-only opens and metadata.
// The architecture check is already installed in the first TSYNC layer.
static int mount_archive(const char *host, const char *guest) {
    if (mounted) return strcmp(archive_path, guest) == 0 ? 0 : EBUSY;
    if (strlcpy(archive_path, guest, sizeof archive_path) >= sizeof archive_path) return ENAMETOOLONG;
    if (stat(host, &host_archive) || lstat(guest, &guest_archive)) return errno;
    if (!S_ISREG(guest_archive.st_mode) || (guest_archive.st_mode & 0222)) return EINVAL;
    uintptr_t pc = (uintptr_t)archive_resume;
    uintptr_t stat_pc = (uintptr_t)stat_resume;
    struct sock_filter rules[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_newfstatat, 0, 4),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer) + 4),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, stat_pc >> 32, 0, 9),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)stat_pc, 8, 7),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_openat, 0, 7),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2])),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, O_ACCMODE | O_CREAT | O_TRUNC | O_PATH | O_DIRECTORY, 5, 0),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer) + 4),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, pc >> 32, 0, 2),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, instruction_pointer)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)pc, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog program = {sizeof rules / sizeof rules[0], rules};
    struct sigaction action = {.sa_sigaction = archive_dispatch, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSYS, &action, &previous_sys)) return errno;
    int error = install_filter(&program);
    if (error) {
        sigaction(SIGSYS, &previous_sys, NULL);
        return error;
    }
    int fd = open(host, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    int ok = matches(fd, &guest_archive);
    close(fd);
    if (!ok) return EPROTO;
    struct stat host_archive_check;
    if (stat(host, &host_archive_check) || host_archive_check.st_ino != guest_archive.st_ino) return EPROTO;
    // Prove unrelated paths still resolve normally, and errors survive
    // signal return. The absolute guest path must not map back to the host.
    fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    struct stat other;
    ok = fstat(fd, &other) == 0 && S_ISCHR(other.st_mode);
    close(fd);
    if (!ok || stat("/dev/null", &other) || !S_ISCHR(other.st_mode)) return EPROTO;
    if (open("", O_RDONLY) != -1 || errno != ENOENT) return EPROTO;
    if (stat("", &other) != -1 || errno != ENOENT) return EPROTO;
    if (stat(guest, &other) || other.st_ino != guest_archive.st_ino) return EPROTO;
    mounted = 1;
    return 0;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_GuestFactory_mountArchive(
        JNIEnv *env, jclass clazz, jstring host, jstring guest) {
    (void)clazz;
    const char *src = (*env)->GetStringUTFChars(env, host, NULL);
    if (!src) return;
    const char *dst = (*env)->GetStringUTFChars(env, guest, NULL);
    int error = dst ? mount_archive(src, dst) : ENOMEM;
    (*env)->ReleaseStringUTFChars(env, host, src);
    if (!dst) return;
    (*env)->ReleaseStringUTFChars(env, guest, dst);
    if (error) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "APK view failed: %d", error);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "APK view failed");
    } else {
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "seccomp openat + newfstatat TRAP verified guest APK inode, /dev/null and ENOENT");
    }
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_GuestFactory_reportArchive(JNIEnv *env, jclass type) {
    (void)env;
    (void)type;
    __android_log_print(ANDROID_LOG_INFO, "XRdroid", "APK view openat=%u fstatat=%u (includes self-test)",
        __atomic_load_n(&archive_reads, __ATOMIC_RELAXED), __atomic_load_n(&archive_stats, __ATOMIC_RELAXED));
}
