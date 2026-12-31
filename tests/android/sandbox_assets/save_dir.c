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
    CHECK(argc == 2 || (argc == 3 && !strcmp(argv[2], "obb")));
    int restore = !strcmp(argv[1], "restore");
    CHECK(restore || !strcmp(argv[1], "create"));
    if (!restore) {
        CHECK(!mkdir("host", 0700) && !mkdir("guest", 0700));
        CHECK(!close(open("host.apk", O_CREAT | O_EXCL | O_WRONLY, 0400)));
        CHECK(!close(open("guest.apk", O_CREAT | O_EXCL | O_WRONLY, 0400)));
    }
    char from[PATH_MAX], to[PATH_MAX], host[PATH_MAX], guest[PATH_MAX];
    CHECK(realpath("host", from) && realpath("guest", to));
    CHECK(realpath("host.apk", host) && realpath("guest.apk", guest));
    if (argc == 3) {
        if (!restore) {
            CHECK(!close(open("marker.obb", O_CREAT | O_EXCL | O_WRONLY, 0600)));
            int source = open("library.obb", O_CREAT | O_EXCL | O_WRONLY, 0400);
            CHECK(source >= 0 && write(source, "obb", 3) == 3 && !close(source));
        }
        struct expansion *obb = &expansions[0];
        CHECK(realpath("marker.obb", obb->path) && realpath("library.obb", obb->target));
        CHECK(!lstat(obb->path, &obb->marker) && !lstat(obb->target, &obb->source));
        CHECK(obb->marker.st_size == 0 && obb->source.st_size == 3);
        expansion_count = 1;
    }
    int original = open(from, O_RDONLY | O_DIRECTORY);
    CHECK(original >= 0);
    CHECK(prepare_saves(from, from) == EINVAL);
    CHECK(!prepare_saves(from, to));
    int error = mount_archive(host, guest, 0, 1);
    if (error) fprintf(stderr, "mount_archive error %d\n", error);
    CHECK(!error);
    int apk = open(host, O_RDONLY);
    CHECK(apk >= 0 && matches(apk, argc == 3 ? &guest_archive : &host_archive));
    CHECK(!close(apk));
    if (argc == 3) {
        int expansion = open("marker.obb", O_RDONLY);
        char bytes[3];
        CHECK(expansion >= 0 && read(expansion, bytes, 3) == 3 && !memcmp(bytes, "obb", 3));
        CHECK(!close(expansion));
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
    printf("PASS pid=%d phase=%s directory_TRAP=%u obb=%zu guest_data=save host_data=absent\n",
           getpid(), argv[1], saves.opens, expansion_count);
    return 0;
}
