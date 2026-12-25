#include <jni.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <cerrno>
#include <time.h>
#include <unistd.h>

#include <string>
#include <utility>
#include <atomic>
#include <pthread.h>
#include "process_slots.h"
#include <algorithm>
#include <mutex>
#include <optional>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdlib>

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
};

// libnative.so 0x1a18ec / 0x1a49c0 / 0x1a59cc. All fields are at
// file offsets relative to a record. XR uses its own private file and
// kernel leases, not a binary interchange format with another application.
constexpr int kSlots = 10;
constexpr int64_t kReservationMs = 30000;
struct Record {
  uint32_t state, sequence;
  int32_t requester;
  int32_t worker;  // XR lease holder in reserved alignment space
  int64_t timestamp;
  uint32_t has_isolation;
  int32_t client;
  uint64_t client_start;
  char primary[256], process[128], isolation[256], package[256], profile[256];
  uint32_t has_services;
  int32_t mode;
  char classes[8][256];
  int32_t class_count;
  int32_t last_start_id;  // 0x16c988 calls 0x1a2848, store at 0x1a2890
  uint32_t stop_sequence;
  char stopped[256];
  // XR-only tail padding. Kept independent of the class-stop mailbox.
  uint16_t exit_state;
  uint16_t monitor_ready;

};
struct Pool {
  uint32_t magic, version;  // 0x00 / 0x04
  uint32_t state;           // 0x08: original ExclusiveMonitor lock word
  char owner[0x40];         // 0x0c: /proc/sys/kernel/boot_id snapshot
  char reserved[4];         // 0x4c
  Record activities[kSlots], services[kSlots], receivers[kSlots];
};
static_assert(offsetof(Pool, state) == 8 && offsetof(Pool, owner) == 0x0c &&
              offsetof(Pool, activities) == 0x50);
static_assert(offsetof(Record, sequence) == 4 && offsetof(Record, last_start_id) == 0xcb4);
static_assert(offsetof(Record, stop_sequence) == 0xcb8 && offsetof(Record, stopped) == 0xcbc);
static_assert(offsetof(Record, exit_state) == 0xdbc && offsetof(Record, monitor_ready) == 0xdbe);
static_assert(sizeof(Record) == 0xdc0 && sizeof(Pool) == 0x19cd0);
static_assert(offsetof(Pool, services) == 0x50 + 0x8980);
static_assert(offsetof(Pool, receivers) == 0x50 + 0x11300);
static_assert(offsetof(Record, has_isolation) == 0x18 && offsetof(Record, client) == 0x1c);
static_assert(offsetof(Record, client_start) == 0x20 && offsetof(Record, isolation) == 0x1a8);
static_assert(offsetof(Record, timestamp) == 0x10 && offsetof(Record, primary) == 0x28);
static_assert(offsetof(Record, process) == 0x128 && offsetof(Record, package) == 0x2a8);
static_assert(offsetof(Record, profile) == 0x3a8);

static_assert(offsetof(Record, has_services) == 0x4a8 && offsetof(Record, classes) == 0x4b0);
static_assert(offsetof(Record, class_count) == 0xcb0 && offsetof(Record, stopped) == 0xcbc);

// The lease and its path are immutable after the first successful claim.
std::atomic<int> claimed_slot{0};
std::string claimed_path;

// 0x2a5adc: first line of /proc/sys/kernel/boot_id (newline stripped).
std::string read_boot_id() {
  int fd = open("/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  char buf[0x40] = {};
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n < 1) return {};
  char* newline = static_cast<char*>(memchr(buf, '\n', static_cast<size_t>(n)));
  if (newline) *newline = '\0';
  else buf[n] = '\0';
  return std::string(buf);
}

// 0x2a56a0: the first 0x50 bytes identify the pool by magic, format version
// 9 and the boot_id recorded when the table was created. A mismatch rebuilds
// the record tables. Callers hold the pool lock.
bool prepare_pool(int fd) {
  struct stat st{};
  if (fstat(fd, &st) || !S_ISREG(st.st_mode)) return false;
  const std::string boot = read_boot_id();
  Pool header{};
  const bool readable = st.st_size >= static_cast<off_t>(offsetof(Pool, activities)) &&
      pread(fd, &header, offsetof(Pool, activities), 0) ==
          static_cast<ssize_t>(offsetof(Pool, activities));
  // An unreadable boot_id skips the owner comparison, as in 0x2a56a0.
  const bool valid = readable && header.magic == 0x504f4f4c && header.version == 9 &&
      (boot.empty() ||
       (boot.size() < sizeof(header.owner) &&
        !strncmp(header.owner, boot.c_str(), sizeof(header.owner))));
  if (!valid) {
    Pool fresh{};
    fresh.magic = 0x504f4f4c;
    fresh.version = 9;
    if (!boot.empty() && boot.size() < sizeof(fresh.owner))
      memcpy(fresh.owner, boot.c_str(), boot.size());
    if (ftruncate(fd, 0) || pwrite(fd, &fresh, sizeof(fresh), 0) !=
                                static_cast<ssize_t>(sizeof(fresh))) return false;
    return true;
  }
  return st.st_size == static_cast<off_t>(sizeof(Pool)) || !ftruncate(fd, sizeof(Pool));
}

using desk::service::Worker;
using desk::service::WorkerStartup;
using desk::service::ReceiverRows;
using desk::service::ReceiverRow;

off_t worker_offset(Worker role, int slot) {
  const off_t base = role == Worker::receiver ? offsetof(Pool, receivers) : offsetof(Pool, services);
  return base + (slot - 1) * sizeof(Record);
}

std::string worker_lease(const std::string& dir, Worker role, int slot) {
  return dir + (role == Worker::receiver ? "/xr-receiver-" : "/xr-service-") + std::to_string(slot);
}

off_t service_offset(int slot) {
  return worker_offset(Worker::service, slot);
}

// +0x3a8 is getProfile's raw string. Keep XR's session identity in
// the existing lease file. All reads and replacements hold the pool lock.
struct Session {
  char id[256];
};

constexpr size_t kMaxReceivers = 512;
// Reservations contain raw ReceiverRows. After NC1, only a committed,
// sorted table of successful registrations can suppress another worker.
struct RegistrationHeader {
  uint32_t tag;
  uint32_t count;
};
constexpr uint32_t kRegistered = 0x52454731;

// The process holds one kernel lease until death. A successful NC1
// registration by itself does not mean a guest can handle a broadcast.
struct PendingRegistrations {
  std::mutex mutex;
  std::string pool;
  int fd = -1;  // borrowed from the process lease
  // An empty table still needs a committed header. No value means the
  // process has nothing left to publish on subsequent Application reuse.
  std::optional<ReceiverRows> rows;

  void claim(const std::string& dir, int lease) {
    std::lock_guard<std::mutex> guard(mutex);
    pool = dir + "/pool.ipc";
    fd = lease;
  }
};
PendingRegistrations pending_registrations;

bool registered_for(int fd, const std::string& name, const std::string& action) {
  RegistrationHeader header{};
  struct stat st{};
  if (pread(fd, &header, sizeof(header), sizeof(Session)) != sizeof(header) ||
      header.tag != kRegistered || header.count > kMaxReceivers || fstat(fd, &st) ||
      st.st_size != off_t(sizeof(Session) + sizeof(header) + header.count * sizeof(ReceiverRow)))
    return false;
  if (name.empty() && action.empty()) return true;  // explicit service-worker delivery
  if (name.empty() || action.empty()) return false;
  uint32_t lo = 0, hi = header.count;
  while (lo < hi) {
    const auto mid = lo + (hi - lo) / 2;
    ReceiverRow row{};
    const off_t pos = sizeof(Session) + sizeof(header) + mid * sizeof(row);
    if (pread(fd, &row, sizeof(row), pos) != sizeof(row)) return false;
    int order = strncmp(row.name, name.c_str(), sizeof(row.name));
    if (order < 0) lo = mid + 1;
    else if (order > 0) hi = mid;
    else {
      for (const auto& value : row.actions) {
        if (!value[0]) break;
        if (!strncmp(value, action.c_str(), sizeof(value))) return true;
      }
      return false;
    }
  }
  return false;
}

bool read_session(int fd, Session& session) {
  return pread(fd, &session, sizeof(session), 0) == sizeof(session) &&
         session.id[0] && memchr(session.id, 0, sizeof(session.id));
}

bool same_session(int fd, const std::string& id) {
  Session session{};
  return read_session(fd, session) && id == session.id;
}

// Keep the session header at offset zero. A fresh reservation replaces the
// entire tail, including when the new guest has no receivers.
bool publish_at(int fd, off_t pos, Record& row, int lease = -1, const char* id = nullptr,
                const ReceiverRows& rows = {}) {
  // Serialize readers with flock. Invalidate before a potentially short
  // write so an interrupted replacement cannot publish mixed identities.
  uint32_t state = 2;
  row.state = 0;
  row.sequence = (row.sequence | 1u) + 1;
  if (pwrite(fd, &row.state, sizeof(row.state), pos) != sizeof(row.state)) return false;
  if (id) {
    Session session{};
    if (!*id || strlen(id) >= sizeof(session.id)) return false;
    strcpy(session.id, id);
    const size_t bytes = rows.size() * sizeof(ReceiverRow);
    if (ftruncate(lease, sizeof(session)) ||
        pwrite(lease, &session, sizeof(session), 0) != sizeof(session) ||
        (bytes && pwrite(lease, rows.data(), bytes, sizeof(session)) != ssize_t(bytes))) return false;
  }
  return pwrite(fd, &row, sizeof(row), pos) == sizeof(row) &&
         pwrite(fd, &state, sizeof(state), pos) == sizeof(state);
}

std::string utf(JNIEnv* env, jstring s) {
  if (!s || env->ExceptionCheck()) return {};
  const char* chars = env->GetStringUTFChars(s, nullptr);
  if (!chars) return {};
  std::string out(chars);
  env->ReleaseStringUTFChars(s, chars);
  return out;
}

int member(const Record& row, const char* cls) {
  for (int i = 0; i < row.class_count && i < 8; ++i)
    if (!strncmp(row.classes[i], cls, sizeof(row.classes[i]))) return i;
  return -1;
}

void remove_member(Record& row, int index) {
  --row.class_count;
  if (index < row.class_count)
    memmove(row.classes[index], row.classes[index + 1],
            (row.class_count - index) * sizeof(row.classes[0]));
  memset(row.classes[row.class_count], 0, sizeof(row.classes[0]));
  row.has_services = row.class_count > 0;
}

// All callers hold the pool lock. The reference brackets both START
// receipts and membership updates with 0x1a1978 / 0x1a19b8. A failed
// payload write leaves the row odd so readers cannot accept torn data.
bool write_versioned(int fd, int slot, const Record& row, size_t offset, size_t bytes) {
  const off_t pos = service_offset(slot);
  const off_t seq = pos + offsetof(Record, sequence);
  auto version = row.sequence | 1u;
  if (pwrite(fd, &version, sizeof(version), seq) != sizeof(version)) return false;
  if (pwrite(fd, reinterpret_cast<const char*>(&row) + offset, bytes,
             pos + offset) != static_cast<ssize_t>(bytes)) return false;
  ++version;
  return pwrite(fd, &version, sizeof(version), seq) == sizeof(version);
}

bool write_members(int fd, int slot, const Record& row) {
  constexpr size_t start = offsetof(Record, has_services);
  constexpr size_t bytes = offsetof(Record, stopped) + sizeof(row.stopped) - start;
  return write_versioned(fd, slot, row, start, bytes);
}

// 0x1c0910..0x1c0934: only a shared slot gets a stop notification.
// Never overwrite another class's unconsumed command.
bool request_stop(int fd, int slot, Record& row, const char* cls) {
  if (row.monitor_ready != 1 || (row.sequence & 1) || row.class_count > 8) return false;
  if (row.stopped[0]) return !strncmp(row.stopped, cls, sizeof(row.stopped));
  int index = member(row, cls);
  if (index < 0 || row.class_count <= 1) return false;
  remove_member(row, index);
  if (!++row.stop_sequence) ++row.stop_sequence;
  strcpy(row.stopped, cls);
  return write_members(fd, slot, row);
}

// The process lease outlives individual services. A broadcast may also
// arrive while the worker's first Service is still being constructed.
// The receiving main looper rechecks both the prepared session and lease.
jlong receiver_worker(const std::string& dir, const std::string& id, const std::string& pkg,
                      const std::string& profile, const std::string& process,
                      const std::string& receiver, const std::string& action) {
  if (dir.empty() || id.empty() || pkg.empty() || process.empty() ||
      profile.size() >= sizeof(Record::profile) || id.size() >= sizeof(Session::id) || pkg.size() >= sizeof(Record::package) ||
      process.size() >= sizeof(Record::process)) return 0;
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_SH)) return 0;
  uint32_t header[2]{};
  if (pread(gate.fd, header, sizeof(header), 0) != sizeof(header) ||
      header[0] != 0x504f4f4c || header[1] != 9) return 0;
  for (int i = 1; i <= kSlots; ++i) {
    Record row{};
    if (pread(gate.fd, &row, sizeof(row), service_offset(i)) != sizeof(row)) return 0;
    if (row.state != 2 || row.has_isolation || row.worker <= 0 || (row.sequence & 1) || row.exit_state ||
        strncmp(row.package, pkg.c_str(), sizeof(row.package)) ||
        strncmp(row.profile, profile.c_str(), sizeof(row.profile)) ||
        strncmp(row.process, process.c_str(), sizeof(row.process))) continue;
    File lease(dir + "/xr-service-" + std::to_string(i));
    if (lease.fd >= 0 && same_session(lease.fd, id) && registered_for(lease.fd, receiver, action) &&
        flock(lease.fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK)
      return (jlong(row.worker) << 32) | i;
  }
  return 0;
}

// One Android process can own only one worker lease. Keep the service
// monitor's published slot separate from a dedicated receiver's lease.
int claim_worker(int fd, const std::string& dir, Worker role, int slot, Record& row,
                 File& lease, bool unlocked, bool pending, const char* session, WorkerStartup& startup) {
  static int process_lease = -1;
  static std::string owned;
  const auto path = worker_lease(dir, role, slot);
  if (process_lease >= 0)
    return !unlocked && row.worker == getpid() && owned == path ? slot : 0;
  if (!unlocked || !pending) return 0;
  row.worker = getpid();
  if (!publish_at(fd, worker_offset(role, slot), row)) return 0;
  owned = path;
  process_lease = lease.fd;
  lease.fd = -1;
  // Only a new owner consumes the reservation. A later validation sees
  // the committed registration header instead of these raw filter rows.
  startup.package = row.package;
  startup.session = session;
  struct stat st{};
  if (!fstat(process_lease, &st) && st.st_size > off_t(sizeof(Session))) {
    size_t bytes = st.st_size - sizeof(Session);
    if (bytes % sizeof(ReceiverRow) == 0 && bytes / sizeof(ReceiverRow) <= kMaxReceivers) {
      startup.rows.resize(bytes / sizeof(ReceiverRow));
      if (pread(process_lease, startup.rows.data(), bytes, sizeof(Session)) != ssize_t(bytes))
        startup.rows.clear();
    }
  }
  if (role == Worker::service) {
    pending_registrations.claim(dir, process_lease);
    claimed_path = dir + "/pool.ipc";
    claimed_slot.store(slot, std::memory_order_release);
  }
  return slot;
}

ReceiverRows receiver_rows(JNIEnv* env, jobjectArray filters) {
  ReceiverRows result;
  if (!filters) return result;
  int count = env->GetArrayLength(filters);
  for (int i = 0; i < count && result.size() < kMaxReceivers; ++i) {
    auto fields = static_cast<jobjectArray>(env->GetObjectArrayElement(filters, i));
    if (!fields) break;
    int length = env->GetArrayLength(fields);
    auto copy = [&](int index, auto& out) {
      auto field = static_cast<jstring>(env->GetObjectArrayElement(fields, index));
      if (!field) return false;
      auto value = utf(env, field);
      env->DeleteLocalRef(field);
      if (env->ExceptionCheck() || value.size() >= sizeof(out)) return false;
      memcpy(out, value.c_str(), value.size() + 1);
      return true;
    };
    ReceiverRow row{};
    if (length > 2 && copy(0, row.name) && row.name[0] && copy(1, row.permission)) {
      int used = 0;
      for (int j = 2; j < length && used < 16 && !env->ExceptionCheck(); ++j)
        if (copy(j, row.actions[used]) && row.actions[used][0]) ++used;
      if (used) result.push_back(row);
    }
    env->DeleteLocalRef(fields);
    if (env->ExceptionCheck()) break;
  }
  return result;
}

int allocate(const std::string& dir, const std::string& id,
             const std::string& pkg, const std::string& profile,
             const std::string& name, int count, bool reserve, bool claim,
             const std::string& cls, bool stop = false, Worker role = Worker::service,
             const ReceiverRows& rows = {}, WorkerStartup* startup = nullptr,
             const std::string& isolation = {}) {
  if (isolation.size() >= sizeof(Record::isolation) ||
      (!isolation.empty() && (role != Worker::service || isolation.compare(0, 4, "iso#") != 0))) return 0;
  if (claim && !startup) return 0;
  if (role == Worker::receiver && (stop || reserve == claim)) return 0;
  if (dir.empty() || id.empty() || pkg.empty() || name.empty() ||
      count <= 0 || count > kSlots || profile.size() >= sizeof(Record::profile) || id.size() >= sizeof(Session::id) ||
      name.size() >= sizeof(Record::process) || pkg.size() >= sizeof(Record::package) ||
      // A receiver may resolve its class from the action after claiming
      // the assigned process. Senders still need a concrete primary class.
      (cls.empty() && !(role == Worker::receiver && claim)) ||
      cls.size() >= sizeof(Record::primary)) return 0;
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX) || !prepare_pool(gate.fd)) return 0;
  int fallback = 0;
  timespec ts{};
  if (clock_gettime(CLOCK_REALTIME, &ts)) return 0;
  int64_t now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
  int available = 0;
  for (int i = claim ? count : 1; i <= count; ++i) {
    Record row{};
    if (pread(gate.fd, &row, sizeof(row), worker_offset(role, i)) != sizeof(row)) return 0;
    File lease(worker_lease(dir, role, i));
    if (lease.fd < 0) return 0;
    bool unlocked = flock(lease.fd, LOCK_EX | LOCK_NB) == 0;
    if (!unlocked && errno != EWOULDBLOCK) return 0;
    bool valid = row.state == 2 && (!(row.sequence & 1) || (role == Worker::service && !unlocked));
    bool pending = valid && !row.worker && row.timestamp <= now &&
                   row.timestamp >= now - kReservationMs;
    bool same = valid && row.has_isolation == !isolation.empty() &&
                !strncmp(row.isolation, isolation.c_str(), sizeof(row.isolation)) &&
                !strncmp(row.package, pkg.c_str(), sizeof(row.package)) &&
                !strncmp(row.process, name.c_str(), sizeof(row.process)) &&
                !strncmp(row.profile, profile.c_str(), sizeof(row.profile)) &&
                same_session(lease.fd, id);
    if (claim) {
      if (!same) return 0;
      return claim_worker(gate.fd, dir, role, i, row, lease, unlocked, pending, id.c_str(), *startup);
    }
    if (!unlocked || pending) {
      if (!same) continue;
      if (!reserve) {
        if (stop && !unlocked && row.worker > 0 &&
            request_stop(gate.fd, i, row, cls.c_str())) return -1;
        if (!strncmp(row.primary, cls.c_str(), sizeof(row.primary)) ||
            (!(row.sequence & 1) && member(row, cls.c_str()) >= 0)) return i;
        // Preserve a stop queued before the worker has consumed its start.
        // The local registry still checks exact class and owner on delivery.
        fallback = i;
        continue;
      }
      if (pending) {
        row.timestamp = now;
        if (!publish_at(gate.fd, worker_offset(role, i), row)) return 0;
      }
      return i;
    }
    if (!available) available = i;
  }
  if (!reserve) return fallback;
  if (!available) return 0;
  Record row{};
  row.timestamp = now;
  row.requester = getpid();
  strcpy(row.primary, cls.c_str());
  strcpy(row.package, pkg.c_str());
  strcpy(row.process, name.c_str());
  row.has_isolation = !isolation.empty();
  strcpy(row.isolation, isolation.c_str());
  strcpy(row.profile, profile.c_str());
  File lease(worker_lease(dir, role, available));
  if (lease.fd < 0 || flock(lease.fd, LOCK_EX | LOCK_NB)) return 0;
  return publish_at(gate.fd, worker_offset(role, available), row, lease.fd, id.c_str(), rows) ? available : 0;
}

// Activity rows occupy the first bank of the same pool as services.
// The Android process holds the lease across configuration changes and
// task recreation. A pending reservation has no worker and expires in 30s.
off_t activity_offset(int slot) {
  return offsetof(Pool, activities) + (slot - 1) * sizeof(Record);
}

std::string activity_lease(const std::string& dir, int slot) {
  return dir + "/xr-activity-" + std::to_string(slot);
}

bool activity_identity(const Record& row, const std::string& pkg,
                       const std::string& profile) {
  return row.state == 2 && !(row.sequence & 1) && !row.has_isolation &&
         !strncmp(row.package, pkg.c_str(), sizeof(row.package)) &&
         !strncmp(row.process, pkg.c_str(), sizeof(row.process)) &&
         !strncmp(row.primary, pkg.c_str(), sizeof(row.primary)) &&
         !strncmp(row.profile, profile.c_str(), sizeof(row.profile));
}

int64_t wall_millis() {
  timespec ts{};
  if (clock_gettime(CLOCK_REALTIME, &ts)) return 0;
  return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

bool pending_activity(const Record& row, int64_t now) {
  return row.state == 2 && !(row.sequence & 1) && !row.worker &&
         row.timestamp <= now && row.timestamp >= now - kReservationMs;
}

}  // namespace

void desk::service::stage_registrations(ReceiverRows rows) {
  std::sort(rows.begin(), rows.end(), [](const ReceiverRow& a, const ReceiverRow& b) {
    return strcmp(a.name, b.name) < 0;
  });
  std::lock_guard<std::mutex> guard(pending_registrations.mutex);
  pending_registrations.rows = std::move(rows);
}

bool desk::service::publish_registrations() {
  // Claim takes the pool lock before the local mutex. Never wait for the
  // pool with that mutex held. The process owns a single immutable lease.
  std::string pool;
  {
    std::lock_guard<std::mutex> guard(pending_registrations.mutex);
    if (!pending_registrations.rows) return true;
    pool = pending_registrations.pool;
  }
  File gate(pool);
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX)) return false;
  std::lock_guard<std::mutex> guard(pending_registrations.mutex);
  if (!pending_registrations.rows) return true;
  const int fd = pending_registrations.fd;
  const auto& rows = *pending_registrations.rows;
  if (rows.size() > kMaxReceivers) return false;
  Session session{};
  if (!read_session(fd, session) || ftruncate(fd, sizeof(Session))) return false;
  RegistrationHeader header{kRegistered, static_cast<uint32_t>(rows.size())};
  const auto bytes = rows.size() * sizeof(ReceiverRow);
  if (bytes && pwrite(fd, rows.data(), bytes, sizeof(Session) + sizeof(header)) != ssize_t(bytes))
    return false;
  if (pwrite(fd, &header, sizeof(header), sizeof(Session)) != sizeof(header)) return false;
  pending_registrations.rows.reset();
  return true;
}

desk::service::ReceiverRows desk::service::startup_receivers(
    JNIEnv* env, jobject app, const std::string& package, int slot, const char* worker_session) {
  auto routes = env->FindClass("com/xrdroid/venture/XrStubRoutes");
  auto lookup = routes ? env->GetStaticMethodID(routes, "startupReceivers",
      "(Landroid/content/Context;Ljava/lang/String;ILjava/lang/String;)[[Ljava/lang/String;") : nullptr;
  auto name = lookup ? env->NewStringUTF(package.c_str()) : nullptr;
  auto session = name && worker_session ? env->NewStringUTF(worker_session) : nullptr;
  auto filters = name && (!worker_session || session) ? static_cast<jobjectArray>(
      env->CallStaticObjectMethod(routes, lookup, app, name, slot, session)) : nullptr;
  if (session) env->DeleteLocalRef(session);
  if (name) env->DeleteLocalRef(name);
  if (routes) env->DeleteLocalRef(routes);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return {};
  }
  auto rows = receiver_rows(env, filters);
  if (filters) env->DeleteLocalRef(filters);
  return rows;
}

int desk::service::reserve_activity(const std::string& dir, const std::string& pkg,
                                    const std::string& profile, bool immersive) {
  if (dir.empty() || pkg.empty() || pkg.size() >= sizeof(Record::process) ||
      profile.size() >= sizeof(Record::profile)) return 0;
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX) || !prepare_pool(gate.fd)) return 0;
  const auto now = wall_millis();
  if (!now) return 0;
  int available = 0;
  for (int i = 1; i <= (immersive ? 1 : kSlots); ++i) {
    Record row{};
    const auto pos = activity_offset(i);
    if (pread(gate.fd, &row, sizeof(row), pos) != sizeof(row)) return 0;
    File lease(activity_lease(dir, i));
    if (lease.fd < 0) return 0;
    const bool free = flock(lease.fd, LOCK_EX | LOCK_NB) == 0;
    if (!free && errno != EWOULDBLOCK) return 0;
    if (!free || pending_activity(row, now)) {
      if (!activity_identity(row, pkg, profile)) continue;
      if (!free) return row.worker > 0 ? i : 0;
      row.timestamp = now;
      row.requester = getpid();
      return publish_at(gate.fd, pos, row) ? i : 0;
    }
    if (!available) available = i;
  }
  if (!available) return 0;
  Record row{};
  row.timestamp = now;
  row.requester = getpid();
  strcpy(row.primary, pkg.c_str());
  strcpy(row.process, pkg.c_str());
  strcpy(row.package, pkg.c_str());
  strcpy(row.profile, profile.c_str());
  return publish_at(gate.fd, activity_offset(available), row) ? available : 0;
}

std::string desk::service::claim_activity(const std::string& dir, int slot,
                                         const std::string& pkg, const std::string& profile,
                                         bool* acquired) {
  if (acquired) *acquired = false;
  if (dir.empty() || slot < 1 || slot > kSlots) return {};
  const bool startup = pkg.empty();
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX | (startup ? LOCK_NB : 0)) ||
      !prepare_pool(gate.fd)) return {};
  Record row{};
  const auto pos = activity_offset(slot);
  if (pread(gate.fd, &row, sizeof(row), pos) != sizeof(row) ||
      !row.package[0] || !memchr(row.package, 0, sizeof(row.package)) ||
      !memchr(row.profile, 0, sizeof(row.profile))) return {};
  if (!activity_identity(row, startup ? row.package : pkg, startup ? row.profile : profile))
    return {};
  // Serialize ownership changes with the pool lock. No JNI or guest
  // callbacks while holding it.
  static int owned = 0;
  File lease(activity_lease(dir, slot));
  if (lease.fd < 0) return {};
  if (flock(lease.fd, LOCK_EX | LOCK_NB))
    return errno == EWOULDBLOCK && owned == slot && row.worker == getpid()
               ? row.package : std::string{};
  const auto now = wall_millis();
  // After Android recreates a dead process only the validated selection
  // may reclaim its previous row. Early reads require a fresh reservation.
  if (owned || !now || (!pending_activity(row, now) && (startup || row.worker <= 0))) return {};
  row.worker = getpid();
  row.timestamp = now;
  if (ftruncate(lease.fd, 0) || !publish_at(gate.fd, pos, row)) return {};
  owned = slot;
  if (acquired) *acquired = true;
  pending_registrations.claim(dir, lease.fd);
  lease.fd = -1;  // keep the kernel lease until process death
  return row.package;
}

// nativeExc(1) precedes the Service or Receiver Intent. Claim only an unexpired,
// complete reservation for this process slot. The later Intent must still
// match package, profile, process and session before loading any guest code.
WorkerStartup desk::service::claim_startup(const std::string& dir, int slot, Worker role) {
  if (dir.empty() || slot < 1 || slot > kSlots) return {};
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX | LOCK_NB)) return {};
  struct stat st{};
  if (fstat(gate.fd, &st) || st.st_size != sizeof(Pool) || !prepare_pool(gate.fd)) return {};
  Record row{};
  if (pread(gate.fd, &row, sizeof(row), worker_offset(role, slot)) != sizeof(row) ||
      row.state != 2 || (row.sequence & 1) || row.worker || row.exit_state ||
      !row.package[0] || !row.process[0] || !row.primary[0] ||
      !memchr(row.primary, 0, sizeof(row.primary)) ||
      !memchr(row.package, 0, sizeof(row.package)) ||
      !memchr(row.process, 0, sizeof(row.process)) ||
      !memchr(row.profile, 0, sizeof(row.profile))) return {};
  timespec ts{};
  if (clock_gettime(CLOCK_REALTIME, &ts)) return {};
  int64_t now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
  if (row.timestamp > now || row.timestamp < now - kReservationMs) return {};
  File lease(worker_lease(dir, role, slot));
  Session session{};
  if (lease.fd < 0 || flock(lease.fd, LOCK_EX | LOCK_NB) ||
      !read_session(lease.fd, session)) return {};
  WorkerStartup startup;
  claim_worker(gate.fd, dir, role, slot, row, lease, true, true, session.id, startup);
  return startup;
}

// Called under the local registry mutex. The pool never calls into JNI or
// acquires the registry mutex. A callback can run only after both are released.
void desk::service::pool_membership(const char* cls, bool added) {
  const int slot = claimed_slot.load(std::memory_order_acquire);
  if (!slot || !cls || !*cls || strlen(cls) >= sizeof(Record::primary)) return;
  File gate(claimed_path);
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX)) return;
  Record row{};
  if (pread(gate.fd, &row, sizeof(row), service_offset(slot)) != sizeof(row) ||
      row.state != 2 || row.worker != getpid() ||
      row.class_count < 0 || row.class_count > 8) return;
  if (row.sequence & 1) {
    // The identity prefix was not part of the interrupted table write.
    memset(row.classes, 0, sizeof(row.classes));
    row.class_count = 0;
    row.stopped[0] = 0;
  }
  // A restart or retirement invalidates a previously posted stop before the
  // main looper can deliver it to a new instance with the same class name.
  bool cancel = row.stopped[0] && !strncmp(row.stopped, cls, sizeof(row.stopped));
  if (cancel) row.stopped[0] = 0;
  int index = member(row, cls);
  if (added && index < 0 && row.class_count < 8)
    strcpy(row.classes[row.class_count++], cls);
  else if (!added && index >= 0)
    remove_member(row, index);
  else if (!cancel)
    return;
  row.has_services = row.class_count > 0;
  write_members(gate.fd, slot, row);
}

namespace {
bool read_owned(int fd, int slot, Record& row) {
  return slot && pread(fd, &row, sizeof(row), service_offset(slot)) == sizeof(row) &&
         row.state == 2 && row.worker == getpid() && !(row.sequence & 1);
}

}  // namespace

bool desk::service::record_start_receipt(int32_t start_id) {
  const int slot = claimed_slot.load(std::memory_order_acquire);
  if (!slot || start_id <= 0) return false;
  File gate(claimed_path);
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX)) return false;
  Record row{};
  if (!read_owned(gate.fd, slot, row)) return false;
  row.last_start_id = start_id;
  return write_versioned(gate.fd, slot, row, offsetof(Record, last_start_id), sizeof(start_id));
}

namespace {
bool enable_monitor(int fd, int slot) {
  if (flock(fd, LOCK_EX)) return false;
  Record row{};
  bool ok = read_owned(fd, slot, row);
  if (ok) {
    row.monitor_ready = 1;
    ok = pwrite(fd, &row.monitor_ready, sizeof(row.monitor_ready), service_offset(slot) +
                offsetof(Record, monitor_ready)) == sizeof(row.monitor_ready);
  }
  flock(fd, LOCK_UN);
  return ok;
}

// Library exit can only address a live lease from the selected guest.
// 1 requested, 2 executing on main, 3 registrations released, 4 failed.
int worker_exit(const std::string& dir, const std::string& id, const std::string& pkg,
                const std::string& profile, int pid, bool request) {
  if (dir.empty() || id.empty() || pkg.empty() || pid <= 0 ||
      profile.size() >= sizeof(Record::profile) || id.size() >= sizeof(Session::id) || pkg.size() >= sizeof(Record::package)) return 0;
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX | LOCK_NB)) return -1;
  for (int i = 1; i <= kSlots; ++i) {
    Record row{};
    if (pread(gate.fd, &row, sizeof(row), service_offset(i)) != sizeof(row)) return 0;
    if (row.worker != pid || row.state != 2 || (row.sequence & 1) ||
        strncmp(row.package, pkg.c_str(), sizeof(row.package)) ||
        strncmp(row.profile, profile.c_str(), sizeof(row.profile))) continue;
    // PID reuse can leave a matching, unlocked row before the live one.
    // Only a matching session with a held lease owns the exit mailbox.
    File lease(worker_lease(dir, Worker::service, i));
    if (lease.fd < 0 || !same_session(lease.fd, id)) continue;
    if (!flock(lease.fd, LOCK_EX | LOCK_NB)) continue;
    if (errno != EWOULDBLOCK) return -1;
    if (row.monitor_ready != 1) return -1;
    if (request && !row.exit_state) {
      uint16_t state = 1;
      if (pwrite(gate.fd, &state, sizeof(state), service_offset(i) +
                 offsetof(Record, exit_state)) != sizeof(state)) return -1;
      return 1;
    }
    return static_cast<int>(row.exit_state);
  }
  return 0;
}

bool advance_exit(uint32_t from, uint32_t to) {
  const int slot = claimed_slot.load(std::memory_order_acquire);
  if (!slot) return false;
  File gate(claimed_path);
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX | LOCK_NB)) return false;
  Record row{};
  if (!read_owned(gate.fd, slot, row) || row.exit_state != from) return false;
  row.exit_state = static_cast<uint16_t>(to);
  return pwrite(gate.fd, &row.exit_state, sizeof(row.exit_state), service_offset(slot) +
                offsetof(Record, exit_state)) == sizeof(row.exit_state);
}

uint32_t poll_stop(int fd, int slot, bool* exiting = nullptr) {
  if (flock(fd, LOCK_SH | LOCK_NB)) return 0;
  Record row{};
  bool valid = read_owned(fd, slot, row);
  bool found = valid && row.stopped[0];
  if (exiting) *exiting = valid && row.exit_state == 1;
  flock(fd, LOCK_UN);
  return found ? row.stop_sequence : 0;
}

struct Monitor {
  JavaVM* vm;
  jclass stub;
  jmethodID post_exit;
};
std::atomic<bool> monitoring{false};

void* monitor_stops(void* data) {
  auto* monitor = static_cast<Monitor*>(data);
  JNIEnv* env = nullptr;
  const int slot = claimed_slot.load(std::memory_order_acquire);
  File gate(claimed_path);
  // Publish readiness only after the thread can actually reach the looper.
  if (gate.fd < 0 ||
      monitor->vm->AttachCurrentThreadAsDaemon(&env, nullptr) != JNI_OK) {
    monitoring.store(false);
    return nullptr;
  }
  if (!enable_monitor(gate.fd, slot)) {
    monitor->vm->DetachCurrentThread();
    monitoring.store(false);
    return nullptr;
  }
  for (;;) {
    bool exiting = false;
    const auto seq = poll_stop(gate.fd, slot, &exiting);
    if (exiting) {
      // Retry on a busy file lock. Only the 1 -> 2 transition can consume it.
      env->CallStaticVoidMethod(monitor->stub, monitor->post_exit);
      if (env->ExceptionCheck()) env->ExceptionClear();
    }
    if (seq) {
      // 0x198ea0 -> 0x198070 -> 0x16d850. Consume on the attached
      // monitor. Only the Framework STOP message belongs on the looper.
      // A restart can invalidate the sequence before the queue lock.
      if (env->PushLocalFrame(32) == JNI_OK) {
        desk::service::consume_pool_stop(env, seq);
        env->PopLocalFrame(nullptr);
      }
      if (env->ExceptionCheck()) env->ExceptionClear();
    }
    const timespec interval{0, 120000000};
    nanosleep(&interval, nullptr);
  }
}
}  // namespace

void desk::service::start_stop_monitor(JNIEnv* env) {
  if (!claimed_slot.load(std::memory_order_acquire) || monitoring.exchange(true)) return;
  // The service process owns one monitor and the same host class for its lifetime.
  static Monitor monitor{};
  if (!monitor.stub) {
    auto type = env->FindClass("com/sanbuff/stub/StubService");
    if (type) {
      monitor.post_exit = env->GetStaticMethodID(type, "postWorkerExit", "()V");
      if (monitor.post_exit && env->GetJavaVM(&monitor.vm) == JNI_OK)
        monitor.stub = static_cast<jclass>(env->NewGlobalRef(type));
      env->DeleteLocalRef(type);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
  }
  pthread_t thread;
  if (!monitor.stub || pthread_create(&thread, nullptr, monitor_stops, &monitor))
    monitoring.store(false);
  else
    pthread_detach(thread);
}

std::string desk::service::take_pool_stop(uint32_t sequence) {
  int slot = claimed_slot.load(std::memory_order_acquire);
  if (!slot || !sequence) return {};
  File gate(claimed_path);
  Record row{};
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX) || !read_owned(gate.fd, slot, row) ||
      row.stop_sequence != sequence || !row.stopped[0] ||
      !memchr(row.stopped, 0, sizeof(row.stopped))) return {};
  std::string name(row.stopped);
  row.stopped[0] = 0;
  return write_members(gate.fd, slot, row) ? name : std::string{};
}

namespace {
// 0x2a5208: field 20 after the comm field of /proc/<pid>/stat.
int64_t process_start_time(int pid) {
  if (pid <= 0) return 0;
  char path[64];
  snprintf(path, sizeof(path), "/proc/%d/stat", pid);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  char buf[1024] = {};
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n < 1) return 0;
  buf[n] = '\0';
  char* cursor = strrchr(buf, ')');
  if (!cursor) return 0;
  ++cursor;
  int field = 0;
  while (*cursor) {
    while (*cursor == ' ') ++cursor;
    if (!*cursor) return 0;
    ++field;
    if (field == 20) return strtoll(cursor, nullptr, 10);
    while (*cursor && *cursor != ' ') ++cursor;
  }
  return 0;
}

// 0x2a1b78: copy one string field from a shared slot record using the record
// version word (+4). A writer publishing a record keeps the version odd; only
// an even version is stable. Read the version, copy the field, issue a memory
// barrier, then confirm the version did not change. Up to eight attempts; on
// failure the output is cleared (same as the original returning 0).
//
// 0x2a49c0 selects the field offset: 0 getTarget (+0x28), 1 getProcName
// (+0x128), 2 secondary (+0x1a8), 3 getAppPkg (+0x2a8), default getProfile
// (+0x3a8). Each field is 0x100 bytes except process (+0x80).
bool read_record_field(int fd, off_t base, int field, char* out, size_t size) {
  if (!out || size == 0) return false;
  out[0] = '\0';
  const off_t field_offset =
      field == 0 ? offsetof(Record, primary)
      : field == 1 ? offsetof(Record, process)
      : field == 2 ? offsetof(Record, isolation)
      : field == 3 ? offsetof(Record, package)
                  : offsetof(Record, profile);
  const size_t field_size = field == 1 ? sizeof(Record::process) : sizeof(Record::primary);
  char buffer[sizeof(Record::primary) + 1] = {};
  for (int attempt = 0; attempt < 8; ++attempt) {
    uint32_t before = 0;
    if (pread(fd, &before, sizeof(before), base + offsetof(Record, sequence)) !=
        static_cast<ssize_t>(sizeof(before))) continue;
    if (before & 1u) continue;
    if (pread(fd, buffer, field_size, base + field_offset) !=
        static_cast<ssize_t>(field_size)) continue;
    buffer[field_size] = '\0';
    std::atomic_thread_fence(std::memory_order_acquire);
    uint32_t after = 0;
    if (pread(fd, &after, sizeof(after), base + offsetof(Record, sequence)) !=
        static_cast<ssize_t>(sizeof(after))) continue;
    if (after != before) continue;
    snprintf(out, size, "%.*s", static_cast<int>(size - 1 < field_size ? size - 1 : field_size),
             buffer);
    return true;
  }
  out[0] = '\0';
  return false;
}
}  // namespace

bool desk::service::query_slot_record(const std::string& pool_dir, int slot,
                                      const char* role, SlotRecord& out) {
  out = SlotRecord{};
  if (pool_dir.empty() || slot < 1 || slot > kSlots || !role) return false;
  File gate(pool_dir + "/pool.ipc");
  if (gate.fd < 0) return false;
  if (flock(gate.fd, LOCK_EX) != 0) return false;
  // 0x2a3ba8 -> 0x2a56a0: validate/rebuild the pool header before reading.
  if (!prepare_pool(gate.fd)) {
    flock(gate.fd, LOCK_UN);
    return false;
  }
  Record row{};
  const off_t offset = strcmp(role, "act") == 0 ? activity_offset(slot)
                      : strcmp(role, "rcv") == 0 ? worker_offset(Worker::receiver, slot)
                                                 : worker_offset(Worker::service, slot);
  bool ok = pread(gate.fd, &row, sizeof(row), offset) == sizeof(row) &&
            row.state == 2 && !(row.sequence & 1);
  if (ok) {
    // 0x2a3ba8 -> 0x2a1b78: every field copy goes through the versioned
    // reader, not a single blind pread.
    const bool fields_ok =
        read_record_field(gate.fd, offset, 0, out.target, sizeof(out.target)) &&
        read_record_field(gate.fd, offset, 1, out.process, sizeof(out.process)) &&
        read_record_field(gate.fd, offset, 3, out.package, sizeof(out.package)) &&
        read_record_field(gate.fd, offset, 4, out.profile, sizeof(out.profile));
    ok = fields_ok;
    if (ok) out.worker = row.worker;
    // 0x2a4b60 / 0x2a4d20: for a non-activity, non-receiver role, reading a
    // record with isolation stores the querying pid and /proc start time once
    // per client pid.
    const bool service_role = strcmp(role, "act") != 0 && strcmp(role, "rcv") != 0;
    if (service_role && row.has_isolation && row.client != getpid()) {
      row.client = getpid();
      row.client_start = static_cast<uint64_t>(process_start_time(row.client));
      pwrite(gate.fd, &row.client, sizeof(row.client), offset + offsetof(Record, client));
      pwrite(gate.fd, &row.client_start, sizeof(row.client_start),
             offset + offsetof(Record, client_start));
    }
  }
  flock(gate.fd, LOCK_UN);
  return ok;
}

void desk::service::worker_heartbeat(const std::string& pool_dir, int slot, const char* role) {
  if (pool_dir.empty() || slot < 1 || slot > kSlots || !role) return;
  static std::atomic<int> failures{0};
  File gate(pool_dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX) != 0) return;
  Record row{};
  const off_t base = strcmp(role, "act") == 0 ? activity_offset(slot)
                    : strcmp(role, "rcv") == 0 ? worker_offset(Worker::receiver, slot)
                                               : worker_offset(Worker::service, slot);
  if (pread(gate.fd, &row, sizeof(row), base) == sizeof(row) && row.state == 2 &&
      !(row.sequence & 1) && (!row.worker || row.worker == getpid())) {
    timespec ts{};
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
      int64_t now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
      pwrite(gate.fd, &now, sizeof(now), base + offsetof(Record, timestamp));
      if (!row.worker) {
        int32_t pid = getpid();
        pwrite(gate.fd, &pid, sizeof(pid), base + offsetof(Record, worker));
      }
      failures.store(0);
    }
  }
  flock(gate.fd, LOCK_UN);
}

bool desk::service::service_active(const std::string& dir, const char* cls) {
  if (dir.empty() || !cls || !*cls) return false;
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX) || !prepare_pool(gate.fd)) return false;
  bool active = false;
  for (int i = 1; i <= kSlots && !active; ++i) {
    Record row{};
    if (pread(gate.fd, &row, sizeof(row), service_offset(i)) != sizeof(row)) break;
    if (row.state != 2 || (row.sequence & 1) || row.exit_state || row.worker <= 0 ||
        row.class_count < 0 || row.class_count > 8) continue;
    if (!strncmp(row.primary, cls, sizeof(row.primary)) || member(row, cls) >= 0)
      active = true;
  }
  flock(gate.fd, LOCK_UN);
  return active;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_serviceActive(JNIEnv* env, jclass, jstring root, jstring cls) {
  return desk::service::service_active(utf(env, root), utf(env, cls).c_str()) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_xrdroid_venture_XrRuntime_receiverWorker(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jstring process, jstring receiver, jstring action) {
  return receiver_worker(utf(env, root), utf(env, session), utf(env, package),
                         utf(env, profile), utf(env, process), utf(env, receiver), utf(env, action));
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_requestServiceStop(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jstring process, jstring cls, jint count) {
  return allocate(utf(env, root), utf(env, session), utf(env, package),
                  utf(env, profile), utf(env, process), count, false, false, utf(env, cls), true);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_reserveServiceSlot(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jstring process, jstring cls, jint count, jboolean reserve,
    jobjectArray filters, jstring isolation) {
  return allocate(utf(env, root), utf(env, session), utf(env, package),
                  utf(env, profile), utf(env, process), count, reserve, false, utf(env, cls),
                  false, Worker::service, receiver_rows(env, filters), nullptr, utf(env, isolation));
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_xrdroid_venture_XrRuntime_claimServiceReservation(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jstring process, jstring cls, jint slot, jstring isolation) {
  WorkerStartup startup;
  int result = allocate(utf(env, root), utf(env, session), utf(env, package),
                        utf(env, profile), utf(env, process), slot, false, true, utf(env, cls),
                        false, Worker::service, {}, &startup, utf(env, isolation));
  if (!startup.package.empty())
    register_worker(env, nullptr, slot, Worker::service, std::move(startup));
  return result != 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_requestWorkerExit(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jint pid) {
  return worker_exit(utf(env, root), utf(env, session), utf(env, package),
                     utf(env, profile), pid, true);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_sanbuff_stub_StubService_advanceExit(JNIEnv*, jclass, jint from, jint to) {
  if (!((from == 1 && to == 2) || (from == 2 && (to == 3 || to == 4)))) return false;
  return advance_exit(from, to);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_reserveImmersiveSlot(JNIEnv* env, jclass, jstring root,
                                                      jstring package, jstring profile) {
  return desk::service::reserve_activity(utf(env, root), utf(env, package), utf(env, profile), true);
}

bool desk::service::confirm_activity(JNIEnv* env, jstring root, int slot, jstring package,
                                     jstring profile, jstring session, bool panel,
                                     std::string& late_package) {
  auto dir = utf(env, root);
  auto pkg = utf(env, package);
  auto id = utf(env, session);
  bool acquired = false;
  if (pkg.empty() || id.empty() || id.size() >= sizeof(Session::id) ||
      claim_activity(dir, slot, pkg, utf(env, profile), &acquired) != pkg) return false;
  if (!panel) return true;  // Immersive sessions retain their separate worker route.
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_EX)) return false;
  File lease(activity_lease(dir, slot));
  // claim_activity truncates a newly acquired lease. Subsequent pages
  // may confirm that same owner, never replace it or its receiver table.
  struct stat st{};
  if (lease.fd < 0 || fstat(lease.fd, &st)) return false;
  if (st.st_size != 0) return same_session(lease.fd, id);
  Session owner{};
  strcpy(owner.id, id.c_str());
  if (pwrite(lease.fd, &owner, sizeof(owner), 0) != sizeof(owner)) return false;
  if (acquired) late_package = pkg;
  return true;
}

namespace {
struct PanelOwner {
  int slot;
  int pid;
};
struct PanelRegistration {
  std::string receiver;
  std::string action;
};

// A zero slot resolves an existing session independently of the launcher's
// latest selection. Registered callbacks must still name their exact slot.
PanelOwner panel_owner(const std::string& dir, const std::string& id,
                       const std::string& pkg, const std::string& profile, int requested,
                       const PanelRegistration* registration = nullptr) {
  if (dir.empty() || pkg.empty() || id.empty()) return {};
  File gate(dir + "/pool.ipc");
  if (gate.fd < 0 || flock(gate.fd, LOCK_SH)) return {};
  const int last = requested ? requested : kSlots;
  for (int slot = requested ? requested : 1; slot <= last; ++slot) {
    Record row{};
    if (pread(gate.fd, &row, sizeof(row), activity_offset(slot)) != sizeof(row)) return {};
    if (row.worker <= 0 || !activity_identity(row, pkg, profile)) continue;
    File lease(activity_lease(dir, slot));
    if (lease.fd < 0 || !same_session(lease.fd, id)) continue;
    if (registration && !registered_for(lease.fd, registration->receiver, registration->action)) continue;
    if (flock(lease.fd, LOCK_EX | LOCK_NB) && errno == EWOULDBLOCK) return {slot, row.worker};
  }
  return {};
}
}  // namespace

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_panelOwnerSlot(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile) {
  return panel_owner(utf(env, root), utf(env, session), utf(env, package), utf(env, profile), 0).slot;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_panelOwnerPid(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jint slot, jstring receiver, jstring action) {
  if (slot < 1 || slot > kSlots) return 0;
  PanelRegistration registration{utf(env, receiver), utf(env, action)};
  return panel_owner(utf(env, root), utf(env, session), utf(env, package), utf(env, profile),
                     slot, receiver || action ? &registration : nullptr).pid;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_xrdroid_venture_XrRuntime_receiverSlot(JNIEnv* env, jclass, jstring root,
    jstring session, jstring package, jstring profile, jstring process, jstring cls, jint slot,
    jobjectArray filters) {
  // Only a sender passes zero. A recipient must identify its concrete RcvN.
  if (slot < 0 || slot > kSlots) return 0;
  WorkerStartup startup;
  int result = allocate(utf(env, root), utf(env, session), utf(env, package),
                        utf(env, profile), utf(env, process), slot ? slot : kSlots,
                        !slot, slot != 0, utf(env, cls), false, Worker::receiver,
                        receiver_rows(env, filters), &startup);
  if (!startup.package.empty())
    register_worker(env, nullptr, slot, Worker::receiver, std::move(startup));
  return result;
}
