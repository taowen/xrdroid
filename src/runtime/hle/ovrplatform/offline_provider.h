// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

#include "hle/ovrplatform/provider.h"
#include "hle/ovrplatform/session.h"

namespace venture::ovrplatform {

// Local store-side Platform handlers for sandboxed APKs, ported from arctrl
// OvrPlatformHook.cpp / quest_platform.cpp / quest_iap.cpp. Identity, user
// proof and access tokens still come from the signed-in Meta account provider;
// assets, achievements and leaderboards answer locally without Meta calls.
// asset_root is the guest OBB directory asset file paths are reported under
// (empty when the import has none).
void register_offline_handlers(Session& session, std::string asset_root = {});

}  // namespace venture::ovrplatform
