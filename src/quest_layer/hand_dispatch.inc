XrResult XRAPI_CALL attachHands(XrSession s,
                                const XrSessionActionSetsAttachInfo *info) {
  auto *i = find_session(s);
  if (!i)
    return XR_ERROR_HANDLE_INVALID;
  auto f = resolve<PFN_xrAttachSessionActionSets>(i->next, i->handle,
                                                  "xrAttachSessionActionSets");
  return f ? pinch.attach(s, info, f) : XR_ERROR_FUNCTION_UNSUPPORTED;
}
XrResult XRAPI_CALL syncHands(XrSession s, const XrActionsSyncInfo *info) {
  auto *i = find_session(s);
  if (!i)
    return XR_ERROR_HANDLE_INVALID;
  auto f = resolve<PFN_xrSyncActions>(i->next, i->handle, "xrSyncActions");
  if (!f)
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  auto result = pinch.sync(s, info, f);
#ifdef VENTURE_ANDROID_INPUT_DEBUG
  if (result == XR_SUCCESS)
    input_debug::synced(s);
#endif
  return result;
}
XrResult XRAPI_CALL createTracker(XrSession s,
                                  const XrHandTrackerCreateInfoEXT *info,
                                  XrHandTrackerEXT *out) {
  auto *i = find_session(s);
  if (!i)
    return XR_ERROR_HANDLE_INVALID;
  auto f = resolve<PFN_xrCreateHandTrackerEXT>(i->next, i->handle,
                                               "xrCreateHandTrackerEXT");
  auto loc = resolve<PFN_xrLocateHandJointsEXT>(i->next, i->handle,
                                                "xrLocateHandJointsEXT");
  auto del = resolve<PFN_xrDestroyHandTrackerEXT>(i->next, i->handle,
                                                  "xrDestroyHandTrackerEXT");
  if (!f || !loc || !del)
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  auto result = f(s, info, out);
  if (result == XR_SUCCESS) {
    std::lock_guard lock(trackerMutex);
    trackers[*out] = {i->handle, s, info->hand, loc, del,
                      i->emulates("XR_FB_hand_tracking_mesh"), i->emulates("XR_FB_hand_tracking_aim")};
  }
  return result;
}
XrResult XRAPI_CALL destroyTracker(XrHandTrackerEXT h) {
  std::lock_guard lock(trackerMutex);
  auto it = trackers.find(h);
  if (it == trackers.end())
    return XR_ERROR_HANDLE_INVALID;
  auto result = it->second.destroy(h);
  if (XR_SUCCEEDED(result))
    trackers.erase(it);
  return result;
}
XrResult XRAPI_CALL getHandMesh(XrHandTrackerEXT h, XrHandTrackingMeshFB *mesh) {
  XrHandEXT hand;
  {
    std::lock_guard lock(trackerMutex);
    auto it = trackers.find(h);
    if (it == trackers.end())
      return XR_ERROR_HANDLE_INVALID;
    if (!it->second.mesh)
      return XR_ERROR_FUNCTION_UNSUPPORTED;
    hand = it->second.hand;
  }
  auto result = venture::xr::copy_hand_mesh(venture::xr::hand_model(hand == XR_HAND_LEFT_EXT), mesh);
  records::write("Hand mesh hand=" + std::to_string(hand) + " result=" + std::to_string(result) +
                 " vertex capacity=" + std::to_string(mesh ? mesh->vertexCapacityInput : 0));
  return result;
}

// Only remove structures implemented here. Restore in reverse order so
// interleaved native velocity and extension outputs retain their links.
struct HandOutput {
  void **link;
  XrBaseOutStructure *node;
  HandOutput(void **head, XrStructureType type, bool detach) : link(head), node(nullptr) {
    while (*link) {
      auto *current = static_cast<XrBaseOutStructure *>(*link);
      if (current->type == type) {
        node = current;
        if (detach)
          *link = node->next;
        else
          link = nullptr;
        return;
      }
      link = reinterpret_cast<void **>(&current->next);
    }
  }
  ~HandOutput() {
    if (node && link)
      *link = node;
  }
};

XrResult XRAPI_CALL locateHand(XrHandTrackerEXT h,
                               const XrHandJointsLocateInfoEXT *info,
                               XrHandJointLocationsEXT *out) {
  Tracker t;
  {
    std::lock_guard lock(trackerMutex);
    auto it = trackers.find(h);
    if (it == trackers.end())
      return XR_ERROR_HANDLE_INVALID;
    t = it->second;
  }
  if (!info || !out)
    return XR_ERROR_VALIDATION_FAILURE;
  HandOutput aimNode(&out->next, XR_TYPE_HAND_TRACKING_AIM_STATE_FB, t.aim);
  HandOutput scaleNode(&out->next, XR_TYPE_HAND_TRACKING_SCALE_FB, t.mesh);
  HandOutput velocityNode(&out->next, XR_TYPE_HAND_JOINT_VELOCITIES_EXT, false);
  auto r = t.locate(h, info, out);
  if (r != XR_SUCCESS)
    return r;
  if (t.mesh && scaleNode.node) {
    auto *velocities = reinterpret_cast<XrHandJointVelocitiesEXT *>(velocityNode.node);
    if (velocities && (!velocities->jointVelocities || velocities->jointCount != out->jointCount))
      return XR_ERROR_VALIDATION_FAILURE;
    r = venture::xr::hand_scale(t.hand == XR_HAND_LEFT_EXT, *out, velocities,
                               *reinterpret_cast<XrHandTrackingScaleFB *>(scaleNode.node));
    if (r != XR_SUCCESS)
      return r;
  }
  if (!t.aim || !aimNode.node)
    return r;
  auto *aim = reinterpret_cast<XrHandTrackingAimStateFB *>(aimNode.node);
  *aim = {XR_TYPE_HAND_TRACKING_AIM_STATE_FB,
          aim->next,
          0,
          {{0, 0, 0, 1}, {}},
          0,
          0,
          0,
          0};
#ifdef VENTURE_ANDROID_INPUT_DEBUG
  if (t.hand == XR_HAND_RIGHT_EXT && input_debug::injectHand(*out, *aim))
    return r;
#endif
  HandPinch sample;
  if (out->isActive && pinch.read(t.session, t.hand, *info, sample)) {
    aim->status = XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB;
    if (sample.aimValid) {
      aim->status |= XR_HAND_TRACKING_AIM_VALID_BIT_FB;
      aim->aimPose = sample.aimPose;
    }
    if (sample.pinching)
      aim->status |= XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
    aim->pinchStrengthIndex = sample.strength;
  }
  return r;
}
