// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/hand_actions.h"

#include "quest_layer/pico_log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace venture::quest_layer::hands {
std::shared_ptr<Actions> Actions::prepare(XrInstance instance, PFN_xrGetInstanceProcAddr next) {
  auto actions = std::make_shared<Actions>();
  actions->instance_ = instance;
  actions->next_ = next;
  PFN_xrVoidFunction attach{}, sync{};
  if (XR_FAILED(next(instance, "xrAttachSessionActionSets", &attach)) || !attach ||
      XR_FAILED(next(instance, "xrSyncActions", &sync)) || !sync) return {};
  actions->attach_ = reinterpret_cast<PFN_xrAttachSessionActionSets>(attach);
  actions->sync_ = reinterpret_cast<PFN_xrSyncActions>(sync);
  return actions;
}

bool Actions::ensure_created() {
  std::call_once(create_once_, [&] {
    const auto get = [&]<typename F>(const char* name, F& out) {
      PFN_xrVoidFunction fn{};
      if (XR_FAILED(next_(instance_, name, &fn)) || !fn) return false;
      out = reinterpret_cast<F>(fn);
      return true;
    };
    PFN_xrStringToPath path{};
    PFN_xrCreateActionSet make_set{};
    PFN_xrDestroyActionSet destroy_set{};
    PFN_xrCreateAction make_action{};
    if (!get("xrStringToPath", path) || !get("xrCreateActionSet", make_set) ||
        !get("xrDestroyActionSet", destroy_set) || !get("xrCreateAction", make_action) ||
        !get("xrSuggestInteractionProfileBindings", suggest_) ||
        !get("xrCreateActionSpace", space_) || !get("xrLocateSpace", locate_) ||
        !get("xrGetActionStatePose", pose_) || !get("xrGetActionStateFloat", strength_) ||
        !get("xrGetActionStateBoolean", pressed_fn_)) return;
    get("xrGetCurrentInteractionProfile", get_profile_);

    if (XR_FAILED(path(instance_, "/interaction_profiles/ext/hand_interaction_ext", &profile_))) return;
    std::array<XrPath, 2> aim_paths{}, pinch_paths{};
    for (unsigned i = 0; i < users_.size(); ++i) {
      const std::string user = i == 0 ? "/user/hand/left" : "/user/hand/right";
      if (XR_FAILED(path(instance_, user.c_str(), &users_[i])) ||
          XR_FAILED(path(instance_, (user + "/input/aim/pose").c_str(), &aim_paths[i])) ||
          XR_FAILED(path(instance_, (user + "/input/pinch_ext/value").c_str(), &pinch_paths[i]))) return;
    }
    XrActionSetCreateInfo set{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(set.actionSetName, "venture_hand_interaction");
    std::strcpy(set.localizedActionSetName, "Venture hand interaction");
    if (XR_FAILED(make_set(instance_, &set, &set_))) return;
    const auto create = [&](XrActionType type, const char* name, XrAction& action) {
      XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
      std::strcpy(info.actionName, name);
      std::strcpy(info.localizedActionName, name);
      info.actionType = type;
      info.countSubactionPaths = static_cast<uint32_t>(users_.size());
      info.subactionPaths = users_.data();
      return XR_SUCCEEDED(make_action(set_, &info, &action));
    };
    if (!create(XR_ACTION_TYPE_POSE_INPUT, "venture_aim", aim_) ||
        !create(XR_ACTION_TYPE_FLOAT_INPUT, "venture_pinch", pinch_) ||
        !create(XR_ACTION_TYPE_BOOLEAN_INPUT, "venture_pinch_pressed", pinch_pressed_)) {
      destroy_set(set_);
      set_ = XR_NULL_HANDLE;
      return;
    }
    for (unsigned i = 0; i < 2; ++i) {
      bindings_[i] = {aim_, aim_paths[i]};
      bindings_[i + 2] = {pinch_, pinch_paths[i]};
      bindings_[i + 4] = {pinch_pressed_, pinch_paths[i]};
    }
    created_ = true;
  });
  return created_;
}

bool Actions::suggest(const XrInteractionProfileSuggestedBinding* info,
                      PFN_xrSuggestInteractionProfileBindings forward, XrResult& out_result) {
  if (!info || info->type != XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING ||
      (info->countSuggestedBindings && !info->suggestedBindings)) return false;
  if (!ensure_created() || info->interactionProfile != profile_) return false;
  std::vector<XrActionSuggestedBinding> combined;
  combined.reserve(info->countSuggestedBindings + bindings_.size());
  if (info->countSuggestedBindings && info->suggestedBindings)
    combined.assign(info->suggestedBindings, info->suggestedBindings + info->countSuggestedBindings);
  combined.insert(combined.end(), bindings_.begin(), bindings_.end());
  auto merged = *info;
  merged.countSuggestedBindings = static_cast<uint32_t>(combined.size());
  merged.suggestedBindings = combined.data();
  auto result = forward(instance_, &merged);
  if (XR_SUCCEEDED(result)) {
    std::lock_guard lock(mutex_);
    suggested_ = true;
    VENTURE_QUEST_RECORD_ONCE("shim: merged PICO hand interaction bindings");
    out_result = result;
    return true;
  }
  result = forward(instance_, info);
  if (XR_SUCCEEDED(result)) {
    std::lock_guard lock(mutex_);
    suggested_ = false;
    guest_suggested_ = true;
  }
  out_result = result;
  return true;
}

XrResult Actions::attach(XrSession session, const XrSessionActionSetsAttachInfo* info) {
  if (!info || !info->countActionSets || !info->actionSets) return attach_(session, info);
  // Let the game allocate its own sets first. Some applications never
  // attach actions, and some runtimes support only a few sets.
  if (!ensure_created()) return attach_(session, info);
  bool need_suggest = false;
  {
    std::lock_guard lock(mutex_);
    if (!suggested_ && guest_suggested_) return attach_(session, info);
    need_suggest = !suggested_;
  }
  if (need_suggest) {
    XrInteractionProfileSuggestedBinding profile{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    profile.interactionProfile = profile_;
    profile.countSuggestedBindings = static_cast<uint32_t>(bindings_.size());
    profile.suggestedBindings = bindings_.data();
    if (XR_FAILED(suggest_(instance_, &profile))) return attach_(session, info);
    std::lock_guard lock(mutex_);
    suggested_ = true;
  }
  std::vector<XrActionSet> sets(info->actionSets, info->actionSets + info->countActionSets);
  sets.push_back(set_);
  auto expanded = *info;
  expanded.actionSets = sets.data();
  expanded.countActionSets = static_cast<uint32_t>(sets.size());
  const auto result = attach_(session, &expanded);
  if (result == XR_ERROR_LIMIT_REACHED || result == XR_ERROR_FEATURE_UNSUPPORTED) return attach_(session, info);
  if (XR_FAILED(result)) return result;
  Session current;
  for (unsigned i = 0; i < users_.size(); ++i) {
    XrActionSpaceCreateInfo space{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    space.action = aim_;
    space.subactionPath = users_[i];
    space.poseInActionSpace.orientation.w = 1;
    XrSpace ray{};
    if (XR_SUCCEEDED(space_(session, &space, &ray))) current.rays[i] = ray;
  }
  std::lock_guard lock(mutex_);
  sessions_.emplace(session, current);
  return result;
}

XrResult Actions::sync(XrSession session, const XrActionsSyncInfo* info) {
  bool attached;
  {
    std::lock_guard lock(mutex_);
    attached = sessions_.contains(session);
  }
  if (!attached) return sync_(session, info);
  bool ready = false;
  XrResult result{};
  if (info && info->countActiveActionSets && info->activeActionSets) {
    std::vector<XrActiveActionSet> sets(info->activeActionSets, info->activeActionSets + info->countActiveActionSets);
    sets.push_back({set_, XR_NULL_PATH});
    auto expanded = *info;
    expanded.activeActionSets = sets.data();
    expanded.countActiveActionSets = static_cast<uint32_t>(sets.size());
    result = sync_(session, &expanded);
    ready = result == XR_SUCCESS;
    if (result == XR_ERROR_LIMIT_REACHED) result = sync_(session, info);
  } else {
    result = sync_(session, info);
  }
  std::array<XrPath, 2> profiles{};
  if (ready && get_profile_) {
    for (unsigned side = 0; side < users_.size(); ++side) {
      XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE, nullptr, XR_NULL_PATH};
      if (XR_SUCCEEDED(get_profile_(session, users_[side], &state)))
        profiles[side] = state.interactionProfile;
    }
  }
  std::lock_guard lock(mutex_);
  if (auto it = sessions_.find(session); it != sessions_.end()) {
    it->second.synced = ready;
    it->second.profiles = profiles;
  }
  return result;
}

bool Actions::attached(XrSession session) {
  std::lock_guard lock(mutex_);
  return sessions_.contains(session);
}

bool Actions::uses_hands(XrSession session, XrPath user) {
  std::lock_guard lock(mutex_);
  const auto it = sessions_.find(session);
  if (it == sessions_.end() || !it->second.synced) return false;
  for (unsigned side = 0; side < users_.size(); ++side) {
    if (user == users_[side]) return it->second.profiles[side] == profile_;
  }
  return false;
}

Actions::Sample Actions::sample(XrSession session, bool left, const XrHandJointsLocateInfoEXT& info) {
  const unsigned index = left ? 0 : 1;
  XrSpace ray{};
  {
    std::lock_guard lock(mutex_);
    auto it = sessions_.find(session);
    if (it == sessions_.end() || !it->second.synced || it->second.profiles[index] != profile_) return {};
    ray = it->second.rays[index];
  }
  Sample sample;
  XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, pinch_, users_[index]};
  XrActionStateFloat pinch{XR_TYPE_ACTION_STATE_FLOAT};
  if (XR_SUCCEEDED(strength_(session, &get, &pinch)) && pinch.isActive && std::isfinite(pinch.currentState))
    sample.pinch = std::clamp(pinch.currentState, 0.f, 1.f);
  get.action = pinch_pressed_;
  XrActionStateBoolean pressed{XR_TYPE_ACTION_STATE_BOOLEAN};
  if (XR_SUCCEEDED(pressed_fn_(session, &get, &pressed)) && pressed.isActive)
    sample.pinching = pressed.currentState == XR_TRUE;
  get.action = aim_;
  XrActionStatePose pose{XR_TYPE_ACTION_STATE_POSE};
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
  constexpr auto valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
  if (ray && XR_SUCCEEDED(pose_(session, &get, &pose)) && pose.isActive &&
      XR_SUCCEEDED(locate_(ray, info.baseSpace, info.time, &location)) && (location.locationFlags & valid) == valid)
    sample.ray = location.pose;
  if (sample.ray || sample.pinch || sample.pinching)
    VENTURE_QUEST_RECORD_ONCE("shim: using PICO hand interaction");
  return sample;
}

void Actions::forget(XrSession session) {
  // The runtime destroys action spaces with their session and action sets
  // with their instance. Drop the corresponding handles immediately.
  std::lock_guard lock(mutex_);
  sessions_.erase(session);
}
}  // namespace venture::quest_layer::hands
