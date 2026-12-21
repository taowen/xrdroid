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
    trackers[*out] = {i->handle, s, info->hand, loc, del};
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
  if (!out)
    return XR_ERROR_VALIDATION_FAILURE;
  auto **link = &out->next;
  while (*link && static_cast<XrBaseOutStructure *>(*link)->type !=
                      XR_TYPE_HAND_TRACKING_AIM_STATE_FB)
    link = reinterpret_cast<void **>(
        &static_cast<XrBaseOutStructure *>(*link)->next);
  auto *aim = static_cast<XrHandTrackingAimStateFB *>(*link);
  if (aim)
    *link = aim->next;
  auto r = t.locate(h, info, out);
  if (!aim)
    return r;
  *link = aim;
  if (r != XR_SUCCESS)
    return r;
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
