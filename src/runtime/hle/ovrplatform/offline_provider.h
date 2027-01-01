// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <memory>
#include <string>

#include "hle/ovrplatform/provider.h"
#include "hle/ovrplatform/session.h"

namespace venture::ovrplatform {

// Pure-offline Meta Platform provider and handlers for locally imported APKs,
// ported from arctrl OvrPlatformHook.cpp / quest_platform.cpp / quest_iap.cpp.
// Never performs Binder IPC or HTTP.
std::shared_ptr<Provider> offline_provider();
// asset_root is the guest OBB directory asset file paths are reported under
// (empty when the import has none).
void register_offline_handlers(Session& session, std::string asset_root = {});

}  // namespace venture::ovrplatform
