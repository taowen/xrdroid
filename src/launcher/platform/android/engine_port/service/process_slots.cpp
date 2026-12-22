#include <jni.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <cerrno>
#include <time.h>
#include <unistd.h>

#include <string>

namespace {

// One lock serializes reservations across all guest processes. Each live
// worker retains its own slot lock until process death: destroying a single
// service does not unload its Application, providers or native libraries.
struct File {
  int fd;
  explicit File(const std::string& path)
      : fd(open(path.c_str(), O_RDWR | O_CLOEXEC | O_CREAT | O_NOFOLLOW, 0600)) {}
  ~File() { if (fd >= 0) close(fd); }
  File(const File&) = delete;
  File& operator=(const File&) = delete;

  std::string readOwner() const {
    char data[4096];
    ssize_t n = pread(fd, data, sizeof(data), 0);
    return n > 0 ? std::string(data, n) : std::string();
  }

  bool writeOwner(const std::string& value) const {
    return value.size() <= 4096 && ftruncate(fd, 0) == 0 &&
           pwrite(fd, value.data(), value.size(), 0) == ssize_t(value.size());
  }
};

std::string utf(JNIEnv* env, jstring s) {
  if (!s || env->ExceptionCheck()) return {};
  const char* chars = env->GetStringUTFChars(s, nullptr);
  if (!chars) return {};
  std::string out(chars);
  env->ReleaseStringUTFChars(s, chars);
  return out;
}

int allocate(JNIEnv* env, jstring root, jstring session, jstring process,
             int count, bool reserve, bool claim) {
  std::string dir = utf(env, root);
  std::string id = utf(env, session);
  std::string name = utf(env, process);
  if (dir.empty() || id.empty() || name.empty() || count <= 0) return 0;
  std::string key = id + "\n" + name;
  std::string prefix = dir + "/xr-service-";
  File gate(prefix + "lock");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX) != 0) return 0;

  static int process_lease = -1;
  static int claimed_slot = 0;
  static std::string claimed_key;
  if (claim && process_lease >= 0)
    return claimed_slot == count && claimed_key == key ? count : 0;

  int free = 0;
  timespec ts{};
  clock_gettime(CLOCK_BOOTTIME, &ts);
  for (int i = claim ? count : 1; i <= count; ++i) {
    File slot(prefix + std::to_string(i));
    if (slot.fd < 0) return 0;
    std::string owner = slot.readOwner();
    bool vacant = flock(slot.fd, LOCK_EX | LOCK_NB) == 0;
    if (!vacant && errno != EWOULDBLOCK) return 0;
    if (claim) {
      if (!vacant || owner != key) return 0;
      claimed_slot = i;
      claimed_key = key;
      process_lease = slot.fd;
      slot.fd = -1;
      return i;
    }
    if (owner == key) {
      if (vacant && reserve && !slot.writeOwner(key)) return 0;
      return i;
    }
    if (!vacant || free) continue;
    // Protect the gap between startService/bindService and worker startup.
    // A failed Android launch must not strand a reservation permanently.
    struct stat st{};
    if (fstat(slot.fd, &st) != 0) return 0;
    time_t age = time(nullptr) - st.st_mtime;
    if (owner.empty() || age < 0 || age >= 30 || age > ts.tv_sec)
      free = i;
  }
  if (!reserve || !free) return 0;
  File slot(prefix + std::to_string(free));
  return slot.fd >= 0 && slot.writeOwner(key) ? free : 0;
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_serviceSlot(JNIEnv* env, jclass, jstring root,
    jstring session, jstring process, jint count, jboolean reserve) {
  return allocate(env, root, session, process, count, reserve, false);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_claimServiceSlot(JNIEnv* env, jclass, jstring root,
    jstring session, jstring process, jint slot) {
  return allocate(env, root, session, process, slot, false, true) != 0;
}
