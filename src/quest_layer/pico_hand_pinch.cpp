// Adapted from XRDroid pico_hand_pinch.cpp (taowen/arctrl).
#include "pico_hand_pinch.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>
#include <android/log.h>

namespace venture::quest_layer {
namespace {

template<typename Function>
Function resolve(XrInstance instance, PFN_xrGetInstanceProcAddr dispatch, const char* name) {
    PFN_xrVoidFunction function = nullptr;
    if (XR_FAILED(dispatch(instance, name, &function))) return nullptr;
    return reinterpret_cast<Function>(function);
}

}

void PicoHandPinch::addInstance(XrInstance instance, PFN_xrGetInstanceProcAddr dispatch) {
    auto path = resolve<PFN_xrStringToPath>(instance, dispatch, "xrStringToPath");
    auto createSet = resolve<PFN_xrCreateActionSet>(instance, dispatch, "xrCreateActionSet");
    auto destroySet = resolve<PFN_xrDestroyActionSet>(instance, dispatch, "xrDestroyActionSet");
    auto createAction = resolve<PFN_xrCreateAction>(instance, dispatch, "xrCreateAction");
    Instance added{};
    added.suggest = resolve<PFN_xrSuggestInteractionProfileBindings>(instance, dispatch, "xrSuggestInteractionProfileBindings");
    added.createSpace = resolve<PFN_xrCreateActionSpace>(instance, dispatch, "xrCreateActionSpace");
    added.getFloat = resolve<PFN_xrGetActionStateFloat>(instance, dispatch, "xrGetActionStateFloat");
    added.getBoolean = resolve<PFN_xrGetActionStateBoolean>(instance, dispatch, "xrGetActionStateBoolean");
    added.getPose = resolve<PFN_xrGetActionStatePose>(instance, dispatch, "xrGetActionStatePose");
    added.locate = resolve<PFN_xrLocateSpace>(instance, dispatch, "xrLocateSpace");
    added.getProfile = resolve<PFN_xrGetCurrentInteractionProfile>(instance, dispatch, "xrGetCurrentInteractionProfile");
    if (!path || !createSet || !destroySet || !createAction || !added.suggest || !added.createSpace ||
        !added.getFloat || !added.getBoolean || !added.getPose || !added.locate) return;

    if (XR_FAILED(path(instance, "/interaction_profiles/ext/hand_interaction_ext", &added.profile)) ||
        XR_FAILED(path(instance, "/user/hand/left", &added.hands[0])) ||
        XR_FAILED(path(instance, "/user/hand/right", &added.hands[1]))) return;
    constexpr const char* inputs[]{
        "/user/hand/left/input/pinch_ext/value", "/user/hand/right/input/pinch_ext/value",
        "/user/hand/left/input/aim/pose", "/user/hand/right/input/aim/pose",
    };
    for (size_t i = 0; i < 4; ++i) {
        if (XR_FAILED(path(instance, inputs[i], &added.bindings[i].binding))) return;
    }
    const XrActionSetCreateInfo setInfo{
        XR_TYPE_ACTION_SET_CREATE_INFO, nullptr, "venture_native_hand", "Venture native hand pinch", 0,
    };
    if (XR_FAILED(createSet(instance, &setInfo, &added.set))) return;
    const XrActionCreateInfo strength{
        XR_TYPE_ACTION_CREATE_INFO, nullptr, "pinch_strength", XR_ACTION_TYPE_FLOAT_INPUT,
        2, added.hands, "Native pinch strength",
    };
    const XrActionCreateInfo pressed{
        XR_TYPE_ACTION_CREATE_INFO, nullptr, "pinch_pressed", XR_ACTION_TYPE_BOOLEAN_INPUT,
        2, added.hands, "Native pinch pressed",
    };
    const XrActionCreateInfo aim{
        XR_TYPE_ACTION_CREATE_INFO, nullptr, "hand_aim", XR_ACTION_TYPE_POSE_INPUT,
        2, added.hands, "Native hand aim",
    };
    if (XR_FAILED(createAction(added.set, &strength, &added.pinch)) ||
        XR_FAILED(createAction(added.set, &pressed, &added.pinchPressed)) ||
        XR_FAILED(createAction(added.set, &aim, &added.aim))) {
        destroySet(added.set);
        return;
    }
    for (size_t side = 0; side < 2; ++side) {
        added.bindings[side].action = added.pinch;
        added.bindings[side + 2].action = added.aim;
        added.bindings[side + 4] = {added.pinchPressed, added.bindings[side].binding};
    }
    std::lock_guard lock(mutex_);
    instances_.emplace(instance, added);
}

void PicoHandPinch::removeInstance(XrInstance instance) {
    std::lock_guard lock(mutex_);
    instances_.erase(instance);
    for (auto found = sessions_.begin(); found != sessions_.end();) {
        if (found->second.instance == instance) found = sessions_.erase(found);
        else ++found;
    }
}

void PicoHandPinch::addSession(XrSession session, XrInstance instance) {
    std::lock_guard lock(mutex_);
    if (instances_.count(instance)) sessions_.emplace(session, Session{instance});
}

void PicoHandPinch::removeSession(XrSession session) {
    std::lock_guard lock(mutex_);
    sessions_.erase(session);
}

XrResult PicoHandPinch::suggest(XrInstance instance, const XrInteractionProfileSuggestedBinding* info,
                               PFN_xrSuggestInteractionProfileBindings forward) {
    if (!info || info->type != XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING ||
        (info->countSuggestedBindings && !info->suggestedBindings)) return forward(instance, info);
    std::lock_guard lock(mutex_);
    auto found = instances_.find(instance);
    if (found == instances_.end() || info->interactionProfile != found->second.profile) return forward(instance, info);
    auto& state = found->second;
    std::vector<XrActionSuggestedBinding> bindings;
    if (info->countSuggestedBindings && info->suggestedBindings)
        bindings.assign(info->suggestedBindings, info->suggestedBindings + info->countSuggestedBindings);
    bindings.insert(bindings.end(), std::begin(state.bindings), std::end(state.bindings));
    auto combined = *info;
    combined.countSuggestedBindings = bindings.size();
    combined.suggestedBindings = bindings.data();
    auto result = forward(instance, &combined);
    if (XR_SUCCEEDED(result)) {
        state.suggested = true;
        return result;
    }
    result = forward(instance, info);
    if (XR_SUCCEEDED(result)) {
        state.suggested = false;
        state.guestSuggested = true;
    }
    return result;
}

XrResult PicoHandPinch::attach(XrSession session, const XrSessionActionSetsAttachInfo* info,
                              PFN_xrAttachSessionActionSets forward) {
    if (!info || info->type != XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO ||
        !info->countActionSets || !info->actionSets) return forward(session, info);
    std::lock_guard lock(mutex_);
    auto found = sessions_.find(session);
    if (found == sessions_.end()) return forward(session, info);
    auto& sessionState = found->second;
    auto& state = instances_.at(sessionState.instance);
    if (sessionState.attached || (!state.suggested && state.guestSuggested)) return forward(session, info);
    // Install the native actions even when the guest only uses the FB aim extension.
    if (!state.suggested) {
        const XrInteractionProfileSuggestedBinding suggestion{
            XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, state.profile,
            static_cast<uint32_t>(std::size(state.bindings)), state.bindings,
        };
        if (XR_FAILED(state.suggest(sessionState.instance, &suggestion))) return forward(session, info);
        state.suggested = true;
    }
    std::vector<XrActionSet> sets(info->actionSets, info->actionSets + info->countActionSets);
    sets.push_back(state.set);
    auto combined = *info;
    combined.actionSets = sets.data();
    combined.countActionSets = sets.size();
    auto result = forward(session, &combined);
    if (XR_FAILED(result)) return forward(session, info);
    sessionState.attached = true;
    for (size_t i = 0; i < 2; ++i) {
        const XrActionSpaceCreateInfo space{
            XR_TYPE_ACTION_SPACE_CREATE_INFO, nullptr, state.aim, state.hands[i], {{0, 0, 0, 1}, {0, 0, 0}},
        };
        if (XR_FAILED(state.createSpace(session, &space, &sessionState.aims[i]))) {
            sessionState.aims[i] = XR_NULL_HANDLE;
        }
    }
    __android_log_print(ANDROID_LOG_INFO, "VentureInput", "Attached native PICO pinch actions");
    return result;
}

XrResult PicoHandPinch::sync(XrSession session, const XrActionsSyncInfo* info, PFN_xrSyncActions forward) {
    if (!info || info->type != XR_TYPE_ACTIONS_SYNC_INFO ||
        (info->countActiveActionSets && !info->activeActionSets)) return forward(session, info);
    std::lock_guard lock(mutex_);
    auto found = sessions_.find(session);
    if (found == sessions_.end() || !found->second.attached) return forward(session, info);
    std::vector<XrActiveActionSet> sets;
    if (info->countActiveActionSets && info->activeActionSets)
        sets.assign(info->activeActionSets, info->activeActionSets + info->countActiveActionSets);
    sets.push_back({instances_.at(found->second.instance).set, XR_NULL_PATH});
    auto combined = *info;
    combined.activeActionSets = sets.data();
    combined.countActiveActionSets = sets.size();
    auto result = forward(session, &combined);
    if (XR_FAILED(result)) result = forward(session, info);
    // PICO can keep reporting hand joints and an aim pose while Touch is
    // active. Use one profile snapshot for grip and pinch for this sync.
    auto& snapshot = found->second;
    const auto& state = instances_.at(snapshot.instance);
    for (size_t side = 0; side < 2; ++side) {
        XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE, nullptr, XR_NULL_PATH};
        if (result != XR_SUCCESS || !state.getProfile ||
            XR_FAILED(state.getProfile(session, state.hands[side], &profile))) {
            profile.interactionProfile = XR_NULL_PATH;
        }
#ifdef VENTURE_ANDROID_INPUT_DEBUG
        if (snapshot.profiles[side] != profile.interactionProfile) {
            __android_log_print(ANDROID_LOG_INFO, "VentureInput", "%s input profile: %s",
                side ? "Right" : "Left", profile.interactionProfile == state.profile ? "hand" :
                profile.interactionProfile == XR_NULL_PATH ? "inactive" : "controller");
        }
#endif
        snapshot.profiles[side] = profile.interactionProfile;
    }
    return result;
}

bool PicoHandPinch::usesHands(XrSession session, XrPath user) {
    std::lock_guard lock(mutex_);
    const auto found = sessions_.find(session);
    if (found == sessions_.end()) return false;
    const auto& state = instances_.at(found->second.instance);
    for (size_t side = 0; side < 2; ++side) {
        if (user == state.hands[side]) return found->second.profiles[side] == state.profile;
    }
    return false;
}

bool PicoHandPinch::read(XrSession session, XrHandEXT hand, const XrHandJointsLocateInfoEXT& info,
                        HandPinch& value) {
    std::lock_guard lock(mutex_);
    auto found = sessions_.find(session);
    if (found == sessions_.end() || !found->second.attached) return false;
    const auto& sessionState = found->second;
    const auto& state = instances_.at(sessionState.instance);
    const size_t side = hand == XR_HAND_LEFT_EXT ? 0 : 1;
    if (sessionState.profiles[side] != state.profile) return false;
    XrActionStateGetInfo input{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, state.pinch, state.hands[side]};
    XrActionStateFloat strength{XR_TYPE_ACTION_STATE_FLOAT, nullptr, 0, XR_FALSE, 0, XR_FALSE};
    if (XR_FAILED(state.getFloat(session, &input, &strength)) || !strength.isActive ||
        !std::isfinite(strength.currentState)) return false;
    value.strength = std::clamp(strength.currentState, 0.0f, 1.0f);
    input.action = state.pinchPressed;
    XrActionStateBoolean pressed{XR_TYPE_ACTION_STATE_BOOLEAN, nullptr, XR_FALSE, XR_FALSE, 0, XR_FALSE};
    if (XR_SUCCEEDED(state.getBoolean(session, &input, &pressed)) && pressed.isActive) {
        value.pinching = pressed.currentState == XR_TRUE;
    }
    if (sessionState.aims[side]) {
        input.action = state.aim;
        XrActionStatePose pose{XR_TYPE_ACTION_STATE_POSE, nullptr, XR_FALSE};
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION, nullptr, 0, {}};
        constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if (XR_SUCCEEDED(state.getPose(session, &input, &pose)) && pose.isActive &&
            XR_SUCCEEDED(state.locate(sessionState.aims[side], info.baseSpace, info.time, &location)) &&
            (location.locationFlags & valid) == valid) {
            value.aimPose = location.pose;
            value.aimValid = true;
        }
    }
    return true;
}

}  // namespace venture::quest_layer
