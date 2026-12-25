#pragma once

#include <jni.h>
#include <cstdint>
#include <string>
#include <vector>

namespace desk::service {
int reserve_activity(const std::string& dir, const std::string& pkg,
                     const std::string& profile, bool immersive);
std::string claim_activity(const std::string& dir, int slot,
                           const std::string& pkg = {}, const std::string& profile = {},
                           bool* acquired = nullptr);
bool confirm_activity(JNIEnv* env, jstring root, int slot, jstring package, jstring profile,
                      jstring session, bool panel, std::string& late_package);
enum class Worker { service, receiver };
// Per-process slice of the reference class and action tables (0x100 and
// 0x800 strides). The process and session already belong to the lease.
struct ReceiverRow {
  char name[256], permission[256], actions[16][128];
};
using ReceiverRows = std::vector<ReceiverRow>;
struct WorkerStartup {
  std::string package, session;
  ReceiverRows rows;
};
void register_worker(JNIEnv* env, jobject app, int slot, Worker role, WorkerStartup startup);
void stage_registrations(ReceiverRows rows);
bool publish_registrations();
ReceiverRows startup_receivers(JNIEnv* env, jobject app, const std::string& package, int slot,
                               const char* worker_session = nullptr);
WorkerStartup claim_startup(const std::string& dir, int slot, Worker role);
void start_stop_monitor(JNIEnv* env);
void consume_pool_stop(JNIEnv* env, uint32_t sequence);
std::string take_pool_stop(uint32_t sequence);
bool record_start_receipt(int32_t start_id);
void pool_membership(const char* cls, bool added);
bool service_active(const std::string& dir, const char* cls);

// 0x2a3ba8: read one slot record field set (getTarget/getProcName/getAppPkg/
// getProfile) from the shared pool. `role` is the cmdline role (act/svc/rcv).
struct SlotRecord {
  char target[512];  // 0x2958cc copies getTarget() into a 0x200-byte buffer
  char process[128];
  char package[256];
  char profile[256];
  int32_t worker;
};
bool query_slot_record(const std::string& pool_dir, int slot, const char* role, SlotRecord& out);
// 0x2a44ec: refresh the liveness timestamp/worker of the claimed slot.
void worker_heartbeat(const std::string& pool_dir, int slot, const char* role);
}
