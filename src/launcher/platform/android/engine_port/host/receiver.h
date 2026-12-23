#pragma once

#include "service/process_slots.h"

namespace desk::host {
bool has_panel_receivers();
void register_process_receivers(JNIEnv* env, jobject app, int slot, const char* role,
                                const service::ReceiverRows& rows);
}
