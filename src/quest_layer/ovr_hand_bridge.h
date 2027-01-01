// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <openxr/openxr.h>

namespace xrdroid::ovr {
using Poses = std::array<XrPosef, XR_HAND_JOINT_COUNT_EXT>;

void install();
void observeBareHand(XrHandEXT hand, bool tracked);
void setBindSource(XrHandEXT hand, const void* source, const Poses& poses);
void observe(XrHandEXT hand, const void* source, const XrHandJointLocationsEXT& locations);
void forget(const void* source);
}  // namespace xrdroid::ovr
