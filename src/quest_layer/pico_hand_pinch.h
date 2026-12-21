// Adapted from XRDroid pico_hand_pinch.h (taowen/arctrl).
#pragma once

#include <mutex>
#include <unordered_map>
#include <openxr/openxr.h>

namespace venture::quest_layer {

struct HandPinch {
    float strength = 0;
    bool pinching = false;
    XrPosef aimPose{};
    bool aimValid = false;
};

class PicoHandPinch {
public:
    void addInstance(XrInstance instance, PFN_xrGetInstanceProcAddr dispatch);
    void removeInstance(XrInstance instance);
    void addSession(XrSession session, XrInstance instance);
    void removeSession(XrSession session);

    XrResult suggest(XrInstance instance, const XrInteractionProfileSuggestedBinding* info,
                     PFN_xrSuggestInteractionProfileBindings forward);
    XrResult attach(XrSession session, const XrSessionActionSetsAttachInfo* info,
                    PFN_xrAttachSessionActionSets forward);
    XrResult sync(XrSession session, const XrActionsSyncInfo* info, PFN_xrSyncActions forward);
    bool usesHands(XrSession session, XrPath user);
    bool read(XrSession session, XrHandEXT hand, const XrHandJointsLocateInfoEXT& info, HandPinch& value);

private:
    struct Instance {
        XrActionSet set = XR_NULL_HANDLE;
        XrAction pinch = XR_NULL_HANDLE;
        XrAction pinchPressed = XR_NULL_HANDLE;
        XrAction aim = XR_NULL_HANDLE;
        XrPath profile = XR_NULL_PATH;
        XrPath hands[2]{};
        XrActionSuggestedBinding bindings[6]{};
        PFN_xrSuggestInteractionProfileBindings suggest = nullptr;
        PFN_xrCreateActionSpace createSpace = nullptr;
        PFN_xrGetActionStateFloat getFloat = nullptr;
        PFN_xrGetActionStateBoolean getBoolean = nullptr;
        PFN_xrGetActionStatePose getPose = nullptr;
        PFN_xrLocateSpace locate = nullptr;
        PFN_xrGetCurrentInteractionProfile getProfile = nullptr;
        bool suggested = false;
        bool guestSuggested = false;
    };
    struct Session {
        XrInstance instance = XR_NULL_HANDLE;
        XrSpace aims[2]{};
        XrPath profiles[2]{};
        bool attached = false;
    };

    std::mutex mutex_;
    std::unordered_map<XrInstance, Instance> instances_;
    std::unordered_map<XrSession, Session> sessions_;
};

}  // namespace venture::quest_layer
