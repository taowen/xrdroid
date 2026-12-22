// Stub registry, compat state, crash log and host JNI cache.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

// 0x250d8c - global registry-enabled flag (0x145efc0).
void set_stub_registry_enabled(bool enabled) {
  g_stub_registry_enabled = enabled ? 1 : 0;
}

// 0x250dc0 - both art_layout.bin and compat.bin exist and are readable.
int stub_registry_ready() {
  char path[604] = {};
  if (!build_private_path("art_layout.bin", path, sizeof(path)))
    return 0;
  if (access(path, R_OK) != 0)
    return 0;
  if (!build_private_path("compat.bin", path, sizeof(path)))
    return 0;
  return access(path, R_OK) == 0 ? 1 : 0;
}

// 0x250e80 - take a blocking write lock on .gen.lock; the fd is the slot id.
int alloc_stub_slot() {
  char path[604] = {};
  if (!build_private_path(".gen.lock", path, sizeof(path)))
    return -1;
  int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0)
    return -1;
  struct flock fl {};
  fl.l_type = F_WRLCK;
  fl.l_whence = SEEK_SET;
  fl.l_start = 0;
  fl.l_len = 0;
  int rc;
  do {
    rc = fcntl(fd, F_SETLKW, &fl);
  } while (rc != 0 && errno == EINTR);
  if (rc != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

// 0x250f90 - unlock and close the slot fd.
void select_stub_slot(int slot) {
  if (slot < 0)
    return;
  struct flock fl {};
  fl.l_type = F_UNLCK;
  fl.l_whence = SEEK_SET;
  fl.l_pid = static_cast<pid_t>(slot);
  fcntl(slot, F_SETLK, &fl);
  close(slot);
}

// 0x24e378 - compat layer init; records the device API level when enabled.
void init_host_features() {
  if (g_compat_initialized)
    return;
  g_compat_initialized = 1;
  g_compat_capture_enabled = g_stub_registry_enabled;
  if (g_compat_capture_enabled) {
    g_compat_api_level = android_get_device_api_level();
    if (g_compat_api_level < 1)
      g_compat_api_level = 1;
    g_compat_version = 0;
  }
}

namespace {
void write_compat_header(const char* path) {
  struct CompatHeader {
    uint32_t magic;
    uint32_t version;
    int32_t api_level;
    int32_t field2;
    int32_t field3;
    int32_t field4;
    int32_t field5;
    int32_t field6;
    int32_t checksum;
  };
  CompatHeader h {};
  h.magic = 0x54504d43;  // "CMPT"
  h.version = 2;
  h.api_level = g_compat_api_level;
  h.field2 = g_compat_version;
  h.field3 = g_compat_extra[0];
  h.field4 = g_compat_extra[1];
  h.field5 = g_compat_extra[2];
  h.field6 = g_compat_extra[3];
  h.checksum = g_compat_api_level + g_compat_version + g_compat_extra[0] +
               g_compat_extra[1] + g_compat_extra[2] + g_compat_extra[3];
  char tmp[700];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  FILE* fp = fopen(tmp, "wb");
  if (!fp)
    return;
  size_t written = fwrite(&h, sizeof(h), 1, fp);
  fclose(fp);
  if (written != 1 || rename(tmp, path) != 0)
    remove(tmp);
}
}  // namespace

// 0x24e14c - write compat.bin when the compat layer is enabled.
void start_capture_thread() {
  if (g_compat_capture_enabled == 0)
    return;
  if (g_compat_initialized == 0)
    return;
  char path[604] = {};
  if (!build_private_path("compat.bin", path, sizeof(path)))
    return;
  write_compat_header(path);
}

// ---------------------------------------------------------------------------
// 0x2a5c08 / 0x2a5cdc - virtual permission worker latch.
// ---------------------------------------------------------------------------
namespace {
pthread_mutex_t g_perm_mutex = PTHREAD_MUTEX_INITIALIZER;   // DAT_017cade0
pthread_cond_t g_perm_cond = PTHREAD_COND_INITIALIZER;      // DAT_017cae0c
JavaVM* g_perm_vm = nullptr;                                // DAT_017cadd8
int g_perm_worker_ready = 0;                                // DAT_017cae08
int g_perm_worker_started = 0;

// 0x2a5cdc - attach a detached worker to the JavaVM and publish readiness.
void* virtual_permissions_worker(void*) {
  JavaVM* vm = g_perm_vm;
  JNIEnv* env = nullptr;
  if (vm && vm->AttachCurrentThread(&env, nullptr) == JNI_OK && env) {
    // 0x17c850 - permission callback probe; exceptions are cleared so the
    // main thread's JNI_OnLoad can consume the readiness latch.
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
  pthread_mutex_lock(&g_perm_mutex);
  g_perm_worker_ready = 1;
  pthread_cond_broadcast(&g_perm_cond);
  pthread_mutex_unlock(&g_perm_mutex);
  if (vm && env)
    vm->DetachCurrentThread();
  return nullptr;
}
}  // namespace

// 0x2a5c08 - starts the virtual-permission sync worker on first use.
int check_virtual_permissions(JNIEnv* env) {
  if (!env)
    return -1;
  if (g_perm_vm != nullptr)
    return 0;
  JavaVM* vm = nullptr;
  if (env->GetJavaVM(&vm) != JNI_OK || !vm)
    return -1;
  g_perm_vm = vm;
  pthread_t worker;
  if (pthread_create(&worker, nullptr, &virtual_permissions_worker, nullptr) != 0) {
    g_perm_vm = nullptr;
    return -1;
  }
  pthread_detach(worker);
  g_perm_worker_started = 1;
  return 0;
}

// 0x17cec4 - sandbox.stamp lease: timestamp must be within 86400 s.
bool check_sandbox_stamp() {
  char path[260];
  snprintf(path, sizeof(path), "/data/user/%d/com.vdesk/files/sandbox.stamp",
           static_cast<int>(getuid() / 100000));
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return false;
  char buf[64] = {};
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n < 1)
    return false;
  buf[n] = '\0';
  long long stamp = atoll(buf);
  if (stamp < 1)
    return false;
  time_t now = time(nullptr);
  if (now + 600 < stamp)
    stamp = now;
  return (now - stamp) < 0x15181;
}

// ---------------------------------------------------------------------------
// 0x33bfe4 / 0x33c240 - debug.vdesk.initcrash crash-log attachment.
// ---------------------------------------------------------------------------
namespace {
int g_initcrash_fd = -1;                    // DAT_00356ecc
alignas(16) char g_crash_altstack[0x10000]; // DAT_019562d8

// 0x33c240 - crash signal handler: append a diagnostic line to the initcrash
// log, restore the default disposition and let the fault terminate the
// process.
void crash_signal_handler(int sig, siginfo_t* info, void*) {
  char buf[192];
  int n = snprintf(buf, sizeof(buf), "CRASH libnative sig=%d pid=%d addr=%p\n",
                   sig, static_cast<int>(getpid()),
                   info ? info->si_addr : nullptr);
  if (g_initcrash_fd >= 0 && n > 0)
    (void)write(g_initcrash_fd, buf, static_cast<size_t>(n));
  struct sigaction dfl;
  memset(&dfl, 0, sizeof(dfl));
  dfl.sa_handler = SIG_DFL;
  sigemptyset(&dfl.sa_mask);
  sigaction(sig, &dfl, nullptr);
  if (sig != SIGSEGV && sig != SIGBUS && sig != SIGILL && sig != SIGFPE)
    (void)raise(sig);
}

bool process_is_com_vdesk() {
  char cmd[256] = {};
  if (read_cmdline_raw(cmd, sizeof(cmd)) != 0)
    return false;
  return strcmp(cmd, "com.vdesk") == 0;
}

// 0x33bfe4 - arm crash logging when debug.vdesk.initcrash == "1" in the
// host com.vdesk process.
void host_attach_crash_log() {
  char value[PROP_VALUE_MAX] = {};
  int len = __system_property_get("debug.vdesk.initcrash", value);
  if (len <= 0 || value[0] != '1' || g_initcrash_fd >= 0)
    return;
  if (!process_is_com_vdesk())
    return;
  char path[128];
  snprintf(path, sizeof(path), "/data/user/0/com.vdesk/initcrash_%d.txt",
           static_cast<int>(getpid()));
  int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);  // 0x241 / 0x180
  if (fd < 0)
    return;
  g_initcrash_fd = fd;
  Dl_info dli;
  memset(&dli, 0, sizeof(dli));
  unsigned long base = 0;
  if (dladdr(reinterpret_cast<void*>(&host_attach_crash_log), &dli) != 0)
    base = reinterpret_cast<unsigned long>(dli.dli_fbase);
  char header[96];
  int hn = snprintf(header, sizeof(header), "BASE libnative=%#lx pid=%d\n",
                    base, static_cast<int>(getpid()));
  if (hn > 0)
    (void)write(g_initcrash_fd, header, static_cast<size_t>(hn));

  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_sp = g_crash_altstack;
  ss.ss_size = sizeof(g_crash_altstack);
  ss.ss_flags = 0;
  sigaltstack(&ss, nullptr);

  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = crash_signal_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  static const int kCrashSignals[5] = {SIGSEGV, SIGBUS, SIGABRT, SIGILL,
                                       SIGFPE};
  for (int sig : kCrashSignals)
    sigaction(sig, &sa, nullptr);
}
}  // namespace

// 0x17c9fc - host attach stage (crash handler, JNI caches, activity hooks).
// The framework class/member cache itself lives in framework_cache.cpp.
void enter_host_attach(JNIEnv* env) {
  host_attach_crash_log();  // 0x33bfe4
  if (env) {
    framework_cache_init(env);  // 0x1816dc / 0x182460
    if (env->ExceptionCheck())
      env->ExceptionClear();
  }
}


}  // namespace desk
