// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <openxr/openxr.h>

namespace venture::quest_layer {
enum class LaunchAlignment { Disabled, Local, LocalAndFloor, LocalAndStage };

constexpr bool aligns_space(LaunchAlignment alignment, XrReferenceSpaceType type) {
  return (type == XR_REFERENCE_SPACE_TYPE_LOCAL && alignment != LaunchAlignment::Disabled) ||
         (type == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR && alignment == LaunchAlignment::LocalAndFloor) ||
         (type == XR_REFERENCE_SPACE_TYPE_STAGE && alignment == LaunchAlignment::LocalAndStage);
}

// Compose the level launch frame with the app offset. LOCAL_FLOOR shares
// LOCAL's horizontal origin and yaw, but its Y is the runtime's real floor.
inline XrPosef align_local_pose(const XrPosef& origin, const XrPosef& offset, XrReferenceSpaceType type) {
  const bool floor = type == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
  const float a = origin.orientation.y, b = origin.orientation.w;
  const float c = 1 - 2 * a * a, s = 2 * a * b;
  const auto& q = offset.orientation;
  const auto& p = offset.position;
  return {{b * q.x + a * q.z, b * q.y + a * q.w, b * q.z - a * q.x, b * q.w - a * q.y},
          {origin.position.x + c * p.x + s * p.z, (floor ? 0.f : origin.position.y) + p.y,
           origin.position.z + c * p.z - s * p.x}};
}

// STAGE keeps its floor height; put its origin under the launch head and turn
// its forward toward the launch heading, like LOCAL shares the launch yaw.
inline XrPosef align_stage_pose(const XrPosef& head_in_stage, const XrPosef& offset) {
  const float a = head_in_stage.orientation.y, b = head_in_stage.orientation.w;
  const float c = 1 - 2 * a * a, s = 2 * a * b;
  const auto& q = offset.orientation;
  const auto& p = offset.position;
  return {{b * q.x + a * q.z, b * q.y + a * q.w, b * q.z - a * q.x, b * q.w - a * q.y},
          {head_in_stage.position.x + c * p.x + s * p.z, p.y,
           head_in_stage.position.z + c * p.z - s * p.x}};
}

// Only a LOCAL fallback shares the launch transform. STAGE has its own origin.
inline XrPosef fallback_floor_pose(const XrPosef& aligned, const XrPosef& requested,
                                   bool measured, float local_height) {
  if (!measured) return requested;
  auto pose = aligned;
  pose.position.y -= local_height;
  return pose;
}
}  // namespace venture::quest_layer
