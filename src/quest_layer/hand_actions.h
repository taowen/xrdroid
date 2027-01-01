// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>

#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace venture::quest_layer::hands {
// The EXT hand interaction profile is optional. Never take over an
// application's existing hand bindings or create a second input loop.
class Actions {
public:
  static std::shared_ptr<Actions> prepare(XrInstance instance, PFN_xrGetInstanceProcAddr next);
  XrResult attach(XrSession session, const XrSessionActionSetsAttachInfo* info);
  bool suggest(const XrInteractionProfileSuggestedBinding* info,
               PFN_xrSuggestInteractionProfileBindings forward, XrResult& out_result);
  XrResult sync(XrSession session, const XrActionsSyncInfo* info);
  struct Sample {
    std::optional<XrPosef> ray;
    std::optional<float> pinch;
    std::optional<bool> pinching;
  };
  Sample sample(XrSession session, bool left, const XrHandJointsLocateInfoEXT& info);
  bool attached(XrSession session);
  bool uses_hands(XrSession session, XrPath user);
  void forget(XrSession session);

private:
  bool ensure_created();
  std::once_flag create_once_;
  bool created_ = false;
  bool suggested_ = false;
  bool guest_suggested_ = false;
  XrInstance instance_{};
  PFN_xrGetInstanceProcAddr next_{};
  PFN_xrSuggestInteractionProfileBindings suggest_{};
  PFN_xrAttachSessionActionSets attach_{};
  PFN_xrSyncActions sync_{};
  PFN_xrCreateActionSpace space_{};
  PFN_xrLocateSpace locate_{};
  PFN_xrGetActionStateFloat strength_{};
  PFN_xrGetActionStateBoolean pressed_fn_{};
  PFN_xrGetActionStatePose pose_{};
  PFN_xrGetCurrentInteractionProfile get_profile_{};
  XrPath profile_{};
  XrActionSet set_{};
  XrAction aim_{}, pinch_{}, pinch_pressed_{};
  std::array<XrPath, 2> users_{};
  std::array<XrActionSuggestedBinding, 6> bindings_{};
  struct Session {
    std::array<XrSpace, 2> rays{};
    std::array<XrPath, 2> profiles{};
    bool synced = false;
  };
  std::mutex mutex_;
  std::unordered_map<XrSession, Session> sessions_;
};
}  // namespace venture::quest_layer::hands
