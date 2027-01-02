// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/hands.h"

#include "quest_layer/pico_log.h"
#include "runtime/xr/hands.h"
#ifdef VENTURE_DEBUG_INPUT
#include "quest_layer/debug_input.h"
#endif
#ifdef __ANDROID__
#include "quest_layer/hand_mesh_profile.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace venture::quest_layer::hands {
namespace {
struct Tracker {
  XrSession session;
  bool left, default_joints;
  Runtime runtime;
  std::array<bool, 4> pinching{};
};
std::mutex mutex;
std::unordered_map<XrHandTrackerEXT, std::shared_ptr<Tracker>> trackers;

std::shared_ptr<Tracker> find(XrHandTrackerEXT handle) {
  std::lock_guard lock(mutex);
  const auto it = trackers.find(handle);
  return it == trackers.end() ? nullptr : it->second;
}

// The runtime can write velocities and any other native output in place.
// Temporarily unlink only our outputs, restoring even adjacent nodes and
// preserving all caller pointers on every return, including a denied query.
struct Outputs {
  XrHandTrackingAimStateFB* aim = nullptr;
  XrHandTrackingScaleFB* scale = nullptr;
  XrHandTrackingCapsulesStateFB* capsules = nullptr;
  XrHandTrackingDataSourceStateEXT* data_source = nullptr;
  XrHandJointVelocitiesEXT* velocities = nullptr;
  struct Link { XrBaseOutStructure* parent; XrBaseOutStructure* node; };
  std::array<Link, 4> links{};
  unsigned count = 0;

  bool detach(XrHandJointLocationsEXT& joints, const Runtime& runtime) {
    auto* parent = reinterpret_cast<XrBaseOutStructure*>(&joints);
    // Reject cyclic output chains before changing any of their links.
    auto* slow = parent;
    for (auto* fast = parent; fast && fast->next;) {
      slow = slow->next;
      fast = fast->next->next;
      if (slow == fast) return false;
    }
    while (auto* node = parent->next) {
      if (runtime.aim && node->type == XR_TYPE_HAND_TRACKING_AIM_STATE_FB) {
        if (aim) return false;
        aim = reinterpret_cast<XrHandTrackingAimStateFB*>(node);
#ifdef __ANDROID__
        // PICO Space Pro natively fills XrHandTrackingAimStateFB on joints->next.
        parent = node;
        continue;
#endif
      } else if (runtime.mesh && node->type == XR_TYPE_HAND_TRACKING_SCALE_FB) {
        if (scale) return false;
        scale = reinterpret_cast<XrHandTrackingScaleFB*>(node);
        if (scale->overrideHandScale && (!std::isfinite(scale->overrideValueInput) || scale->overrideValueInput <= 0))
          return false;
      } else if (runtime.capsules && node->type == XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB) {
        if (capsules) return false;
        capsules = reinterpret_cast<XrHandTrackingCapsulesStateFB*>(node);
      } else if (node->type == XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT) {
        if (data_source) return false;
        data_source = reinterpret_cast<XrHandTrackingDataSourceStateEXT*>(node);
      } else {
        if (node->type == XR_TYPE_HAND_JOINT_VELOCITIES_EXT) {
          if (velocities) return false;
          velocities = reinterpret_cast<XrHandJointVelocitiesEXT*>(node);
          if (!velocities->jointVelocities || velocities->jointCount != XR_HAND_JOINT_COUNT_EXT) return false;
        }
        parent = node;
        continue;
      }
      links[count++] = {parent, node};
      parent->next = node->next;
    }
    return true;
  }
  ~Outputs() {
    while (count) {
      const auto [parent, node] = links[--count];
      parent->next = node;
    }
  }
};

#ifdef __ANDROID__
// PICO Space Pro native xrLocateHandJointsEXT output (libpxrruntime.so):
// type 0x4786a3ad writes HandState.ClickStrength (0..0.70 unpinched, 1.0 pinched) at +0x10.
struct PicoHandClickStrength {
  XrStructureType type = static_cast<XrStructureType>(0x4786a3ad);
  void* next = nullptr;
  float clickStrength = 0.0f;
};
constexpr XrHandTrackingAimFlagsFB kPicoAimClickedBit = 1ULL << 9;  // 0x200
constexpr XrHandTrackingAimFlagsFB kFbAimSpecMask =
    XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB |
    XR_HAND_TRACKING_AIM_VALID_BIT_FB |
    XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB |
    XR_HAND_TRACKING_AIM_MIDDLE_PINCHING_BIT_FB |
    XR_HAND_TRACKING_AIM_RING_PINCHING_BIT_FB |
    XR_HAND_TRACKING_AIM_LITTLE_PINCHING_BIT_FB |
    XR_HAND_TRACKING_AIM_SYSTEM_GESTURE_BIT_FB |
    XR_HAND_TRACKING_AIM_DOMINANT_HAND_BIT_FB |
    XR_HAND_TRACKING_AIM_MENU_PRESSED_BIT_FB;
#endif

XrVector3f sub(XrVector3f a, XrVector3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float dot(XrVector3f a, XrVector3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
XrVector3f cross(XrVector3f a, XrVector3f b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
XrQuaternionf inverse(XrQuaternionf q) { return {-q.x, -q.y, -q.z, q.w}; }
XrQuaternionf multiply(XrQuaternionf a, XrQuaternionf b) {
  return {
      a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
      a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
  };
}
XrQuaternionf normalize(XrQuaternionf q) {
  const float norm = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (!(norm > 1e-8f) || !std::isfinite(norm)) return {0, 0, 0, 1};
  return {q.x / norm, q.y / norm, q.z / norm, q.w / norm};
}
XrVector3f rotate(XrQuaternionf q, XrVector3f v) {
  const auto r = multiply(multiply(q, {v.x, v.y, v.z, 0}), inverse(q));
  return {r.x, r.y, r.z};
}
XrQuaternionf align(XrVector3f from, XrVector3f to) {
  const float norm = std::sqrt(dot(from, from) * dot(to, to));
  if (!(norm > 1e-8f) || !std::isfinite(norm)) return {0, 0, 0, 1};
  auto normal = cross(from, to);
  const float w = norm + dot(from, to);
  if (w <= norm * 1e-6f) {
    const auto axis = std::abs(from.x) < .7f * std::sqrt(dot(from, from))
        ? XrVector3f{1, 0, 0} : XrVector3f{0, 1, 0};
    normal = cross(from, axis);
  }
  const float denom = std::sqrt(dot(normal, normal) + w * w);
  if (!(denom > 1e-8f) || !std::isfinite(denom)) return {0, 0, 0, 1};
  return {normal.x / denom, normal.y / denom, normal.z / denom, w / denom};
}

void align_live_orientations(const std::array<XrPosef, XR_HAND_JOINT_COUNT_EXT>& bind_joints,
                             XrHandJointLocationsEXT& live) {
  if (!live.isActive || !live.jointLocations || live.jointCount != XR_HAND_JOINT_COUNT_EXT) return;
  constexpr XrSpaceLocationFlags valid =
      XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  constexpr std::array<int, 16> finger_joints{
      2, 3, 4, 7, 8, 9, 12, 13, 14, 17, 18, 19, 21, 22, 23, 24};
  for (int j : finger_joints) {
    auto& parent = live.jointLocations[j];
    const auto& child = live.jointLocations[j + 1];
    if ((parent.locationFlags & valid) != valid || (child.locationFlags & valid) != valid) continue;
    const auto bind_offset = sub(bind_joints[j + 1].position, bind_joints[j].position);
    const auto bind_local = rotate(inverse(bind_joints[j].orientation), bind_offset);
    const auto expected = rotate(parent.pose.orientation, bind_local);
    const auto measured = sub(child.pose.position, parent.pose.position);
    const auto dq = align(expected, measured);
    parent.pose.orientation = normalize(multiply(dq, parent.pose.orientation));
  }
}

XrResult locate_joints(const Runtime& runtime, XrHandTrackerEXT tracker,
                       const XrHandJointsLocateInfoEXT* info, XrHandJointLocationsEXT* joints,
                       XrHandTrackingAimStateFB* aim, float& pico_click_strength) {
  pico_click_strength = 0.0f;
#ifdef __ANDROID__
  PicoHandClickStrength pico_click{};
  void* saved_aim_next = nullptr;
  if (aim) {
    aim->status = 0;
    aim->aimPose = {{0, 0, 0, 1}, {0, 0, 0}};
    aim->pinchStrengthIndex = 0;
    aim->pinchStrengthMiddle = 0;
    aim->pinchStrengthRing = 0;
    aim->pinchStrengthLittle = 0;
    saved_aim_next = aim->next;
    pico_click.next = saved_aim_next;
    aim->next = &pico_click;
  }
  auto result = runtime.locate(tracker, info, joints);
  if (aim) aim->next = saved_aim_next;
  if (result == XR_ERROR_VALIDATION_FAILURE && aim) {
    // Retry with native aim state alone (without PICO ClickStrength extension).
    pico_click.clickStrength = 0.0f;
    result = runtime.locate(tracker, info, joints);
  }
  if (result == XR_ERROR_VALIDATION_FAILURE && aim) {
    auto* parent = reinterpret_cast<XrBaseOutStructure*>(joints);
    auto* aim_node = reinterpret_cast<XrBaseOutStructure*>(aim);
    while (parent->next && parent->next != aim_node) parent = parent->next;
    if (parent->next == aim_node) {
      parent->next = aim_node->next;
      result = runtime.locate(tracker, info, joints);
      parent->next = aim_node;
    }
  }
  pico_click_strength = pico_click.clickStrength;
  return result;
#else
  (void)aim;
  return runtime.locate(tracker, info, joints);
#endif
}

void populate_native_aim(const XrHandJointLocationsEXT& joints, float pico_click_strength,
                         std::array<bool, 4>& pinching, XrHandTrackingAimStateFB& aim) {
  const auto sanitize_strength = [](float v) {
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
  };
  const XrHandTrackingAimFlagsFB raw_status = aim.status;
  aim.pinchStrengthIndex = sanitize_strength(aim.pinchStrengthIndex);
  aim.pinchStrengthMiddle = sanitize_strength(aim.pinchStrengthMiddle);
  aim.pinchStrengthRing = sanitize_strength(aim.pinchStrengthRing);
  aim.pinchStrengthLittle = sanitize_strength(aim.pinchStrengthLittle);
#ifdef __ANDROID__
  // Strip PICO proprietary status bits (0x200, 0x4000, 0x8000) before returning to Quest games.
  aim.status = raw_status & kFbAimSpecMask;
  const float click_strength = sanitize_strength(pico_click_strength);
  // Translate PICO Space Pro's native ML index-pinch bit (0x200) + ClickStrength
  // only when PICO left XR_FB_hand_tracking_aim index pinch empty.
  if ((aim.status & XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB) == 0 &&
      aim.pinchStrengthIndex == 0.0f) {
    const bool pico_clicked = (raw_status & kPicoAimClickedBit) != 0;
    if (pico_clicked) {
      aim.status |= XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
      aim.pinchStrengthIndex = 1.0f;
    } else {
      aim.status &= ~XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
      aim.pinchStrengthIndex = std::clamp(click_strength * (0.65f / 0.70f), 0.0f, 0.65f);
    }
    pinching[0] = pico_clicked;
  }
  // Fill middle/ring/little only if PICO left them 0. Use center-to-center tip distance
  // (PICO tip radii are ~15mm each, so subtracting radii produces negative gaps).
  constexpr XrHandTrackingAimFlagsFB kNonIndexBits =
      XR_HAND_TRACKING_AIM_MIDDLE_PINCHING_BIT_FB |
      XR_HAND_TRACKING_AIM_RING_PINCHING_BIT_FB |
      XR_HAND_TRACKING_AIM_LITTLE_PINCHING_BIT_FB;
  if ((aim.status & kNonIndexBits) == 0 &&
      aim.pinchStrengthMiddle == 0.0f &&
      aim.pinchStrengthRing == 0.0f &&
      aim.pinchStrengthLittle == 0.0f) {
    const auto& thumb = joints.jointLocations[XR_HAND_JOINT_THUMB_TIP_EXT];
    const bool thumb_valid = (thumb.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
    constexpr std::array<int, 3> kTips{
        XR_HAND_JOINT_MIDDLE_TIP_EXT,
        XR_HAND_JOINT_RING_TIP_EXT,
        XR_HAND_JOINT_LITTLE_TIP_EXT,
    };
    float* const out_str[3]{
        &aim.pinchStrengthMiddle,
        &aim.pinchStrengthRing,
        &aim.pinchStrengthLittle,
    };
    for (std::size_t idx = 0; idx < kTips.size(); ++idx) {
      const std::size_t f = idx + 1;
      const auto& tip = joints.jointLocations[kTips[idx]];
      if (!thumb_valid || (tip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) == 0) {
        pinching[f] = false;
        continue;
      }
      const auto d = sub(thumb.pose.position, tip.pose.position);
      const float dist = std::sqrt(dot(d, d));
      if (!std::isfinite(dist)) {
        pinching[f] = false;
        continue;
      }
      *out_str[idx] = std::clamp((0.045f - dist) / (0.045f - 0.018f), 0.0f, 1.0f);
      pinching[f] = pinching[f] ? (dist < 0.028f) : (dist <= 0.020f);
      if (pinching[f])
        aim.status |= (XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB << f);
    }
  }
#else
  (void)joints;
  (void)pico_click_strength;
  (void)pinching;
  (void)raw_status;
#endif
  if (aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB) {
    const auto& pos = aim.aimPose.position;
    if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) {
      aim.status &= ~XR_HAND_TRACKING_AIM_VALID_BIT_FB;
      aim.aimPose.position = {0, 0, 0};
    }
    aim.aimPose.orientation = normalize(aim.aimPose.orientation);
  }
  PICO_LOG_ONCE("shim: using PICO native XR_FB_hand_tracking_aim");
}
}  // namespace

XrResult create(const Runtime& runtime, XrSession session, const XrHandTrackerCreateInfoEXT* info, XrHandTrackerEXT* out) {
  if (!runtime.create) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || !out) return XR_ERROR_VALIDATION_FAILURE;
  XrHandTrackerCreateInfoEXT forwarded = *info;
  auto* next = static_cast<const XrBaseInStructure*>(forwarded.next);
  bool stripped = false;
  while (next && next->type == XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT) {
    next = next->next;
    stripped = true;
  }
  if (stripped) {
    forwarded.next = next;
    PICO_LOG_ONCE("shim: stripped hand data-source create info to keep optical tracking");
  }
  const auto result = runtime.create(session, &forwarded, out);
  if (XR_SUCCEEDED(result)) {
    std::lock_guard lock(mutex);
    trackers[*out] = std::make_shared<Tracker>(Tracker{session, info->hand == XR_HAND_LEFT_EXT,
                                                       info->handJointSet == XR_HAND_JOINT_SET_DEFAULT_EXT, runtime});
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy(XrHandTrackerEXT tracker) {
  std::unique_lock lock(mutex);
  auto node = trackers.extract(tracker);
  if (!node) return XR_ERROR_HANDLE_INVALID;
  lock.unlock();
  const auto result = node.mapped()->runtime.destroy(tracker);
  if (XR_FAILED(result)) {
    lock.lock();
    trackers.insert(std::move(node));
  }
  return result;
}

void forget(XrSession session) {
  std::lock_guard lock(mutex);
  std::erase_if(trackers, [&](const auto& entry) { return entry.second->session == session; });
}

XRAPI_ATTR XrResult XRAPI_CALL mesh(XrHandTrackerEXT tracker, XrHandTrackingMeshFB* out) {
  const auto hand = find(tracker);
  if (!hand) return XR_ERROR_HANDLE_INVALID;
  if (!hand->runtime.mesh || !hand->default_joints) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!out || out->type != XR_TYPE_HAND_TRACKING_MESH_FB) return XR_ERROR_VALIDATION_FAILURE;
#ifdef __ANDROID__
  if (hand->runtime.mesh_profile) {
    const XrHandEXT xr_hand = hand->left ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
    const auto bound = hand->runtime.mesh_profile->bind(xr_hand);
    return bound->read(*out);
  }
#endif
  return xr::copy_hand_mesh(xr::hand_model(hand->left), out);
}

XRAPI_ATTR XrResult XRAPI_CALL locate(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT* info,
                                      XrHandJointLocationsEXT* joints) {
  const auto hand = find(tracker);
  if (!hand) return XR_ERROR_HANDLE_INVALID;
  // The model is indexed by the 26 standard joints. Leave any extended
  // joint set (including its count and output structures) to its provider.
  if (!hand->default_joints) return hand->runtime.locate(tracker, info, joints);
  if (!info || !joints || joints->type != XR_TYPE_HAND_JOINT_LOCATIONS_EXT || !joints->jointLocations ||
      joints->jointCount != XR_HAND_JOINT_COUNT_EXT) return XR_ERROR_VALIDATION_FAILURE;
  Outputs outputs;
  if (!outputs.detach(*joints, hand->runtime)) return XR_ERROR_VALIDATION_FAILURE;
  float pico_click_strength = 0.0f;
  const auto result = locate_joints(hand->runtime, tracker, info, joints, outputs.aim, pico_click_strength);
  if (XR_FAILED(result) || !joints->isActive) {
    std::lock_guard lock(mutex);
    hand->pinching.fill(false);
  }
  if (XR_FAILED(result)) return result;
#ifdef VENTURE_DEBUG_INPUT
  XrSpaceLocation debug_pose{XR_TYPE_SPACE_LOCATION};
  bool debug_pinch = false;
  if (debug_input::locate_debug_hand(hand->left, info->baseSpace, info->time,
                                     hand->runtime.locate_space, debug_pose, debug_pinch)) {
    xr::controller_hand_joints(hand->left, debug_pose, debug_pinch ? 1.0f : 0.0f, 0.0f, *joints);
    if (outputs.data_source) {
      outputs.data_source->isActive = XR_TRUE;
      outputs.data_source->dataSource = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
    }
    if (outputs.scale) {
      const auto scaled = xr::hand_scale(hand->left, *joints, outputs.velocities, *outputs.scale);
      if (XR_FAILED(scaled)) return scaled;
    }
    if (outputs.aim) {
      auto& aim = *outputs.aim;
      auto* next = aim.next;
      aim = {XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
      aim.next = next;
      aim.status = XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB | XR_HAND_TRACKING_AIM_VALID_BIT_FB |
                   (debug_pinch ? XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB : 0);
      aim.aimPose = debug_pose.pose;
      aim.pinchStrengthIndex = debug_pinch ? 1.0f : 0.0f;
    }
    if (outputs.capsules) xr::hand_capsules(*joints, *outputs.capsules);
    return result;
  }
#endif
#ifdef __ANDROID__
  const XrHandEXT xr_hand = hand->left ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
  if (hand->runtime.mesh_profile) {
    hand->runtime.mesh_profile->observe(xr_hand, *joints);
  }
  if (joints->isActive) {
    if (hand->runtime.mesh_profile) {
      const auto bound = hand->runtime.mesh_profile->bind(xr_hand);
      align_live_orientations(bound->joints, *joints);
    } else {
      align_live_orientations(xr::hand_model(hand->left).joints, *joints);
    }
  }
#else
  if (joints->isActive) {
    align_live_orientations(xr::hand_model(hand->left).joints, *joints);
  }
#endif
  if (outputs.data_source) {
    outputs.data_source->isActive = joints->isActive;
    outputs.data_source->dataSource = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
  }
  if (outputs.scale) {
#ifdef __ANDROID__
    const auto scaled = hand->runtime.mesh_profile
                            ? hand->runtime.mesh_profile->applyScale(xr_hand, *joints, outputs.velocities, *outputs.scale)
                            : xr::hand_scale(hand->left, *joints, outputs.velocities, *outputs.scale);
#else
    const auto scaled = xr::hand_scale(hand->left, *joints, outputs.velocities, *outputs.scale);
#endif
    if (XR_FAILED(scaled)) return scaled;
  }
  if (outputs.aim) {
    std::lock_guard lock(mutex);
    const bool has_native_aim =
        joints->isActive && (outputs.aim->status & XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB) != 0;
    if (has_native_aim) {
      populate_native_aim(*joints, pico_click_strength, hand->pinching, *outputs.aim);
    } else if (joints->isActive) {
      xr::hand_aim(*joints, hand->pinching, *outputs.aim);
    } else {
      auto& aim = *outputs.aim;
      auto* next = aim.next;
      aim = {XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
      aim.next = next;
      aim.aimPose.orientation.w = 1;
      hand->pinching.fill(false);
    }
  }
  if (outputs.capsules) xr::hand_capsules(*joints, *outputs.capsules);
  if (joints->isActive && (outputs.count || outputs.aim))
    VENTURE_QUEST_RECORD_ONCE("shim: derived hand outputs from PICO joints");
  return result;
}
}  // namespace venture::quest_layer::hands
