#pragma once

#include "service/process_slots.h"
#include <memory>

namespace desk::host {
service::ReceiverRows register_process_receivers(JNIEnv* env, jobject app, int slot, const char* role,
                                                service::ReceiverRows rows);
std::shared_ptr<const service::ReceiverRows> publish_receiver_rows(service::ReceiverRows rows);
jstring receiver_for_action(JNIEnv* env, jstring action);
}
