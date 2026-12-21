#pragma once
#include <openxr/openxr.h>
#include <string_view>
namespace venture::quest_layer::input_debug {
void synced(XrSession);
bool injectHand(XrHandEXT, XrHandJointLocationsEXT &, XrHandTrackingAimStateFB &);
bool poll(XrEventDataBuffer &);
void layers(const XrFrameEndInfo &);
void init(XrInstance, PFN_xrGetInstanceProcAddr);
void bindings(XrInstance, const XrInteractionProfileSuggestedBinding &);
bool profile(XrPath, XrInteractionProfileState &);
PFN_xrVoidFunction intercept(std::string_view);
} // namespace venture::quest_layer::input_debug
