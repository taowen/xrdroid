// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone Android executable. Build with the NDK clang++ driver and
// -std=c++20 -static-libstdc++ and run from adb shell on an idle test device.
// It creates and removes only its own mkdtemp directory.
#ifdef NDEBUG
#error This executable requires assertions.
#endif
#include "../../src/launcher/platform/android/engine_port/service/process_slots.cpp"
#include <cassert>
#include <cstdio>
#include <sys/wait.h>
int main() {
  char root[] = "/data/local/tmp/xr-pool-XXXXXX";
  assert(mkdtemp(root));
  auto reserve = [&](const char *s, bool r = true) {
    return allocate(root, s, "app", "profile", "app:svc", 10, r, false,
                    "Service");
  };
  assert(!reserve("A", false));
  assert(reserve("A") == 1 && reserve("A") == 1);
  using desk::service::reserve_activity;
  using desk::service::claim_activity;
  assert(reserve_activity(root, "game", "profile", false) == 1);
  assert(reserve_activity(root, "game", "profile", false) == 1);
  assert(reserve_activity(root, "game", "other", false) == 2);
  assert(!reserve_activity(root, "xr", "profile", true));
  assert(!reserve_activity(root, std::string(128, 'x'), "profile", false));
  {
    File pool(std::string(root) + "/pool.ipc");
    Record activity{};
    assert(pread(pool.fd, &activity, sizeof(activity), 0x50) == sizeof(activity));
    assert(!strcmp(activity.primary, "game") && !strcmp(activity.process, "game"));
    assert(!strcmp(activity.package, "game") && !strcmp(activity.profile, "profile"));
    assert(!activity.worker && activity.requester == getpid() && activity.state == 2);
    int ready[2], finish[2];
    assert(!pipe(ready) && !pipe(finish));
    int child = fork();
    assert(child >= 0);
    char token;
    if (!child) {
      assert(claim_activity(root, 1) == "game");
      assert(claim_activity(root, 1, "game", "other").empty());
      assert(claim_activity(root, 1, "other", "profile").empty());
      assert(claim_activity(root, 1, "game", "profile") == "game");
      assert(claim_activity(root, 2).empty());
      assert(write(ready[1], "x", 1) == 1);
      assert(read(finish[0], &token, 1) == 1);
      _exit(0);
    }
    close(ready[1]);
    close(finish[0]);
    assert(read(ready[0], &token, 1) == 1);
    assert(pread(pool.fd, &activity, sizeof(activity), activity_offset(1)) == sizeof(activity));
    assert(activity.worker == child);
    activity.timestamp -= 31000;
    assert(publish_at(pool.fd, activity_offset(1), activity));
    assert(!reserve_activity(root, "xr", "profile", true));
    assert(claim_activity(root, 1, "game", "profile").empty());
    assert(reserve_activity(root, "game", "profile", false) == 1);
    assert(reserve("A", false) == 1);
    assert(write(finish[1], "x", 1) == 1);
    int status;
    assert(waitpid(child, &status, 0) == child && status == 0);
    close(ready[0]);
    close(finish[1]);
    assert(reserve_activity(root, "xr", "profile", true) == 1);
    assert(pread(pool.fd, &activity, sizeof(activity), activity_offset(1)) == sizeof(activity));
    activity.timestamp -= 31000;
    assert(publish_at(pool.fd, activity_offset(1), activity));
    assert(claim_activity(root, 1).empty());
    assert(reserve_activity(root, "next", "profile", false) == 1);
    assert(claim_activity(root, 1, "xr", "profile").empty());
    puts("PASS shared Activity and Service pool, role isolation, early claim, profile, live lease, death, expiry and XR slot 1");
  }
  {
    File pool(std::string(root) + "/pool.ipc");
    Record initial{};
    assert(pread(pool.fd, &initial, sizeof(initial), service_offset(1)) == sizeof(initial));
    assert(!strcmp(reinterpret_cast<const char*>(&initial) + 0x3a8, "profile"));
    assert(!strcmp(initial.package, "app"));
    assert(!reserve("B", false));
  }
  assert(allocate(root, "A", "app", "other", "app:svc", 10, true, false,
                  "Service") == 2);
  assert(allocate(root, "A", "app2", "profile", "app:svc", 10, true, false,
                  "Service") == 3);
  assert(!allocate(root, "A", "app", "profile", std::string(256, 'x'), 10, true,
                   false, "Service"));
  {
    auto broadcast = [&](const char* id, const char* name, const char* cls, int slot = 0) {
      return allocate(root, id, "app", "profile", name, slot ? slot : 10,
                      !slot, slot != 0, cls, false, Worker::receiver);
    };
    assert(broadcast("A", "app:eleventh", "First") == 1);
    assert(broadcast("A", "app:eleventh", "Sibling") == 1);
    assert(broadcast("B", "app:eleventh", "First") == 2);
    assert(broadcast("A", "app:another", "First") == 3);
    File pool(std::string(root) + "/pool.ipc");
    Record row{};
    assert(pread(pool.fd, &row, sizeof(row), 0x50 + 0x11300) == sizeof(row));
    assert(row.state == 2 && !row.worker && !strcmp(row.primary, "First") &&
           !strcmp(row.process, "app:eleventh") && !strcmp(row.profile, "profile"));
    int child = fork();
    assert(child >= 0);
    if (!child) {
      assert(desk::service::claim_startup(root, 1, Worker::receiver) == "app");
      assert(!claimed_slot.load() && claimed_path.empty());
      assert(!broadcast("B", "app:eleventh", "First", 1));
      assert(!broadcast("A", "app:another", "First", 1));
      assert(!broadcast("A", "app:eleventh", "First", 2));
      assert(broadcast("A", "app:eleventh", "First", 1) == 1);
      assert(broadcast("A", "app:eleventh", "Sibling", 1) == 1);
      assert(!desk::service::claim_startup(root, 1).size());
      assert(!receiver_worker(root, "A", "app", "profile", "app:eleventh"));
      assert(!worker_exit(root, "A", "app", "profile", getpid(), true));
      _exit(0);
    }
    int status;
    assert(waitpid(child, &status, 0) == child && status == 0);
    assert(!broadcast("A", "app:eleventh", "First", 1));
    assert(broadcast("C", "app:next", "Another") == 1);
    assert(!broadcast("A", "app:eleventh", "Sibling", 1));
    assert(reserve("A", false) == 1);
    assert(pread(pool.fd, &row, sizeof(row), worker_offset(Worker::receiver, 1)) == sizeof(row));
    row.timestamp -= 31000;
    assert(publish_at(pool.fd, worker_offset(Worker::receiver, 1), row));
    assert(desk::service::claim_startup(root, 1, Worker::receiver).empty());
    assert(!broadcast("C", "app:next", "Another", 1));
    puts("PASS receiver on demand, sibling reuse, session and process isolation, raw offset, role isolation, expiry, worker death and stale broadcast");
  }
  auto receiver = [&] { return receiver_worker(root, "A", "app", "profile", "app:svc"); };
  assert(!receiver());  // a reservation has no live owner
  int p[2], q[2];
  assert(pipe(p) == 0 && pipe(q) == 0);
  int pid = fork();
  assert(pid >= 0);
  if (!pid) {
    assert(desk::service::claim_startup(root, 0).empty());
    assert(desk::service::claim_startup(root, 11).empty());
    assert(desk::service::claim_startup(root, 4).empty());
    assert(desk::service::claim_startup(root, 1) == "app");
    assert(desk::service::claim_startup(root, 2).empty());
    assert(!allocate(root, "B", "app", "profile", "app:svc", 1, false, true,
                     "Service"));
    assert(allocate(root, "A", "app", "profile", "app:svc", 1, false, true,
                    "Service") == 1);
    assert(allocate(root, "A", "app", "profile", "app:svc", 1, false, true,
                    "Service") == 1);
    assert(!allocate(root, "A", "app", "other", "app:svc", 2, false, true,
                     "Service"));
    using desk::service::pool_membership;
    assert(receiver() == ((jlong(getpid()) << 32) | 1));  // before first service
    pool_membership("First", true);
    assert(receiver() == ((jlong(getpid()) << 32) | 1));
    pool_membership("First", true);
    pool_membership("Second", true);
    pool_membership("First", false);
    File f(std::string(root) + "/pool.ipc");
    Record record{};
    auto read_members = [&] {
      assert(pread(f.fd, &record, sizeof(record), service_offset(1)) ==
             sizeof(record));
      assert(record.state == 2 && !(record.sequence & 1));
    };
    read_members();
    assert(record.has_services && record.class_count == 1 &&
           member(record, "Second") == 0);
    pool_membership("Second", false);
    read_members();
    assert(!record.has_services && !record.class_count);
    assert(receiver() == ((jlong(getpid()) << 32) | 1));  // idle Application
    for (int i = 0; i < 9; i++)
      pool_membership(std::to_string(i).c_str(), true);
    read_members();
    assert(record.class_count == 8 && member(record, "8") == -1);
    assert(!desk::service::record_start_receipt(0));
    assert(desk::service::record_start_receipt(37));
    assert(enable_monitor(f.fd, 1));
    read_members();
    assert(record.last_start_id == 37 && record.monitor_ready == 1 && !record.exit_state);
    assert(desk::service::record_start_receipt(42));
    assert(write(p[1], "x", 1) == 1);
    char c;
    assert(read(q[0], &c, 1) == 1);
    using desk::service::take_pool_stop;
    bool exiting = false;
    auto first = poll_stop(f.fd, 1, &exiting);
    assert(exiting && advance_exit(1, 2));
    assert(!advance_exit(1, 2));
    assert(advance_exit(2, 3) && !advance_exit(2, 3));
    read_members();
    assert(record.last_start_id == 42 && record.monitor_ready == 1 && record.exit_state == 3);
    assert(poll_stop(f.fd, 1, &exiting) == first && !exiting);
    assert(first && take_pool_stop(first + 1).empty());
    assert(take_pool_stop(first) == "1");
    assert(take_pool_stop(first).empty() && !poll_stop(f.fd, 1));
    read_members();
    assert(record.class_count == 7 && member(record, "2") == 1);
    assert(write(p[1], "x", 1) == 1);
    assert(read(q[0], &c, 1) == 1);
    auto stale = poll_stop(f.fd, 1);
    assert(stale && stale != first);
    pool_membership("2", false);
    pool_membership("2", true);
    assert(take_pool_stop(stale).empty());
    read_members();
    assert(member(record, "2") >= 0 && record.class_count == 7);
    assert(write(p[1], "x", 1) == 1);
    assert(read(q[0], &c, 1) == 1);
    auto restart = poll_stop(f.fd, 1);
    assert(restart);
    pool_membership("2", true);
    assert(take_pool_stop(restart).empty());
    for (int i = 2; i < 8; ++i)
      pool_membership(std::to_string(i).c_str(), false);
    assert(write(p[1], "x", 1) == 1);
    assert(read(q[0], &c, 1) == 1);
    assert(!poll_stop(f.fd, 1));
    _exit(0);
  }
  close(p[1]);
  close(q[0]);
  char c;
  assert(read(p[0], &c, 1) == 1);
  File reader(std::string(root) + "/pool.ipc");
  Record shared{};
  assert(pread(reader.fd, &shared, sizeof(shared), service_offset(1)) ==
         sizeof(shared));
  assert(shared.class_count == 8 && member(shared, "7") == 7);
  assert(receiver() == ((jlong(pid) << 32) | 1));
  assert(!receiver_worker(root, "B", "app", "profile", "app:svc"));
  assert(!receiver_worker(root, "A", "other", "profile", "app:svc"));
  assert(!receiver_worker(root, "A", "app", "other", "app:svc"));
  assert(!receiver_worker(root, "A", "app", "profile", "app"));
  assert(reserve("A", false) == 1);
  assert(!allocate(root, "A", "app", "profile", "app:svc", 1, false, true,
                   "Service"));
  assert(reserve("B") == 4);
  auto stop = [&](const char *name) {
    return allocate(root, "A", "app", "profile", "app:svc", 10, false, false,
                    name, true);
  };
  assert(stop("1") == -1 && stop("1") == -1);
  assert(stop("2") == 1);
  assert(!worker_exit(root, "B", "app", "profile", pid, true));
  assert(!worker_exit(root, "A", "app", "other", pid, true));
  assert(!worker_exit(root, "A", "app2", "profile", pid, true));
  assert(!worker_exit(root, "A", "app", "profile", getpid(), true));
  assert(worker_exit(root, "A", "app", "profile", pid, true) == 1);
  assert(!receiver());
  assert(worker_exit(root, "A", "app", "profile", pid, true) == 1);
  assert(!receiver());
  assert(write(q[1], "x", 1) == 1);
  assert(read(p[0], &c, 1) == 1);
  assert(worker_exit(root, "A", "app", "profile", pid, true) == 3);
  assert(stop("2") == -1);
  assert(write(q[1], "x", 1) == 1);
  assert(read(p[0], &c, 1) == 1);
  assert(worker_exit(root, "A", "app", "profile", pid, true) == 3);
  assert(stop("2") == -1);
  assert(write(q[1], "x", 1) == 1);
  assert(read(p[0], &c, 1) == 1);
  assert(stop("0") == 1);
  assert(write(q[1], "x", 1) == 1);
  int st;
  assert(waitpid(pid, &st, 0) == pid && st == 0);
  assert(!worker_exit(root, "A", "app", "profile", pid, true));
  assert(!receiver());
  assert(!reserve("A", false));
  assert(reserve("C") == 1);
  assert(!allocate(root, "A", "app", "profile", "app:svc", 1, false, true,
                   "Service"));
  File gate(std::string(root) + "/pool.ipc");
  Record row{};
  assert(pread(gate.fd, &row, sizeof(row), service_offset(1)) == sizeof(row));
  assert(row.state == 2 && !strcmp(row.primary, "Service"));
  row.timestamp -= 31000;
  assert(publish(gate.fd, 1, row));
  assert(desk::service::claim_startup(root, 1).empty());
  assert(!reserve("C", false));
  assert(!allocate(root, "C", "app", "profile", "app:svc", 1, false, true,
                   "Service"));
  int children[8];
  for (int i = 0; i < 8; i++) {
    children[i] = fork();
    assert(children[i] >= 0);
    if (!children[i])
      _exit(reserve("D") == 1 ? 0 : 1);
  }
  for (int child : children)
    assert(waitpid(child, &st, 0) == child && st == 0);
  for (int i = 5; i <= 10; i++)
    assert(reserve(std::to_string(i).c_str()) == i);
  assert(!reserve("overflow"));
  assert(reserve("D", false) == 1);
  {
    File lease(std::string(root) + "/xr-service-1");
    assert(!ftruncate(lease.fd, 1));
    assert(!reserve("D", false));
    assert(desk::service::claim_startup(root, 1).empty());
  }
  for (int i = 1; i <= 10; i++)
    unlink((std::string(root) + "/xr-service-" + std::to_string(i)).c_str());
  for (int i = 1; i <= 10; i++)
    unlink(activity_lease(root, i).c_str());
  for (int i = 1; i <= 10; i++)
    unlink(worker_lease(root, Worker::receiver, i).c_str());
  unlink((std::string(root) + "/pool.ipc").c_str());
  assert(!rmdir(root));
  puts("PASS raw profile, early startup, truncated lease rejection, receiver worker identity, lease and exit, worker exit identity, ack, stale lease, shared stop, duplicate, pending collision, replacement, restart, "
       "last member, shared membership, isolated identity, worker claim/death, "
       "stale "
       "stop, expiration, "
       "concurrent reservation, capacity");
}
