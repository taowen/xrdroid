// SPDX-License-Identifier: GPL-3.0-or-later
// Direct Quest Touch / Touch Plus / Touch Pro -> PICO 4 controller translation,
// hand tracking, and haptic fallbacks for PICO Space Pro.
#include "quest_layer/pico_layer.h"

#include <array>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace venture::quest_layer {
namespace {

struct ControllerSpace {
  XrSession session;
  XrAction action;
  XrPath user;
};

struct CachedProfile {
  std::uint64_t generation = 0;
  bool uses_hands = false;
};
struct SessionUserKey {
  XrSession session;
  XrPath user;
  bool operator==(const SessionUserKey&) const = default;
};
struct SessionUserHash {
  std::size_t operator()(const SessionUserKey& k) const noexcept {
    return std::hash<XrSession>{}(k.session) ^ (std::hash<XrPath>{}(k.user) * 0x9e3779b97f4a7c15ULL);
  }
};

std::mutex controller_mutex;
std::unordered_map<XrAction, XrActionSet> pose_actions;
std::unordered_map<XrAction, XrActionSet> controller_actions;
std::unordered_map<XrSpace, ControllerSpace> controller_spaces;
std::unordered_map<SessionUserKey, CachedProfile, SessionUserHash> profile_cache;

constexpr std::string_view kTouch = "/interaction_profiles/oculus/touch_controller";
constexpr std::string_view kTouchPlus = "/interaction_profiles/meta/touch_controller_plus";
constexpr std::string_view kTouchPro = "/interaction_profiles/facebook/touch_controller_pro";
constexpr const char* kPico4 = "/interaction_profiles/bytedance/pico4_controller";

constexpr std::array<std::string_view, 15> kBothHandComponents{{
    "/input/thumbstick",
    "/input/thumbstick/x",
    "/input/thumbstick/y",
    "/input/thumbstick/click",
    "/input/thumbstick/touch",
    "/input/trigger",
    "/input/trigger/value",
    "/input/trigger/click",
    "/input/trigger/touch",
    "/input/squeeze",
    "/input/squeeze/value",
    "/input/squeeze/click",
    "/input/grip/pose",
    "/input/aim/pose",
    "/output/haptic",
}};

constexpr std::array<std::string_view, 5> kLeftOnlyComponents{{
    "/input/x/click",
    "/input/x/touch",
    "/input/y/click",
    "/input/y/touch",
    "/input/menu/click",
}};

constexpr std::array<std::string_view, 4> kRightOnlyComponents{{
    "/input/a/click",
    "/input/a/touch",
    "/input/b/click",
    "/input/b/touch",
}};

bool pico_uses_hands(const Instance& instance, XrSession session, XrPath user) {
  if (!instance.get_current_profile || instance.hand_interaction_profile == XR_NULL_PATH) return false;
  const auto gen = instance.profile_generation.load(std::memory_order_acquire);
  const SessionUserKey key{session, user};
  {
    std::lock_guard lock(controller_mutex);
    if (const auto it = profile_cache.find(key); it != profile_cache.end() && it->second.generation == gen)
      return it->second.uses_hands;
  }
  XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE, nullptr, XR_NULL_PATH};
  if (XR_FAILED(instance.get_current_profile(session, user, &state)) || state.interactionProfile == XR_NULL_PATH)
    return false;
  const bool hands = state.interactionProfile == instance.hand_interaction_profile;
  std::lock_guard lock(controller_mutex);
  profile_cache[key] = {gen, hands};
  return hands;
}

bool is_touch_profile(std::string_view path) {
  return path == kTouch || path == kTouchPlus || path == kTouchPro;
}

bool supported_pico4_component(std::string_view path, bool allow_palm_pose) {
  constexpr std::string_view kLeft = "/user/hand/left";
  constexpr std::string_view kRight = "/user/hand/right";
  bool left = false;
  std::string_view comp;
  if (path.starts_with(kLeft)) {
    left = true;
    comp = path.substr(kLeft.size());
  } else if (path.starts_with(kRight)) {
    left = false;
    comp = path.substr(kRight.size());
  } else {
    return false;
  }
  if (allow_palm_pose && comp == "/input/palm_ext/pose") return true;
  if (std::ranges::find(kBothHandComponents, comp) != kBothHandComponents.end()) return true;
  if (left) return std::ranges::find(kLeftOnlyComponents, comp) != kLeftOnlyComponents.end();
  return std::ranges::find(kRightOnlyComponents, comp) != kRightOnlyComponents.end();
}

std::string path_to_string(PFN_xrPathToString fn, XrInstance inst, XrPath path) {
  if (!fn || path == XR_NULL_PATH) return {};
  char buf[XR_MAX_PATH_LENGTH];
  std::uint32_t size = 0;
  if (XR_SUCCEEDED(fn(inst, path, sizeof(buf), &size, buf)) && size && size <= sizeof(buf))
    return std::string(buf, size - 1);
  return {};
}

XrResult translate_bindings(Instance& instance, XrInstance handle,
                            PFN_xrPathToString to_text, PFN_xrStringToPath to_path,
                            PFN_xrSuggestInteractionProfileBindings suggest,
                            const XrInteractionProfileSuggestedBinding& info,
                            const char* target_profile_name) {
  if (!info.suggestedBindings || !info.countSuggestedBindings) return XR_ERROR_PATH_UNSUPPORTED;
  XrPath target = XR_NULL_PATH;
  if (XR_FAILED(to_path(handle, target_profile_name, &target))) return XR_ERROR_PATH_UNSUPPORTED;
  std::vector<XrActionSuggestedBinding> filtered;
  filtered.reserve(info.countSuggestedBindings);
  std::string dropped;
  for (std::uint32_t i = 0; i < info.countSuggestedBindings; ++i) {
    const auto& b = info.suggestedBindings[i];
    const auto text = path_to_string(to_text, handle, b.binding);
    if (supported_pico4_component(text, instance.has_palm_pose)) {
      filtered.push_back(b);
    } else if (!text.empty()) {
      if (!dropped.empty()) dropped += ", ";
      dropped += text;
    }
  }
  if (filtered.empty()) return XR_ERROR_PATH_UNSUPPORTED;
  {
    std::lock_guard lock(instance.profile_mutex);
    if (instance.native_profiles.contains(target)) return XR_SUCCESS;
    if (const auto it = instance.translated_binding_counts.find(target);
        it != instance.translated_binding_counts.end() && it->second >= filtered.size())
      return XR_SUCCESS;
  }
  XrInteractionProfileSuggestedBinding mapped{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, target,
                                                static_cast<std::uint32_t>(filtered.size()), filtered.data()};
  const auto res = suggest(handle, &mapped);
  if (XR_SUCCEEDED(res)) {
    std::lock_guard lock(instance.profile_mutex);
    instance.translated_profiles[target] = info.interactionProfile;
    instance.translated_binding_counts[target] = filtered.size();
    pico_log::write("shim: mapped " + std::to_string(filtered.size()) + " bindings to " + target_profile_name);
    if (!dropped.empty())
      pico_log::write("shim: dropped for " + std::string(target_profile_name) + ": " + dropped);
  } else {
    pico_log::write("shim: failed to map " + std::to_string(filtered.size()) + " bindings to " +
                    target_profile_name + " -> " + pico_log::result_name(res));
  }
  return res;
}

}  // namespace

void input_forget_session(XrSession session) {
  std::lock_guard lock(controller_mutex);
  std::erase_if(controller_spaces, [&](const auto& entry) { return entry.second.session == session; });
  std::erase_if(profile_cache, [&](const auto& entry) { return entry.first.session == session; });
}

void input_forget_instance() {
  std::lock_guard lock(controller_mutex);
  pose_actions.clear();
  controller_actions.clear();
  controller_spaces.clear();
  profile_cache.clear();
}

void input_forget_space(XrSpace space) {
  std::lock_guard lock(controller_mutex);
  controller_spaces.erase(space);
}

XRAPI_ATTR XrResult XRAPI_CALL create_action(XrActionSet set, const XrActionCreateInfo* info, XrAction* action) {
  const auto instance = current_instance();
  if (!instance || !instance->create_action) return XR_ERROR_HANDLE_INVALID;
  const auto res = instance->create_action(set, info, action);
  if (XR_SUCCEEDED(res) && info && action &&
      info->actionType == XR_ACTION_TYPE_POSE_INPUT) {
    std::lock_guard lock(controller_mutex);
    pose_actions[*action] = set;
    if (std::strcmp(info->actionName, "get_hand_pose") == 0 ||
        std::strcmp(info->actionName, "get_hand_pose_detached") == 0 ||
        std::strcmp(info->actionName, "grip") == 0) {
      controller_actions[*action] = set;
    }
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_action(XrAction action) {
  const auto instance = current_instance();
  if (!instance || !instance->destroy_action) return XR_ERROR_HANDLE_INVALID;
  const auto res = instance->destroy_action(action);
  if (XR_SUCCEEDED(res)) {
    std::lock_guard lock(controller_mutex);
    pose_actions.erase(action);
    controller_actions.erase(action);
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_action_set(XrActionSet set) {
  const auto instance = current_instance();
  if (!instance || !instance->destroy_action_set) return XR_ERROR_HANDLE_INVALID;
  const auto res = instance->destroy_action_set(set);
  if (XR_SUCCEEDED(res)) {
    std::lock_guard lock(controller_mutex);
    std::erase_if(pose_actions, [&](const auto& entry) { return entry.second == set; });
    std::erase_if(controller_actions, [&](const auto& entry) { return entry.second == set; });
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL create_action_space(XrSession session, const XrActionSpaceCreateInfo* info,
                                                   XrSpace* space) {
  auto instance = find_session(session);
  if (!instance || !instance->create_action_space) return XR_ERROR_HANDLE_INVALID;
  const auto res = instance->create_action_space(session, info, space);
  if (XR_SUCCEEDED(res) && info && space && info->subactionPath != XR_NULL_PATH) {
    std::lock_guard lock(controller_mutex);
    if (pose_actions.contains(info->action))
      controller_spaces[*space] = {session, info->action, info->subactionPath};
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL get_action_state_pose(XrSession session, const XrActionStateGetInfo* info,
                                                     XrActionStatePose* state) {
  auto instance = find_session(session);
  if (!instance || !instance->get_action_state_pose) return XR_ERROR_HANDLE_INVALID;
  const auto res = instance->get_action_state_pose(session, info, state);
  if (XR_SUCCEEDED(res) && state && state->isActive && info && info->subactionPath != XR_NULL_PATH) {
    bool is_controller_pose = false;
    {
      std::lock_guard lock(controller_mutex);
      is_controller_pose = controller_actions.contains(info->action);
    }
    if (is_controller_pose && pico_uses_hands(*instance, session, info->subactionPath)) {
      state->isActive = XR_FALSE;
      PICO_LOG_ONCE("shim: masked Meta controller pose action in PICO hand profile");
    }
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL locate_space(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
  ControllerSpace grip{};
  bool is_controller_grip = false;
  {
    std::lock_guard lock(controller_mutex);
    if (const auto it = controller_spaces.find(space);
        it != controller_spaces.end() && controller_actions.contains(it->second.action)) {
      grip = it->second;
      is_controller_grip = true;
    }
  }
  const auto instance = is_controller_grip ? find_session(grip.session) : current_instance();
  if (!instance || !instance->locate_space) return XR_ERROR_HANDLE_INVALID;
  auto res = instance->locate_space(space, base, time, location);
  if (res == XR_ERROR_VALIDATION_FAILURE && location && location->type == XR_TYPE_SPACE_LOCATION) {
    auto* velocity = static_cast<XrSpaceVelocity*>(location->next);
    if (velocity && velocity->type == XR_TYPE_SPACE_VELOCITY && !velocity->next) {
      XrSpaceLocation pose{XR_TYPE_SPACE_LOCATION};
      const auto retry = instance->locate_space(space, base, time, &pose);
      if (XR_SUCCEEDED(retry)) {
        location->locationFlags = pose.locationFlags;
        location->pose = pose.pose;
        velocity->velocityFlags = 0;
        res = retry;
        PICO_LOG_ONCE("shim: located space without velocity after validation failure");
      }
    }
  }
  if (XR_FAILED(res) || !location || !location->locationFlags || !is_controller_grip) return res;
  if (pico_uses_hands(*instance, grip.session, grip.user)) {
    location->locationFlags = 0;
    for (auto* next = static_cast<XrBaseOutStructure*>(location->next); next; next = next->next) {
      if (next->type == XR_TYPE_SPACE_VELOCITY)
        reinterpret_cast<XrSpaceVelocity*>(next)->velocityFlags = 0;
    }
    PICO_LOG_ONCE("shim: masked Meta controller grip in PICO hand profile");
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL suggest_bindings(XrInstance handle,
                                                const XrInteractionProfileSuggestedBinding* info) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!info) return XR_ERROR_VALIDATION_FAILURE;
  PFN_xrStringToPath to_path = nullptr;
  PFN_xrPathToString to_text = nullptr;
  PFN_xrSuggestInteractionProfileBindings suggest = nullptr;
  if (!resolve(instance->next, handle, "xrStringToPath", to_path) ||
      !resolve(instance->next, handle, "xrPathToString", to_text) ||
      !resolve(instance->next, handle, "xrSuggestInteractionProfileBindings", suggest))
    return XR_ERROR_FUNCTION_UNSUPPORTED;

  const auto source = path_to_string(to_text, handle, info->interactionProfile);
  pico_log::write("shim: app suggested " + std::to_string(info->countSuggestedBindings) + " bindings for " + source);
  if (source == "/interaction_profiles/ext/eye_gaze_interaction" &&
      instance->emulates("XR_EXT_eye_gaze_interaction"))
    return XR_SUCCESS;
  const bool emulated_variant =
      (source == kTouchPlus && instance->emulates("XR_META_touch_controller_plus")) ||
      (source == kTouchPro && instance->emulates("XR_FB_touch_controller_pro"));

  if (is_touch_profile(source) && !info->next) {
    if (info->suggestedBindings) {
      std::lock_guard lock(controller_mutex);
      for (std::uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
        const auto& b = info->suggestedBindings[i];
        const auto text = path_to_string(to_text, handle, b.binding);
        if (text.ends_with("/input/grip/pose")) {
          if (const auto it = pose_actions.find(b.action); it != pose_actions.end()) {
            controller_actions[b.action] = it->second;
          } else {
            controller_actions.emplace(b.action, XR_NULL_HANDLE);
          }
        }
      }
    }
    bool translated = false;
    if (instance->has_pico_controller &&
        XR_SUCCEEDED(translate_bindings(*instance, handle, to_text, to_path, suggest, *info, kPico4)))
      translated = true;
    if (emulated_variant &&
        XR_SUCCEEDED(translate_bindings(*instance, handle, to_text, to_path, suggest, *info,
                                        "/interaction_profiles/oculus/touch_controller")))
      translated = true;
    if (emulated_variant) return translated ? XR_SUCCESS : XR_ERROR_PATH_UNSUPPORTED;
  }

  const auto direct = suggest(handle, info);
  if (XR_SUCCEEDED(direct)) {
    std::lock_guard lock(instance->profile_mutex);
    instance->native_profiles.insert(info->interactionProfile);
  }
  return direct;
}

XRAPI_ATTR XrResult XRAPI_CALL current_profile(XrSession session, XrPath user, XrInteractionProfileState* out) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetCurrentInteractionProfile>(
      instance->next, instance->handle, "xrGetCurrentInteractionProfile");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto res = get(session, user, out);
  if (XR_SUCCEEDED(res) && out && out->interactionProfile != XR_NULL_PATH) {
    std::lock_guard lock(instance->profile_mutex);
    if (const auto it = instance->translated_profiles.find(out->interactionProfile);
        it != instance->translated_profiles.end() && !instance->native_profiles.contains(it->first)) {
      out->interactionProfile = it->second;
      PICO_LOG_ONCE("shim: reported translated controller profile");
    }
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL create_hand_tracker(XrSession session, const XrHandTrackerCreateInfoEXT* info,
                                                   XrHandTrackerEXT* tracker) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return hands::create(instance->hand_tracking, session, info, tracker);
}

XRAPI_ATTR XrResult XRAPI_CALL sample_rate(XrSession session, const XrHapticActionInfo* info,
                                           XrDevicePcmSampleRateStateFB* rate) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_FB_haptic_pcm")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_HAPTIC_ACTION_INFO || !rate ||
      rate->type != XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  if (!info->action) return XR_ERROR_HANDLE_INVALID;
  rate->sampleRate = 250.0f;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL apply_haptics(XrSession session, const XrHapticActionInfo* action,
                                             const XrHapticBaseHeader* payload) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return instance->haptics.apply(session, action, payload);
}

XRAPI_ATTR XrResult XRAPI_CALL stop_haptics(XrSession session, const XrHapticActionInfo* action) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return instance->haptics.stop(session, action);
}

}  // namespace venture::quest_layer
