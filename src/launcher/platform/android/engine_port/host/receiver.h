#pragma once

#include "service/process_slots.h"

namespace desk::host {
void register_process_receivers(JNIEnv* env, jobject app, int slot, bool service_worker,
                                const service::ReceiverRows& rows);
}
