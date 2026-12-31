// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <memory>

#include "hle/ovrplatform/provider.h"
#include "hle/ovrplatform/session.h"

namespace venture::ovrplatform {

// Pure-offline Meta Platform provider and handlers for locally imported APKs,
// ported from arctrl OvrPlatformHook.cpp. Never performs Binder IPC or HTTP.
std::shared_ptr<Provider> offline_provider();
void register_offline_handlers(Session& session);

}  // namespace venture::ovrplatform
