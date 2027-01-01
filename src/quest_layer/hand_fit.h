// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <openxr/openxr.h>

namespace xrdroid {

struct HandFit {
    std::array<XrPosef, XR_HAND_JOINT_COUNT_EXT> joints{};
    std::array<float, XR_HAND_JOINT_COUNT_EXT> radii{};

    static XrQuaternionf multiply(const XrQuaternionf& a, const XrQuaternionf& b) {
        return {
            a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
            a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
            a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w,
            a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z,
        };
    }

    static float distance(XrVector3f a, XrVector3f b = {}) {
        return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
    }

    static bool normalized(XrQuaternionf& q) {
        const float norm = std::sqrt(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w);
        if (!(norm > .9f && norm < 1.1f)) return false;
        q = {q.x/norm, q.y/norm, q.z/norm, q.w/norm};
        return true;
    }

    bool valid() const {
        for (size_t i = 0; i < joints.size(); ++i) {
            const auto& position = joints[i].position;
            const auto& q = joints[i].orientation;
            const float magnitude = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
            if (!(magnitude > 0.9f && magnitude < 1.1f && distance(position) < 0.30f &&
                  radii[i] >= 0.002f && radii[i] <= 0.045f)) return false;
        }
        const float length = distance(joints[XR_HAND_JOINT_MIDDLE_TIP_EXT].position);
        return length > 0.10f && length < 0.25f;
    }

    static bool wristRelative(const XrHandJointLocationsEXT& hand,
                              std::array<XrPosef, XR_HAND_JOINT_COUNT_EXT>& output) {
        if (!hand.isActive || !hand.jointLocations || hand.jointCount != output.size()) return false;
        const auto* samples = hand.jointLocations;
        constexpr XrSpaceLocationFlags validPose = XR_SPACE_LOCATION_POSITION_VALID_BIT |
            XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        for (size_t i = 0; i < output.size(); ++i) {
            if ((samples[i].locationFlags & validPose) != validPose) return false;
        }
        auto wrist = samples[XR_HAND_JOINT_WRIST_EXT].pose;
        if (!normalized(wrist.orientation)) return false;
        const XrQuaternionf inverse{-wrist.orientation.x, -wrist.orientation.y, -wrist.orientation.z,
                                     wrist.orientation.w};
        for (size_t i = 0; i < output.size(); ++i) {
            auto pose = samples[i].pose;
            if (!normalized(pose.orientation) || !std::isfinite(distance(pose.position, wrist.position))) return false;
            const auto offset = multiply(multiply(inverse, {
                pose.position.x - wrist.position.x, pose.position.y - wrist.position.y,
                pose.position.z - wrist.position.z, 0,
            }), wrist.orientation);
            output[i] = {multiply(inverse, pose.orientation), {offset.x, offset.y, offset.z}};
        }
        return true;
    }

    bool fromOpenHand(const XrHandJointLocationsEXT& hand) {
        if (!wristRelative(hand, joints)) return false;
        const auto* samples = hand.jointLocations;
        for (int tip : {XR_HAND_JOINT_INDEX_TIP_EXT, XR_HAND_JOINT_MIDDLE_TIP_EXT,
                        XR_HAND_JOINT_RING_TIP_EXT, XR_HAND_JOINT_LITTLE_TIP_EXT}) {
            const auto point = [&](int index) { return samples[index].pose.position; };
            const float chords = distance(point(tip - 3), point(tip - 2)) +
                distance(point(tip - 2), point(tip - 1)) + distance(point(tip - 1), point(tip));
            if (!(distance(point(tip - 3), point(tip)) >= 0.94f * chords)) return false;
        }
        if (distance(samples[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position,
                     samples[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position) < 0.035f) return false;
        for (size_t i = 0; i < joints.size(); ++i) {
            radii[i] = std::clamp(samples[i].radius, 0.004f, 0.035f);
        }
        // The joint radius primarily describes tracking. Keep the palm wide enough for rendering.
        radii[XR_HAND_JOINT_PALM_EXT] = 0.5f *
            distance(joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT].position,
                     joints[XR_HAND_JOINT_LITTLE_PROXIMAL_EXT].position);
        return valid();
    }

    bool load(const std::string& path) {
        std::ifstream file(path, std::ios::binary);
        return file.read(reinterpret_cast<char*>(joints.data()), sizeof(joints))
            && file.read(reinterpret_cast<char*>(radii.data()), sizeof(radii)) && valid();
    }

    bool save(const std::string& path) const {
        const std::string temporary = path + ".tmp";
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(joints.data()), sizeof(joints));
        file.write(reinterpret_cast<const char*>(radii.data()), sizeof(radii));
        file.close();
        const bool saved = file && std::rename(temporary.c_str(), path.c_str()) == 0;
        if (!saved) std::remove(temporary.c_str());
        return saved;
    }
};

}  // namespace xrdroid
