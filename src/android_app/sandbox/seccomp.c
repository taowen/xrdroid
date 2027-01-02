// SPDX-License-Identifier: GPL-3.0-or-later
// ARM64 Android guest policy installation and JNI registration.
// Loaded only in the dedicated stub process.
#include "seccomp_internal.h"
#include <stdio.h>

SC_INTERNAL struct sigaction previous_sys;
SC_INTERNAL int mounted;
SC_INTERNAL struct expansion expansions[MAX_EXPANSIONS];
SC_INTERNAL size_t expansion_count;
SC_INTERNAL unsigned int expansion_reads;
SC_INTERNAL unsigned int expansion_stats;
SC_INTERNAL struct save_map save_maps[MAX_SAVE_MAPS];
SC_INTERNAL size_t save_map_count;
SC_INTERNAL struct exact_map exact_maps[MAX_EXACT_MAPS];
SC_INTERNAL size_t exact_map_count;
SC_INTERNAL struct ro_prefix ro_prefixes[MAX_RO_PREFIXES];
SC_INTERNAL size_t ro_prefix_count;
SC_INTERNAL struct linker_map linker_maps[MAX_LINKER_MAPS];
SC_INTERNAL size_t linker_map_count;
SC_INTERNAL struct pc_range linker_ranges[MAX_LINKER_RANGES];
SC_INTERNAL size_t linker_range_count;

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

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_installGuestFilter(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    struct sock_filter rules[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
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
    // Verify the filter is enforced before returning.
    if (!error && (syscall(__NR_process_vm_readv, -1, NULL, 0, NULL, 0, 0) != -1 || errno != EACCES))
        error = EPROTO;
    if (error) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "Guest seccomp failed: %d", error);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/SecurityException"),
                         "Cannot enforce the guest seccomp policy");
        return;
    }
    __android_log_print(ANDROID_LOG_INFO, "XRdroid", "Guest seccomp TSYNC active");
}

static void strip_trailing_slashes(char *path, size_t *len) {
    *len = strlen(path);
    while (*len > 1 && path[*len - 1] == '/') path[--(*len)] = '\0';
}

static int add_save_map(const char *host, const char *guest, int has_inode, int skip_venture) {
    if (mounted) return EBUSY;
    if (save_map_count == MAX_SAVE_MAPS) return ENOSPC;
    char from[PATH_MAX], to[PATH_MAX];
    size_t from_len = 0, to_len = 0;
    if (strlcpy(from, host, PATH_MAX) >= PATH_MAX ||
        strlcpy(to, guest, PATH_MAX) >= PATH_MAX) return ENAMETOOLONG;
    strip_trailing_slashes(from, &from_len);
    strip_trailing_slashes(to, &to_len);
    for (size_t i = 0; i < save_map_count; ++i) {
        if (strcmp(save_maps[i].from, from) == 0) return 0;
    }
    struct save_map *m = &save_maps[save_map_count];
    memset(m, 0, sizeof(*m));
    if (stat(to, &m->guest)) return errno;
    if (!S_ISDIR(m->guest.st_mode) || m->guest.st_uid != getuid()) return EINVAL;
    if (has_inode) {
        if (stat(from, &m->host)) return errno;
        if (!S_ISDIR(m->host.st_mode) || same_file(&m->host, &m->guest)) return EINVAL;
    }
    memcpy(m->from, from, from_len + 1);
    memcpy(m->to, to, to_len + 1);
    m->from_len = from_len;
    m->to_len = to_len;
    m->has_inode = has_inode;
    m->skip_venture = skip_venture;
    m->enabled = 1;
    ++save_map_count;
    return 0;
}

static int add_exact_map(const char *from, const char *to) {
    if (mounted) return EBUSY;
    if (exact_map_count == MAX_EXACT_MAPS) return ENOSPC;
    if (!from || !to || from[0] != '/' || to[0] != '/') return EINVAL;
    size_t from_len = strlen(from), to_len = strlen(to);
    if (from_len >= PATH_MAX || to_len >= PATH_MAX) return ENAMETOOLONG;
    for (size_t i = 0; i < exact_map_count; ++i) {
        if (strcmp(exact_maps[i].from, from) == 0) {
            memcpy(exact_maps[i].to, to, to_len + 1);
            exact_maps[i].to_len = to_len;
            return 0;
        }
    }
    struct exact_map *m = &exact_maps[exact_map_count++];
    memset(m, 0, sizeof(*m));
    memcpy(m->from, from, from_len + 1);
    memcpy(m->to, to, to_len + 1);
    m->from_len = from_len;
    m->to_len = to_len;
    m->enabled = 1;
    return 0;
}

static int add_ro_prefix(const char *path) {
    if (mounted) return EBUSY;
    if (ro_prefix_count == MAX_RO_PREFIXES) return ENOSPC;
    if (!path || path[0] != '/') return EINVAL;
    char norm[PATH_MAX];
    size_t len = 0;
    if (strlcpy(norm, path, PATH_MAX) >= PATH_MAX) return ENAMETOOLONG;
    strip_trailing_slashes(norm, &len);
    for (size_t i = 0; i < ro_prefix_count; ++i) {
        if (strcmp(ro_prefixes[i].path, norm) == 0) return 0;
    }
    struct ro_prefix *r = &ro_prefixes[ro_prefix_count++];
    memset(r, 0, sizeof(*r));
    memcpy(r->path, norm, len + 1);
    r->len = len;
    r->enabled = 1;
    return 0;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerReadOnlyPrefix(
        JNIEnv *env, jclass clazz, jstring path) {
    (void)clazz;
    const char *src = (*env)->GetStringUTFChars(env, path, NULL);
    if (!src) return;
    int error = add_ro_prefix(src);
    (*env)->ReleaseStringUTFChars(env, path, src);
    if (error) (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"),
                               "Invalid read-only path prefix");
}

static int prepare_saves(const char *host, const char *guest) {
    return add_save_map(host, guest, 1, 1);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerSaveDirectory(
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

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerPathPrefix(
        JNIEnv *env, jclass clazz, jstring from, jstring to, jboolean skip_venture) {
    (void)clazz;
    const char *src = (*env)->GetStringUTFChars(env, from, NULL);
    if (!src) return;
    const char *dst = (*env)->GetStringUTFChars(env, to, NULL);
    int error = dst ? add_save_map(src, dst, 0, skip_venture ? 1 : 0) : ENOMEM;
    (*env)->ReleaseStringUTFChars(env, from, src);
    if (!dst) return;
    (*env)->ReleaseStringUTFChars(env, to, dst);
    if (error) (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"),
                               "Invalid guest path prefix");
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerExactFile(
        JNIEnv *env, jclass clazz, jstring from, jstring to) {
    (void)clazz;
    const char *src = (*env)->GetStringUTFChars(env, from, NULL);
    if (!src) return;
    const char *dst = (*env)->GetStringUTFChars(env, to, NULL);
    int error = dst ? add_exact_map(src, dst) : ENOMEM;
    (*env)->ReleaseStringUTFChars(env, from, src);
    if (!dst) return;
    (*env)->ReleaseStringUTFChars(env, to, dst);
    if (error) (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"),
                               "Invalid exact file mapping");
}

static int add_linker_map(const char *guest_path, const char *host_path) {
    if (mounted) return EBUSY;
    if (linker_map_count == MAX_LINKER_MAPS) return ENOSPC;
    if (!guest_path || !host_path || guest_path[0] != '/' || host_path[0] != '/') return EINVAL;
    char from[PATH_MAX], to[PATH_MAX];
    if (strlcpy(from, guest_path, PATH_MAX) >= PATH_MAX ||
        strlcpy(to, host_path, PATH_MAX) >= PATH_MAX) return ENAMETOOLONG;
    for (size_t i = 0; i < linker_map_count; ++i) {
        if (strcmp(linker_maps[i].from, from) == 0) {
            return strcmp(linker_maps[i].to, to) == 0 ? 0 : EEXIST;
        }
    }
    struct linker_map *m = &linker_maps[linker_map_count];
    memset(m, 0, sizeof(*m));
    if (lstat(from, &m->guest)) return errno;
    if (!S_ISREG(m->guest.st_mode)) return EINVAL;
    if (stat(to, &m->host)) return errno;
    if (!S_ISREG(m->host.st_mode) || same_file(&m->guest, &m->host)) return EINVAL;
    strlcpy(m->from, from, PATH_MAX);
    strlcpy(m->to, to, PATH_MAX);
    m->enabled = 1;
    ++linker_map_count;
    return 0;
}

static void init_linker_ranges(void) {
    linker_range_count = 0;
    if (linker_map_count == 0) return;
    FILE *fp = fopen("/proc/self/maps", "re");
    if (!fp) {
        __android_log_print(ANDROID_LOG_WARN, "XRdroid",
                            "seccomp cannot open /proc/self/maps for linker64: %d", errno);
        return;
    }
    char line[PATH_MAX + 128];
    while (fgets(line, sizeof(line), fp) && linker_range_count < MAX_LINKER_RANGES) {
        unsigned long start = 0, end = 0;
        char perms[8] = {0};
        int path_off = 0;
        if (sscanf(line, "%lx-%lx %7s %*s %*s %*s %n", &start, &end, perms, &path_off) != 3) {
            continue;
        }
        if (perms[2] != 'x' || end <= start || path_off <= 0) continue;
        char *path = line + path_off;
        size_t len = strlen(path);
        while (len > 0 && (path[len - 1] == '\n' || path[len - 1] == '\r' || path[len - 1] == ' ')) {
            path[--len] = '\0';
        }
        const char *suffix = "/linker64";
        size_t slen = strlen(suffix);
        if (len >= slen && strcmp(path + len - slen, suffix) == 0) {
            linker_ranges[linker_range_count].start = (uintptr_t)start;
            linker_ranges[linker_range_count].end = (uintptr_t)end;
            ++linker_range_count;
        }
    }
    fclose(fp);
    __android_log_print(ANDROID_LOG_INFO, "XRdroid",
                        "seccomp linker64 ranges=%zu maps=%zu",
                        linker_range_count, linker_map_count);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerLinkerRedirect(
        JNIEnv *env, jclass clazz, jstring guest_so, jstring host_shim) {
    (void)clazz;
    const char *from = (*env)->GetStringUTFChars(env, guest_so, NULL);
    if (!from) return;
    const char *to = (*env)->GetStringUTFChars(env, host_shim, NULL);
    int error = to ? add_linker_map(from, to) : ENOMEM;
    (*env)->ReleaseStringUTFChars(env, guest_so, from);
    if (!to) return;
    (*env)->ReleaseStringUTFChars(env, host_shim, to);
    if (error) {
        __android_log_print(ANDROID_LOG_WARN, "XRdroid",
                            "registerLinkerRedirect failed: %d", error);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"),
                         "Invalid linker redirect");
    }
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerExpansion(
        JNIEnv *env, jclass clazz, jstring marker, jstring source) {
    (void)clazz;
    if (mounted || expansion_count == MAX_EXPANSIONS) {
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
    entry->has_source_fd = 0;
    entry->source_fd = -1;
    ++expansion_count;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_registerExpansionFd(
        JNIEnv *env, jclass clazz, jstring marker, jint fd) {
    (void)clazz;
    if (mounted || expansion_count == MAX_EXPANSIONS || fd < 0) {
        if (fd >= 0) close((int)fd);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "OBB table unavailable");
        return;
    }
    struct expansion *entry = &expansions[expansion_count];
    memset(entry, 0, sizeof(*entry));
    const char *path = (*env)->GetStringUTFChars(env, marker, NULL);
    if (!path) {
        close((int)fd);
        return;
    }
    int invalid = strlcpy(entry->path, path, PATH_MAX) >= PATH_MAX;
    (*env)->ReleaseStringUTFChars(env, marker, path);
    int n = snprintf(entry->target, PATH_MAX, "/proc/self/fd/%d", (int)fd);
    invalid |= (n <= 0 || n >= PATH_MAX);
    if (invalid || lstat(entry->path, &entry->marker) || fstat((int)fd, &entry->source) ||
        !S_ISREG(entry->marker.st_mode) || !S_ISREG(entry->source.st_mode) ||
        entry->marker.st_size || !entry->source.st_size || expansion_for(&entry->marker)) {
        close((int)fd);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "Invalid FD OBB mapping");
        return;
    }
    int probe = open(entry->target, O_RDONLY | O_CLOEXEC);
    int probe_ok = probe >= 0 && matches(probe, &entry->source);
    if (probe >= 0) close(probe);
    if (!probe_ok) {
        close((int)fd);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"), "Invalid FD OBB mapping");
        return;
    }
    entry->has_source_fd = 1;
    entry->source_fd = (int)fd;
    ++expansion_count;
}

static unsigned int build_archive_rules(struct sock_filter rules[128]) {
    uintptr_t svc_pc = (uintptr_t)raw_svc_resume;
    unsigned int n = 0;
    // Allow internal syscalls issued from raw_svc without re-trapping.
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                                              offsetof(struct seccomp_data, instruction_pointer) + 4);
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)(svc_pc >> 32), 0, 3);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                                              offsetof(struct seccomp_data, instruction_pointer));
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)svc_pc, 0, 1);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    // Report mode 0 for prctl(PR_GET_SECCOMP) (sanbuff-cpp vdesk_sc2_bpf.c).
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_prctl, 0, 4);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, PR_GET_SECCOMP, 0, 1);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | 0);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
    // Always protect SIGSYS from being blocked or replaced by guest code.
    static const unsigned int always_trap_nrs[] = {
        __NR_rt_sigaction, __NR_rt_sigprocmask, __NR_rt_sigsuspend,
        __NR_newfstatat, __NR_statx, __NR_execve, __NR_execveat
    };
    for (size_t i = 0; i < sizeof(always_trap_nrs) / sizeof(always_trap_nrs[0]); ++i) {
        rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, always_trap_nrs[i], 0, 1);
        rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
    }
    if (save_map_count > 0 || exact_map_count > 0 || linker_map_count > 0) {
        static const unsigned int save_nrs[] = {
            __NR_openat, __NR_openat2, __NR_mkdirat, __NR_unlinkat, __NR_faccessat, __NR_faccessat2,
            __NR_renameat, __NR_renameat2, __NR_readlinkat,
            __NR_symlinkat, __NR_linkat, __NR_truncate, __NR_statfs,
            __NR_fchmod, __NR_fchmodat, __NR_fchmodat2, __NR_fchownat,
            __NR_getxattr, __NR_lgetxattr,
            __NR_utimensat, __NR_inotify_add_watch,
            __NR_chdir, __NR_getcwd
        };
        for (size_t i = 0; i < sizeof(save_nrs) / sizeof(save_nrs[0]); ++i) {
            rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, save_nrs[i], 0, 1);
            rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
        }
    } else if (expansion_count > 0) {
        rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_openat, 0, 3);
        rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2]));
        rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K,
                                                   O_ACCMODE | O_CREAT | O_TRUNC | O_PATH | O_DIRECTORY, 1, 0);
        rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
    }
    // Trap vfork/posix_spawn clone (CLONE_VM set, CLONE_THREAD clear) so
    // interactive built-in shell execve never deadlocks a frozen parent.
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 4);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
                                              offsetof(struct seccomp_data, args[0]));
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x00000100U, 0, 2);
    rules[n++] = (struct sock_filter)BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, 0x00010000U, 1, 0);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | APK_TRAP);
    rules[n++] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    return n;
}

static int verify_archive_mount(void) {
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
    if (prctl(PR_GET_SECCOMP, 0, 0, 0, 0) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: PR_GET_SECCOMP != 0");
        return EPROTO;
    }
    struct stat other;
    struct statx stx;
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno;
    int ok = fstat(fd, &other) == 0 && S_ISCHR(other.st_mode);
    close(fd);
    if (!ok || stat("/dev/null", &other) || !S_ISCHR(other.st_mode)) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: /dev/null");
        return EPROTO;
    }
    if (open("", O_RDONLY) != -1 || errno != ENOENT || stat("", &other) != -1 || errno != ENOENT) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: ENOENT errno=%d", errno);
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
        memset(&stx, 0, sizeof(stx));
        long stx_rc = syscall(__NR_statx, AT_FDCWD, obb->path, 0, STATX_BASIC_STATS, &stx);
        if (stx_rc == 0) {
            if (stx.stx_size != (uint64_t)obb->source.st_size ||
                stx.stx_ino != (uint64_t)obb->source.st_ino) {
                __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: OBB statx %zu", i);
                return EPROTO;
            }
        } else if (errno != ENOSYS) {
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "seccomp self-test failed: OBB statx %zu errno=%d", i, errno);
            return EPROTO;
        }
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "OBB TRAP verified library inode, bytes=%lld",
                            (long long)other.st_size);
    }
    size_t dir_maps = 0, prefix_maps = 0;
    for (size_t i = 0; i < save_map_count; ++i) {
        const struct save_map *m = &save_maps[i];
        if (!m->enabled) continue;
        if (!m->has_inode) {
            ++prefix_maps;
            continue;
        }
        fd = open(m->from, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
        if (fd < 0) return errno;
        ok = matches(fd, &m->guest);
        close(fd);
        if (!ok || stat(m->from, &other) || !same_file(&other, &m->guest)) {
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid",
                                "seccomp self-test failed: save dir %zu (%s)", i, m->from);
            return EPROTO;
        }
        ++dir_maps;
    }
    for (size_t i = 0; i < exact_map_count; ++i) {
        const struct exact_map *em = &exact_maps[i];
        if (!em->enabled) continue;
        int efd = open(em->from, O_RDONLY | O_CLOEXEC);
        int tfd = open(em->to, O_RDONLY | O_CLOEXEC);
        if (efd < 0 || tfd < 0) {
            int err = errno;
            if (efd >= 0) close(efd);
            if (tfd >= 0) close(tfd);
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid",
                                "seccomp self-test failed: exact map open %s -> %s errno=%d",
                                em->from, em->to, err);
            return err;
        }
        char eb[256], tb[256];
        ssize_t en = read(efd, eb, sizeof(eb));
        ssize_t tn = read(tfd, tb, sizeof(tb));
        close(efd);
        close(tfd);
        if (en <= 0 || en != tn || memcmp(eb, tb, (size_t)en) != 0) {
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid",
                                "seccomp self-test failed: exact map mismatch %s (%zd vs %zd)",
                                em->from, en, tn);
            return EPROTO;
        }
    }
    if (dir_maps || prefix_maps || exact_map_count) {
        __android_log_print(ANDROID_LOG_INFO, "XRdroid",
                            "seccomp save isolation verified dirs=%zu prefixes=%zu exact=%zu (SIGSYS guard active)",
                            dir_maps, prefix_maps, exact_map_count);
    }
    if (linker_map_count > 0) {
        if (linker_range_count == 0) {
            __android_log_print(ANDROID_LOG_ERROR, "XRdroid",
                                "seccomp self-test failed: no executable linker64 mapping");
            return EPROTO;
        }
        for (size_t i = 0; i < linker_map_count; ++i) {
            const struct linker_map *lm = &linker_maps[i];
            if (!lm->enabled) continue;
            int lfd = open(lm->from, O_RDONLY | O_CLOEXEC);
            if (lfd < 0) return errno;
            ok = matches(lfd, &lm->guest);
            close(lfd);
            if (!ok || stat(lm->from, &other) || !same_file(&other, &lm->guest) ||
                other.st_size != lm->guest.st_size) {
                __android_log_print(ANDROID_LOG_ERROR, "XRdroid",
                                    "seccomp self-test failed: linker redirect leaked to libc for %s",
                                    lm->from);
                return EPROTO;
            }
        }
        __android_log_print(ANDROID_LOG_INFO, "XRdroid",
                            "seccomp linker64 redirects verified maps=%zu ranges=%zu",
                            linker_map_count, linker_range_count);
    }
    return 0;
}

// Port of FUN_00335138 with SIGSYS mask protection and unified raw_svc_resume allow check.
static int mount_virtual_fs(void) {
    if (mounted) return 0;
    init_linker_ranges();
    struct sock_filter rules[128];
    struct sock_fprog program = {(unsigned short)build_archive_rules(rules), rules};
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
    error = verify_archive_mount();
    if (error) return error;
    mounted = 1;
    return 0;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_mountVirtualFs(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    int error = mount_virtual_fs();
    if (error) {
        __android_log_print(ANDROID_LOG_ERROR, "XRdroid", "Virtual FS mount failed: %d", error);
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/lang/IllegalStateException"),
                         "Virtual FS mount failed");
    }
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxRuntime_reportVirtualFs(JNIEnv *env, jclass type) {
    (void)env;
    (void)type;
    if (expansion_count)
        __android_log_print(ANDROID_LOG_INFO, "XRdroid", "OBB view openat=%u fstatat=%u (includes self-test)",
            __atomic_load_n(&expansion_reads, __ATOMIC_RELAXED), __atomic_load_n(&expansion_stats, __ATOMIC_RELAXED));
    if (save_map_count > 0) {
        unsigned int total_opens = 0, total_rewrites = 0;
        size_t dir_maps = 0;
        for (size_t i = 0; i < save_map_count; ++i) {
            if (!save_maps[i].enabled) continue;
            if (save_maps[i].has_inode) ++dir_maps;
            total_opens += __atomic_load_n(&save_maps[i].opens, __ATOMIC_RELAXED);
            total_rewrites += __atomic_load_n(&save_maps[i].rewrites, __ATOMIC_RELAXED);
        }
        __android_log_print(ANDROID_LOG_INFO, "XRdroid",
                            "Save dir view dirs=%zu openat=%u rewrites=%u",
                            dir_maps, total_opens, total_rewrites);
    }
    if (linker_map_count > 0) {
        unsigned int total_hits = 0;
        for (size_t i = 0; i < linker_map_count; ++i) {
            if (!linker_maps[i].enabled) continue;
            total_hits += __atomic_load_n(&linker_maps[i].hits, __ATOMIC_RELAXED);
        }
        __android_log_print(ANDROID_LOG_INFO, "XRdroid",
                            "Linker redirect maps=%zu hits=%u",
                            linker_map_count, total_hits);
    }
}
