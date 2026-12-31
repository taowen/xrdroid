// SPDX-License-Identifier: GPL-3.0-or-later
#include "hle/ovrplatform/offline_provider.h"

#include <cstdint>
#include <string>
#include <string_view>

#include "hle/ovrplatform/model.h"
#include "hle/ovrplatform/request_args.h"

namespace venture::ovrplatform {
namespace {

constexpr std::uint64_t kOfflineUserId = 10000000000000001ULL;
constexpr char kOfflineOculusId[] = "10000000000000001";
constexpr char kOfflineDisplayName[] = "Player";
constexpr char kOfflineAccessToken[] = "OC|10000000000000001|";
constexpr std::int32_t kOfflineLeaderboardErrorCode = 1001;
constexpr char kOfflineLeaderboardErrorMessage[] = "No signed-in Meta user";

class OfflineProvider final : public Provider {
 public:
  Error prepare() override { return {}; }
  Result entitlement(std::stop_token) override { return {}; }
  Result logged_in_user(std::stop_token) override {
    return {{}, User{kOfflineUserId, kOfflineOculusId, kOfflineDisplayName}};
  }
  Result access_token(std::stop_token) override {
    return {{}, User{kOfflineUserId, kOfflineOculusId, kOfflineDisplayName}, kOfflineAccessToken};
  }
  Result user_proof(std::stop_token) override { return {{}, {}, {}}; }
  Result heartbeat(std::string_view, std::stop_token) override {
    // Return identity_mismatch so Session's presence thread stops immediately without retrying.
    return {failure(ErrorCode::identity_mismatch)};
  }
  HttpResponse graph_request(HttpRequest, std::stop_token) override {
    return {0, {}, failure(ErrorCode::unauthenticated)};
  }
  Result service(std::string_view name, const RequestArgs& args, std::stop_token) override {
    if (args.error) return {args.error};
    if (name == "ovr_UserAgeCategory_Get") {
      Result r;
      r.model = {"UserAccountAgeCategory", {{"AgeCategory", std::int32_t(0)}}};
      return r;
    }
    if (name == "ovr_User_Get") {
      Result r;
      r.model = user_model(kOfflineUserId, kOfflineOculusId, kOfflineDisplayName);
      return r;
    }
    if (name == "ovr_User_GetOrgScopedID") {
      Result r;
      r.model = {"OrgScopedID", {{"ID", kOfflineUserId}}};
      return r;
    }
    return {unsupported_operation(name)};
  }
};

Result empty_model_result(const char* kind, const RequestArgs& args) {
  if (args.error) return {args.error};
  Result r;
  r.model = {kind};
  return r;
}

}  // namespace

std::shared_ptr<Provider> offline_provider() {
  return std::make_shared<OfflineProvider>();
}

void register_offline_handlers(Session& session) {
  // Override proof_handler's non-empty check so local guests receive an empty
  // UserProof nonce without blocking initialization (matching arctrl).
  session.register_handler(
      "ovr_User_GetUserProof",
      {[](Provider&, const RequestArgs& args, std::stop_token) -> Result {
         if (args.error) return {args.error};
         Result r;
         r.model = {"UserProof", {{"Nonce", std::string{}}}};
         return r;
       },
       "UserProof"});
  session.register_handler(
      "ovr_AssetFile_GetList",
      {[](Provider&, const RequestArgs& args, std::stop_token) -> Result {
         return empty_model_result("AssetDetailsArray", args);
       },
       "AssetDetailsArray"});
  session.register_handler(
      "ovr_Achievements_GetAllProgress",
      {[](Provider&, const RequestArgs& args, std::stop_token) -> Result {
         return empty_model_result("AchievementProgressArray", args);
       },
       "AchievementProgressArray"});
  session.register_handler(
      "ovr_Achievements_GetAllDefinitions",
      {[](Provider&, const RequestArgs& args, std::stop_token) -> Result {
         return empty_model_result("AchievementDefinitionArray", args);
       },
       "AchievementDefinitionArray"});
  auto leaderboard_err = [](Provider&, const RequestArgs& args, std::stop_token) -> Result {
    if (args.error) return {args.error};
    return {Error{ErrorCode::unauthenticated, 0, kOfflineLeaderboardErrorMessage,
                  kOfflineLeaderboardErrorCode}};
  };
  session.register_handler("ovr_Leaderboard_WriteEntry",
                           {leaderboard_err, "LeaderboardUpdateStatus"});
  session.register_handler("ovr_Leaderboard_WriteEntryWithSupplementaryMetric",
                           {leaderboard_err, "LeaderboardUpdateStatus"});
}

}  // namespace venture::ovrplatform
