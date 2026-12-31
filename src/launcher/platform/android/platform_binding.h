#pragma once
#include "common/android/headset_games.h"
#include "common/json.h"

namespace venture::launcher::headset {
// Call after authenticating the caller and looking up the launch record.
// The broker supports app selection for development imports. A store build
// already has its app selected, including on the very first credentials call.
inline bool matches_platform_app(const android::HeadsetGame& game, const Json& request) {
  if (game.binary_id.empty()) return true;  // local import
  if (game.app_id.empty()) return false;
  if (!request.contains("appId")) return str(request, "op") != "credentials";
  return str(request, "appId") == game.app_id;
}
}  // namespace venture::launcher::headset
