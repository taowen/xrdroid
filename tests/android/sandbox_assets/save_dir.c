// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone ARM64 Android test. Run in a fresh shell-owned directory.
#define XRDROID_SECCOMP_SINGLE_TU 1
#include "../../../src/android_app/sandbox/seccomp.c"
#include "../../../src/android_app/sandbox/seccomp_trap.c"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s (errno=%d)\n", __LINE__, #expr, errno); return 1; \
} } while (0)

int main(int argc, char **argv) {
    int obb_path = argc == 3 && !strcmp(argv[2], "obb");
    int obb_fd = argc == 3 && !strcmp(argv[2], "obb-fd");
    CHECK(argc == 2 || obb_path || obb_fd);
    int restore = !strcmp(argv[1], "restore");
    CHECK(restore || !strcmp(argv[1], "create"));
    if (!restore) {
        CHECK(!mkdir("host", 0700) && !mkdir("guest", 0700));
    }
    char from[PATH_MAX], to[PATH_MAX];
    CHECK(realpath("host", from) && realpath("guest", to));
    int anchor = -1;
    if (obb_path || obb_fd) {
        if (!restore) {
            CHECK(!close(open("marker.obb", O_CREAT | O_EXCL | O_WRONLY, 0600)));
            int source = open("library.obb", O_CREAT | O_EXCL | O_WRONLY, 0400);
            CHECK(source >= 0 && write(source, "obb", 3) == 3 && !close(source));
        }
        struct expansion *obb = &expansions[0];
        memset(obb, 0, sizeof(*obb));
        CHECK(realpath("marker.obb", obb->path));
        CHECK(!lstat(obb->path, &obb->marker) && obb->marker.st_size == 0);
        if (obb_fd) {
            anchor = open("library.obb", O_RDONLY | O_CLOEXEC);
            CHECK(anchor >= 0);
            CHECK(!fstat(anchor, &obb->source) && obb->source.st_size == 3);
            int n = snprintf(obb->target, PATH_MAX, "/proc/self/fd/%d", anchor);
            CHECK(n > 0 && n < PATH_MAX);
            obb->has_source_fd = 1;
            obb->source_fd = anchor;
        } else {
            CHECK(realpath("library.obb", obb->target));
            CHECK(!lstat(obb->target, &obb->source) && obb->source.st_size == 3);
        }
        expansion_count = 1;
    }
    int original = open(from, O_RDONLY | O_DIRECTORY);
    CHECK(original >= 0);
    CHECK(prepare_saves(from, from) == EINVAL);
    CHECK(!prepare_saves(from, to));
    int error = mount_virtual_fs();
    if (error) fprintf(stderr, "mount_virtual_fs error %d\n", error);
    CHECK(!error);
    CHECK(prctl(PR_GET_SECCOMP, 0, 0, 0, 0) == 0);
    if (obb_path || obb_fd) {
        CHECK(open("marker.obb", O_RDWR) == -1 && errno == EACCES);
        CHECK(unlink("marker.obb") == -1 && errno == EACCES);
        int expansion = open("marker.obb", O_RDONLY);
        char bytes[3];
        CHECK(expansion >= 0 && read(expansion, bytes, 3) == 3 && !memcmp(bytes, "obb", 3));
        if (obb_fd) {
            // Reopened fds must have independent seek offsets.
            int expansion2 = open("marker.obb", O_RDONLY);
            char bytes2[3];
            CHECK(expansion2 >= 0);
            CHECK(lseek(expansion, 1, SEEK_SET) == 1);
            CHECK(lseek(expansion2, 0, SEEK_CUR) == 0);
            CHECK(read(expansion2, bytes2, 3) == 3 && !memcmp(bytes2, "obb", 3));
            CHECK(read(expansion, bytes, 2) == 2 && !memcmp(bytes, "bb", 2));
            CHECK(!close(expansion2));
        }
        CHECK(!close(expansion));
        struct stat st;
        CHECK(!stat("marker.obb", &st) && st.st_size == 3 && same_file(&st, &expansions[0].source));
        struct statx stx;
        memset(&stx, 0, sizeof(stx));
        if (syscall(__NR_statx, AT_FDCWD, "marker.obb", 0, STATX_BASIC_STATS, &stx) == 0) {
            CHECK(stx.stx_size == 3 && stx.stx_ino == (uint64_t)expansions[0].source.st_ino);
        } else {
            CHECK(errno == ENOSYS);
        }
    }
    int dir = open(from, O_DIRECTORY | O_PATH | O_CLOEXEC);
    CHECK(dir >= 0 && matches(dir, &saves.guest));
    CHECK(matches(original, &saves.host));
    CHECK(fcntl(dir, F_GETFD) & FD_CLOEXEC);
    int rel = openat(AT_FDCWD, "host", O_RDONLY | O_DIRECTORY);
    CHECK(rel >= 0 && matches(rel, &saves.guest));
    CHECK(!close(rel));
    // Verify chdir into host path redirects to guest dir and getcwd reverse-translates.
    char start_cwd[PATH_MAX], cwd[PATH_MAX];
    CHECK(getcwd(start_cwd, sizeof(start_cwd)) != NULL);
    CHECK(!chdir(from));
    struct stat cwd_st;
    CHECK(!stat(".", &cwd_st) && same_file(&cwd_st, &saves.guest));
    CHECK(getcwd(cwd, sizeof(cwd)) != NULL && strcmp(cwd, from) == 0);
    CHECK(!chdir(start_cwd));
    if (!restore) {
        CHECK(!mkdirat(dir, "profile", 0700));
        int fd = openat(dir, "profile/tmp", O_CREAT | O_EXCL | O_WRONLY, 0600);
        CHECK(fd >= 0 && write(fd, "save", 4) == 4 && !fsync(fd) && !close(fd));
        CHECK(!renameat(dir, "profile/tmp", dir, "profile/save"));
    }
    struct stat disk, mapped;
    CHECK(!stat("guest/profile/save", &disk));
    CHECK(!fstatat(dir, "profile/save", &mapped, 0) && same_file(&disk, &mapped));
    CHECK(openat(original, "profile/save", O_RDONLY) == -1 && errno == ENOENT);
    int fd = openat(dir, "profile/save", O_RDONLY);
    char data[4];
    CHECK(fd >= 0 && read(fd, data, 4) == 4 && !memcmp(data, "save", 4) && !close(fd));
    if (restore) {
        CHECK(!unlinkat(dir, "profile/save", 0));
        CHECK(!unlinkat(dir, "profile", AT_REMOVEDIR));
        CHECK(stat("guest/profile/save", &disk) == -1 && errno == ENOENT);
    }
    CHECK(!close(original) && !close(dir));
    printf("PASS pid=%d phase=%s directory_TRAP=%u obb=%zu guest_data=save host_data=absent chdir_getcwd=OK\n",
           getpid(), argv[1], saves.opens, expansion_count);
    return 0;
}
