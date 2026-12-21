// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/android/manifest.h"
#include "xr_library.h"
#include "common/platform/android/jni.h"

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/audit.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>

namespace {
// Only in the isolated inspector or dedicated game process. Android's existing filter and UID
// restrictions stay in force. Reject partial synchronization, including a
// positive conflicting TID. Never silently fall back to a single thread.
void restrict_process() {
#if defined(__aarch64__)
  sock_filter rules[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_execve, 3, 0),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_execveat, 2, 0),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ptrace, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM)
  };
  sock_fprog program{static_cast<unsigned short>(std::size(rules)), rules};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
    throw std::runtime_error(std::string("no_new_privs: ") + strerror(errno));
  const long result = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &program);
  if (result < 0) throw std::runtime_error(std::string("seccomp TSYNC: ") + strerror(errno));
  if (result > 0) throw std::runtime_error("seccomp TSYNC conflict: " + std::to_string(result));
#else
  throw std::runtime_error("Unsupported inspector ABI");
#endif
}

std::string entry_point(int fd) {
  struct stat st{};
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0)
    throw std::runtime_error("Invalid APK descriptor");
  const auto size = static_cast<size_t>(st.st_size);
  void* data = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (data == MAP_FAILED) throw std::runtime_error("Cannot map APK");
  struct Mapping {
    void* data;
    size_t size;
    ~Mapping() { munmap(data, size); }
  } mapping{data, size};
  const auto manifest = venture::android::read_apk({static_cast<const uint8_t*>(data), size});
  return venture::xr_library::resolve_entry(manifest).name;
}
}  // namespace

extern "C" JNIEXPORT jstring JNICALL Java_com_xrdroid_venture_XrInspector_inspect(
    JNIEnv* env, jclass, jint fd) {
  try {
    restrict_process();
    return venture::android::java_string(env, entry_point(fd));
  } catch (const std::exception& e) {
    env->ThrowNew(env->FindClass("java/io/IOException"), (std::string("Inspector: ") + e.what()).c_str());
    return nullptr;
  }
}

extern "C" JNIEXPORT void JNICALL Java_com_xrdroid_venture_XrComponentFactory_restrictProcess(
    JNIEnv* env, jclass) {
  try { restrict_process(); }
  catch (const std::exception& e) { env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), (std::string("Game: ") + e.what()).c_str()); }
}
