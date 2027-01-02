// SPDX-License-Identifier: GPL-3.0-or-later
#include "hle/ovrplatform/offline_provider.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#include "common/environment.h"
#include "hle/ovrplatform/model.h"
#include "hle/ovrplatform/request_args.h"

namespace venture::ovrplatform {
namespace {

constexpr std::uint64_t kOfflineUserId = 10000000000000001ULL;
constexpr char kOfflineOculusId[] = "10000000000000001";
constexpr char kOfflineDisplayName[] = "Player";
constexpr char kOfflineAccessToken[] = "OC|10000000000000001|";
// arctrl hands out a non-empty nonce ("1") so titles that require a User Proof
// before logging in (Photon's SendLoginRequestWhenAllReady) can proceed.
constexpr char kOfflineUserProofNonce[] = "1";
constexpr std::int32_t kOfflineLeaderboardErrorCode = 1001;
constexpr char kOfflineLeaderboardErrorMessage[] = "No signed-in Meta user";

User offline_user() { return {kOfflineUserId, kOfflineOculusId, kOfflineDisplayName}; }

std::string quest_setting(const char* property, const char* environment_name) {
#ifdef __ANDROID__
  char value[PROP_VALUE_MAX] = {};
  if (__system_property_get(property, value) > 0) return value;
#endif
  if (const char* value = environment::getenv(environment_name); value && *value)
    return value;
  return {};
}

// The sandbox cannot mint a Meta-signed access token, but a title that trades
// one for its own session can be handed a real token without a rebuild:
//   adb shell setprop debug.arctrl.quest.access_token "<token>"
std::string offline_access_token() {
  auto token = quest_setting("debug.arctrl.quest.access_token", "VENTURE_QUEST_ACCESS_TOKEN");
  return token.empty() ? std::string(kOfflineAccessToken) : token;
}

// Mirrors arctrl's QuestPlatformUserGet*: every optional user field resolves
// to an empty string (or online presence) instead of a null pointer so games
// that marshal them unconditionally do not crash.
Model offline_user_model() {
  auto user = user_model(kOfflineUserId, kOfflineOculusId, kOfflineDisplayName);
  for (const char* field : {"ImageUrl", "SmallImageUrl", "InviteToken", "Presence",
                            "PresenceDeeplinkMessage", "PresenceDestinationApiName",
                            "PresenceLobbySessionId", "PresenceMatchSessionId"})
    user.fields.emplace(field, std::string{});
  user.fields.emplace("PresenceStatus", std::uint32_t{1});  // ovrUserPresenceStatus_Online
  return user;
}

template <class T>
const T* argument(const RequestArgs& args, std::size_t index) {
  return index < args.values.size() ? std::get_if<T>(&args.values[index]) : nullptr;
}

Result empty_model_result(const char* kind, const RequestArgs& args) {
  if (args.error) return {args.error};
  Result r;
  r.model = {kind};
  return r;
}

// Asset selectors are either an ovrID (Status/StatusById/Download/...) or a
// file name (StatusByName/DownloadByName/...). The offline import ships every
// asset it declares, so status always answers "installed" (matching arctrl's
// kAssetFileInstalled) and downloads finish immediately.
struct AssetSelector {
  std::uint64_t id = 0;
  std::string name;
};

AssetSelector asset_selector(const RequestArgs& args) {
  AssetSelector selector;
  if (args.values.empty()) return selector;
  if (auto* value = std::get_if<std::uint64_t>(&args.values[0]))
    selector.id = *value;
  else if (auto* value = std::get_if<std::string>(&args.values[0]))
    selector.name = *value;
  return selector;
}

std::string asset_path(const AssetSelector& selector, const std::string& root) {
  return selector.name.empty() || root.empty() ? std::string{} : root + "/" + selector.name;
}

Result asset_details_result(const std::string& root, const RequestArgs& args) {
  if (args.error) return {args.error};
  const auto selector = asset_selector(args);
  Result r;
  r.model = {"AssetDetails",
             {{"AssetId", selector.id},
              {"AssetType", std::string{"default"}},
              {"DownloadStatus", std::string{"installed"}},
              {"Filepath", asset_path(selector, root)},
              {"IapStatus", std::string{"free"}},
              {"Metadata", std::string{}}}};
  return r;
}

Result asset_download_result(const std::string& root, const RequestArgs& args) {
  if (args.error) return {args.error};
  const auto selector = asset_selector(args);
  Result r;
  r.model = {"AssetFileDownloadResult",
             {{"AssetId", selector.id}, {"Filepath", asset_path(selector, root)}}};
  return r;
}

Result asset_removal_result(const std::string& root, const RequestArgs& args, bool cancel) {
  if (args.error) return {args.error};
  const auto selector = asset_selector(args);
  Result r;
  r.model = {cancel ? "AssetFileDownloadCancelResult" : "AssetFileDeleteResult",
             {{"AssetId", selector.id},
              {"AssetFileId", selector.id},
              {"Filepath", asset_path(selector, root)},
              {"Success", true}}};
  return r;
}

Result asset_delete_result(const std::string& root, const RequestArgs& args) {
  return asset_removal_result(root, args, false);
}

Result asset_cancel_result(const std::string& root, const RequestArgs& args) {
  return asset_removal_result(root, args, true);
}

Result achievement_update_result(const RequestArgs& args, bool unlocked) {
  if (args.error) return {args.error};
  const auto* value = argument<std::string>(args, 0);
  Result r;
  r.model = {"AchievementUpdate",
             {{"Name", value ? *value : std::string{}}, {"JustUnlocked", unlocked}}};
  return r;
}

using ModelHandler = Result (*)(const std::string&, const RequestArgs&);

HandlerSpec empty_model_handler(const char* kind) {
  return {[kind](Provider&, const RequestArgs& args, std::stop_token) -> Result {
            return empty_model_result(kind, args);
          },
          kind};
}

HandlerSpec asset_handler(std::string root, ModelHandler fn, const char* kind) {
  return {[root = std::move(root), fn](Provider&, const RequestArgs& args, std::stop_token) {
            return fn(root, args);
          },
          kind};
}

void register_each(Session& session, std::initializer_list<const char*> names,
                   const HandlerSpec& spec) {
  for (const char* name : names) session.register_handler(name, spec);
}

class OfflineProvider final : public Provider {
 public:
  Error prepare() override { return {}; }
  Result entitlement(std::stop_token) override { return {}; }
  Result logged_in_user(std::stop_token) override {
    Result result;
    result.user = offline_user();
    result.model = offline_user_model();
    return result;
  }
  Result access_token(std::stop_token) override {
    Result result;
    result.user = offline_user();
    result.text = offline_access_token();
    result.model = {"String", {{"Value", result.text}}};
    return result;
  }
  Result user_proof(std::stop_token) override {
    Result result;
    result.text = kOfflineUserProofNonce;
    result.model = {"UserProof", {{"Nonce", std::string{kOfflineUserProofNonce}}}};
    return result;
  }
  Result heartbeat(std::string_view, std::stop_token) override {
    // Return identity_mismatch so Session's presence thread stops immediately without retrying.
    return {failure(ErrorCode::identity_mismatch)};
  }
  HttpResponse graph_request(HttpRequest request, std::stop_token) override {
    // Social reads/writes keep their answer shape without a Meta token: the
    // offline player has no friends, destinations or invitable users. Returning
    // unauthenticated here made a signed-in launch that fell back offline get
    // -20001 from ovr_User_GetLoggedInUserFriends.
    if (request.endpoint == "social-send-invites")
      return {200, R"({"invites":{"data":[]}})", {}};
    if (request.endpoint == "social-friends" || request.endpoint == "social-destinations" ||
        request.endpoint == "social-invitable")
      return {200, R"({"data":[]})", {}};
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
      r.model = offline_user_model();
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

}  // namespace

std::shared_ptr<Provider> offline_provider() {
  return std::make_shared<OfflineProvider>();
}

void register_offline_handlers(Session& session, std::string asset_root) {
  // Downloadable assets. arctrl answers every status query "installed" so a
  // title does not send the player to a store download it cannot perform.
  register_each(session, {"ovr_AssetFile_GetList"}, empty_model_handler("AssetDetailsArray"));
  register_each(session,
                {"ovr_AssetFile_Status", "ovr_AssetFile_StatusById", "ovr_AssetFile_StatusByName"},
                asset_handler(asset_root, asset_details_result, "AssetDetails"));
  register_each(session,
                {"ovr_AssetFile_Download", "ovr_AssetFile_DownloadById",
                 "ovr_AssetFile_DownloadByName"},
                asset_handler(asset_root, asset_download_result, "AssetFileDownloadResult"));
  register_each(session,
                {"ovr_AssetFile_Delete", "ovr_AssetFile_DeleteById", "ovr_AssetFile_DeleteByName"},
                asset_handler(asset_root, asset_delete_result, "AssetFileDeleteResult"));
  register_each(session,
                {"ovr_AssetFile_DownloadCancel", "ovr_AssetFile_DownloadCancelById",
                 "ovr_AssetFile_DownloadCancelByName"},
                asset_handler(asset_root, asset_cancel_result, "AssetFileDownloadCancelResult"));

  // Achievements and leaderboards: the offline sandbox has no Meta backend, so
  // reads are empty and local writes succeed without a server round trip.
  register_each(session,
                {"ovr_Achievements_GetAllProgress", "ovr_Achievements_GetProgressByName",
                 "ovr_Achievements_GetNextAchievementProgressArrayPage"},
                empty_model_handler("AchievementProgressArray"));
  register_each(session,
                {"ovr_Achievements_GetAllDefinitions", "ovr_Achievements_GetDefinitionsByName",
                 "ovr_Achievements_GetNextAchievementDefinitionArrayPage"},
                empty_model_handler("AchievementDefinitionArray"));
  session.register_handler(
      "ovr_Achievements_Unlock",
      {[](Provider&, const RequestArgs& args, std::stop_token) -> Result {
         return achievement_update_result(args, true);
       },
       "AchievementUpdate"});
  register_each(session, {"ovr_Achievements_AddCount", "ovr_Achievements_AddFields"},
                {[](Provider&, const RequestArgs& args, std::stop_token) -> Result {
                   return achievement_update_result(args, false);
                 },
                 "AchievementUpdate"});
  register_each(session, {"ovr_Leaderboard_Get", "ovr_Leaderboard_GetNextLeaderboardArrayPage"},
                empty_model_handler("LeaderboardArray"));
  register_each(session,
                {"ovr_Leaderboard_GetEntries", "ovr_Leaderboard_GetEntriesAfterRank",
                 "ovr_Leaderboard_GetEntriesByIds", "ovr_Leaderboard_GetNextEntries",
                 "ovr_Leaderboard_GetPreviousEntries"},
                empty_model_handler("LeaderboardEntryArray"));
  const HandlerSpec leaderboard_error = {
      [](Provider&, const RequestArgs& args, std::stop_token) -> Result {
        if (args.error) return {args.error};
        return {Error{ErrorCode::unauthenticated, 0, kOfflineLeaderboardErrorMessage,
                      kOfflineLeaderboardErrorCode}};
      },
      "LeaderboardUpdateStatus"};
  register_each(session,
                {"ovr_Leaderboard_WriteEntry",
                 "ovr_Leaderboard_WriteEntryWithSupplementaryMetric"},
                leaderboard_error);
}

}  // namespace venture::ovrplatform
