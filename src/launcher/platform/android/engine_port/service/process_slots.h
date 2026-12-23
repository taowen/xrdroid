#pragma once

#include <jni.h>
#include <cstdint>
#include <string>

namespace desk::service {
int reserve_activity(const std::string& dir, const std::string& pkg,
                     const std::string& profile, bool immersive);
std::string claim_activity(const std::string& dir, int slot,
                           const std::string& pkg = {}, const std::string& profile = {});
enum class Worker { service, receiver };
std::string claim_startup(const std::string& dir, int slot, Worker role = Worker::service);
void start_stop_monitor(JNIEnv* env);
std::string take_pool_stop(uint32_t sequence);
bool record_start_receipt(int32_t start_id);
void pool_membership(const char* cls, bool added);
}
