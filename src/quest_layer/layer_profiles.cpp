// SPDX-License-Identifier: GPL-3.0-or-later
// Interaction profile translation, hand tracking, and haptics handlers.
// Split out of src/quest_layer/layer.cpp.
#include "quest_layer/layer_state.h"

namespace venture::quest_layer::detail {

XRAPI_ATTR XrResult XRAPI_CALL create_hand_tracker(XrSession session, const XrHandTrackerCreateInfoEXT* info,
                                                   XrHandTrackerEXT* tracker) {
  const auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return hands::create(instance->hand_tracking, session, info, tracker);
}

XRAPI_ATTR XrResult XRAPI_CALL attach_action_sets(XrSession session, const XrSessionActionSetsAttachInfo* info) {
  const auto* instance = find_session(session);
  if (!instance || !instance->hand_tracking.actions) return XR_ERROR_HANDLE_INVALID;
  return instance->hand_tracking.actions->attach(session, info);
}

XRAPI_ATTR XrResult XRAPI_CALL sync_actions(XrSession session, const XrActionsSyncInfo* info) {
  const auto* instance = find_session(session);
  if (!instance || !instance->hand_tracking.actions) return XR_ERROR_HANDLE_INVALID;
  return instance->hand_tracking.actions->sync(session, info);
}

// Report the profile for which the game supplied bindings when Venture
// translated them. Never turn an unavailable controller into an active one.
XRAPI_ATTR XrResult XRAPI_CALL current_profile(XrSession session, XrPath user, XrInteractionProfileState* out) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto get = resolve<PFN_xrGetCurrentInteractionProfile>(
      instance->next, instance->handle, "xrGetCurrentInteractionProfile");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(session, user, out);
  if (XR_SUCCEEDED(result) && out && out->interactionProfile != XR_NULL_PATH) {
    std::lock_guard lock(instance->profile_mutex);
    if (auto it = instance->translated_profiles.find(out->interactionProfile);
        it != instance->translated_profiles.end() && !instance->native_profiles.contains(it->first)) {
      out->interactionProfile = it->second;
      VENTURE_QUEST_RECORD_ONCE("shim: reported translated controller profile");
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL suggest_simple(XrInstance handle, const XrInteractionProfileSuggestedBinding* info) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!info) return XR_ERROR_VALIDATION_FAILURE;
  const auto path = resolve<PFN_xrStringToPath>(instance->next, handle, "xrStringToPath");
  const auto suggest = resolve<PFN_xrSuggestInteractionProfileBindings>(
      instance->next, handle, "xrSuggestInteractionProfileBindings");
  if (!path || !suggest) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (instance->hand_tracking.actions) {
    XrResult hand_result = XR_SUCCESS;
    if (instance->hand_tracking.actions->suggest(info, suggest, hand_result)) {
      if (XR_SUCCEEDED(hand_result)) {
        std::lock_guard lock(instance->profile_mutex);
        instance->native_profiles.insert(info->interactionProfile);
      }
      return hand_result;
    }
  }
  XrPath simple = XR_NULL_PATH;
  const auto result = path(handle, "/interaction_profiles/khr/simple_controller", &simple);
  if (XR_FAILED(result)) return result;
  if (info->interactionProfile == simple) {
    const auto direct = suggest(handle, info);
    if (XR_SUCCEEDED(direct)) {
      instance->simple_bindings = true;
      std::lock_guard lock(instance->profile_mutex);
      instance->native_profiles.insert(simple);
    }
    return direct;
  }
  // Quest games normally suggest Touch paths only. Offer the runtime
  // bindings for each supported controller, keeping its native suggestions.
  // The runtime chooses the actual device, including after a hot swap.
  const auto to_text = resolve<PFN_xrPathToString>(instance->next, handle, "xrPathToString");
  auto describe = [&](XrPath id) -> std::string {
    char buf[XR_MAX_PATH_LENGTH];
    uint32_t size = 0;
    if (to_text && XR_SUCCEEDED(to_text(handle, id, sizeof(buf), &size, buf)) && size && size <= sizeof(buf))
      return std::string(buf, size - 1);
    return {};
  };
  const auto source = describe(info->interactionProfile);
  // Prefer a selected Touch variant only if the game actually supplied its
  // bindings. Never replace bindings it supplied for a native host profile.
  bool translated = false;
  auto preferred = [&](XrPath target) {
    const auto it = instance->translated_profiles.find(target);
    return it != instance->translated_profiles.end() && !instance->preferred_profile.empty() &&
           describe(it->second) == instance->preferred_profile && source != instance->preferred_profile;
  };
#if !defined(VENTURE_TEST_XR_FALLBACKS) || defined(VENTURE_TEST_FIXED_POSE)
  auto translate = [&](const controls::Profile& profile, bool same) -> XrResult {
    if (!info->suggestedBindings || !info->countSuggestedBindings) return XR_ERROR_PATH_UNSUPPORTED;
    const auto it = instance->mappings.find(profile.path);
    const auto choice = controls::resolve(profile, it == instance->mappings.end() ? nullptr : &it->second);
    XrPath target{};
    if (XR_FAILED(path(handle, std::string(profile.path).c_str(), &target))) return XR_ERROR_PATH_UNSUPPORTED;
    if (!same) {
      std::lock_guard lock(instance->profile_mutex);
      if (instance->native_profiles.contains(target) || preferred(target)) return XR_SUCCESS;
    }
    std::vector<XrActionSuggestedBinding> bindings;
    for (uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
      const auto& original = info->suggestedBindings[i];
      auto component = describe(original.binding);
      auto mapped = controls::host_bindings(component, profile, choice, false);
      if (same && mapped.empty() &&
          controls::host_bindings(component, profile, controls::resolve(profile, nullptr), false).empty())
        bindings.push_back(original);
      for (const auto& name : mapped) {
        XrPath id{};
        if (XR_SUCCEEDED(path(handle, name.c_str(), &id))) bindings.push_back({original.action, id});
      }
    }
    if (bindings.empty()) return XR_ERROR_PATH_UNSUPPORTED;
    XrInteractionProfileSuggestedBinding alternate{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, target,
                                                   static_cast<uint32_t>(bindings.size()), bindings.data()};
    const auto accepted = suggest(handle, &alternate);
    if (XR_SUCCEEDED(accepted)) {
      std::lock_guard lock(instance->profile_mutex);
      if (same) instance->native_profiles.insert(target);
      else instance->translated_profiles[target] = info->interactionProfile;
    }
    if (XR_SUCCEEDED(accepted))
      records::write("shim: mapped " + std::to_string(bindings.size()) + " bindings to " + std::string(profile.path));
    return accepted;
  };
  const bool emulated_variant =
      (source == controls::kTouchPlusProfilePath && instance->emulates("XR_META_touch_controller_plus")) ||
      (source == controls::kTouchProProfilePath && instance->emulates("XR_FB_touch_controller_pro"));
  if (controls::is_touch(source) && !info->next) {
    for (const auto* profile : instance->host_profiles)
      if (XR_SUCCEEDED(translate(*profile, false))) translated = true;
    // A runtime can still accept the base Touch layout when it doesn't
    // support the guest variant. Unmapped variant-only sensors stay unbound.
    if (emulated_variant)
      if (const auto* basic = controls::find_profile(controls::kTouchProfilePath); basic && XR_SUCCEEDED(translate(*basic, false)))
        translated = true;
  }
  if (!emulated_variant && !info->next && instance->mappings.contains(source))
    if (const auto* profile = controls::find_profile(source); profile && XR_SUCCEEDED(translate(*profile, true)))
      return XR_SUCCESS;
  const auto direct = emulated_variant && !info->next ? XR_ERROR_PATH_UNSUPPORTED : suggest(handle, info);
  if (XR_SUCCEEDED(direct)) {
    std::lock_guard lock(instance->profile_mutex);
    instance->native_profiles.insert(info->interactionProfile);
  }
  if (direct != XR_ERROR_PATH_UNSUPPORTED || info->next) return direct;
#endif
  // Some games terminate on the first unsupported controller. Keep the
  // game's own simple bindings when present, otherwise translate common
  // poses, haptics and buttons without inventing axes or touch sensors.
  if (!info->suggestedBindings || !info->countSuggestedBindings) return XR_ERROR_VALIDATION_FAILURE;
  const auto text = resolve<PFN_xrPathToString>(instance->next, handle, "xrPathToString");
  if (!text) return XR_ERROR_FUNCTION_UNSUPPORTED;
  std::vector<XrActionSuggestedBinding> mapped;
  for (uint32_t i = 0; i < info->countSuggestedBindings; ++i) {
    auto binding = info->suggestedBindings[i];
    char buffer[XR_MAX_PATH_LENGTH];
    uint32_t size = 0;
    if (XR_FAILED(text(handle, binding.binding, sizeof buffer, &size, buffer))) return XR_ERROR_PATH_INVALID;
    const std::string_view source(buffer);
    for (std::string_view hand : {"/user/hand/left", "/user/hand/right"}) {
      if (!source.starts_with(hand)) continue;
      auto component = source.substr(hand.size());
      if (component == "/input/trigger/value" || component == "/input/trigger/click")
        component = "/input/select/click";
      else if (component != "/input/aim/pose" && component != "/input/grip/pose" && component != "/output/haptic" &&
               component != "/input/menu/click" && component != "/input/select/click") continue;
      const auto target = std::string(hand) + std::string(component);
      if (XR_SUCCEEDED(path(handle, target.c_str(), &binding.binding))) mapped.push_back(binding);
    }
  }
  if (mapped.empty()) return translated ? XR_SUCCESS : XR_ERROR_PATH_UNSUPPORTED;
  if (instance->simple_bindings) {
    std::lock_guard lock(instance->profile_mutex);
    if (instance->native_profiles.contains(simple) || source != instance->preferred_profile || preferred(simple))
      return XR_SUCCESS;
  }
  XrInteractionProfileSuggestedBinding fallback{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, simple,
                                                static_cast<uint32_t>(mapped.size()), mapped.data()};
  const auto accepted = suggest(handle, &fallback);
  if (XR_SUCCEEDED(accepted)) {
    instance->simple_bindings = true;
    {
      std::lock_guard lock(instance->profile_mutex);
      instance->translated_profiles[simple] = info->interactionProfile;
    }
    records::write("shim: mapped " + std::to_string(mapped.size()) + " bindings to the simple controller");
  }
  // Recognizing one profile doesn't guarantee that it will become
  // active, so offer the basic controller as well. An unavailable fallback
  // must not invalidate a successful translation to the real controller.
  return translated && accepted == XR_ERROR_PATH_UNSUPPORTED ? XR_SUCCESS : accepted;
}

XRAPI_ATTR XrResult XRAPI_CALL sample_rate(XrSession session, const XrHapticActionInfo* info,
                                          XrDevicePcmSampleRateStateFB* rate) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_FB_haptic_pcm")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_HAPTIC_ACTION_INFO || !rate || rate->type != XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB)
    return XR_ERROR_VALIDATION_FAILURE;
  if (!info->action) return XR_ERROR_HANDLE_INVALID;
  // Some engines cache this at startup, before the first session focus event.
  rate->sampleRate = 250.0f;  // Same fallback rate as the PC bridge.
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL apply_haptics(XrSession session, const XrHapticActionInfo* action,
                                            const XrHapticBaseHeader* payload) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return instance->haptics.apply(session, action, payload);
}

XRAPI_ATTR XrResult XRAPI_CALL stop_haptics(XrSession session, const XrHapticActionInfo* action) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  return instance->haptics.stop(session, action);
}
}  // namespace venture::quest_layer::detail
