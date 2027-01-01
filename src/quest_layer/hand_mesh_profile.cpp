// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/hand_mesh_profile.h"

#include "quest_layer/pico_log.h"

#include <atomic>
#include <cstdio>
#include <utility>

namespace xrdroid {
namespace {
// A second instance in the same process may use the same profile file.
std::mutex profileStorageMutex;
}  // namespace

HandMeshProfile::HandMeshProfile(std::string directory) : directory_(std::move(directory)) {
    if (directory_.empty()) return;
    std::lock_guard storageLock(profileStorageMutex);
    for (size_t side = 0; side < calibration_.size(); ++side) {
        HandFit fit;
        if (fit.load(profilePath(side))) calibration_[side] = fit;
    }
}

std::string HandMeshProfile::profilePath(size_t side) const {
    // Preserve the on-device v1 sample names from before XRDroid.
    return directory_ + (side == 0 ? "/psp-hand-fit-v1-left.bin" : "/psp-hand-fit-v1-right.bin");
}

std::shared_ptr<const HandMesh> HandMeshProfile::bind(XrHandEXT hand) {
    const bool left = hand == XR_HAND_LEFT_EXT;
    const size_t side = left ? 0 : 1;
    std::lock_guard lock(mutex_);
    auto& mesh = meshes_[side];
    if (!mesh) {
        const auto& fit = calibration_[side];
        mesh = fit ? std::make_shared<HandMesh>(left, &fit->joints, &fit->radii)
                   : std::make_shared<HandMesh>(left);
        venture::quest_layer::pico_log::write(
            std::string("FB hand bind ") + (left ? "left: " : "right: ") +
            (fit ? "PICO joints" : "reference model"));
    }
    return mesh;
}

void HandMeshProfile::observe(XrHandEXT hand, const XrHandJointLocationsEXT& joints) {
    const size_t side = hand == XR_HAND_LEFT_EXT ? 0 : 1;
    HandFit fit;
    {
        std::lock_guard lock(mutex_);
        auto& calibration = calibration_[side];
        if (calibration || !fit.fromOpenHand(joints)) return;
        calibration = fit;
    }
    if (directory_.empty()) return;
    std::lock_guard storageLock(profileStorageMutex);
    if (fit.save(profilePath(side))) {
        venture::quest_layer::pico_log::write(
            std::string("shim: saved PICO hand calibration for ") + (side == 0 ? "left" : "right"));
    }
}

XrResult HandMeshProfile::applyScale(XrHandEXT hand, XrHandJointLocationsEXT& joints,
                                     XrHandJointVelocitiesEXT* velocities,
                                     XrHandTrackingScaleFB& scale) {
    if (scale.overrideHandScale &&
        (!std::isfinite(scale.overrideValueInput) || scale.overrideValueInput <= 0.0f)) {
        return XR_ERROR_VALIDATION_FAILURE;
    }
    scale.sensorOutput = scale.currentOutput = 1.0f;
    if (!joints.isActive || !joints.jointLocations || joints.jointCount != XR_HAND_JOINT_COUNT_EXT)
        return XR_SUCCESS;
    const auto mesh = bind(hand);
    constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT;
    auto* samples = joints.jointLocations;
    const auto& wrist = samples[XR_HAND_JOINT_WRIST_EXT];
    if (!(wrist.locationFlags & valid)) return XR_SUCCESS;
    const auto origin = wrist.pose.position;
    const auto scaleAboutWrist = [](XrVector3f value, XrVector3f base, float factor) {
        return XrVector3f{base.x + factor * (value.x - base.x),
                          base.y + factor * (value.y - base.y),
                          base.z + factor * (value.z - base.z)};
    };
    std::array<float, 4> ratios{};
    size_t count = 0;
    for (auto id : {XR_HAND_JOINT_INDEX_PROXIMAL_EXT, XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT,
                    XR_HAND_JOINT_RING_PROXIMAL_EXT, XR_HAND_JOINT_LITTLE_PROXIMAL_EXT}) {
        if (!(samples[id].locationFlags & valid)) continue;
        const float bindLength = xrdroid::HandFit::distance(mesh->joints[id].position);
        const float liveLength = xrdroid::HandFit::distance(samples[id].pose.position, origin);
        if (bindLength > .001f && liveLength > .001f && std::isfinite(liveLength)) {
            ratios[count++] = liveLength / bindLength;
        }
    }
    if (!count) return XR_SUCCESS;
    std::sort(ratios.begin(), ratios.begin() + count);
    scale.sensorOutput = scale.currentOutput = (ratios[(count - 1) / 2] + ratios[count / 2]) * .5f;
    static std::array<std::atomic_flag, 2> logged_scale{};
    const size_t side = hand == XR_HAND_LEFT_EXT ? 0 : 1;
    if (!logged_scale[side].test_and_set(std::memory_order_relaxed)) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "FB hand scale %s=%.3f (override=%d)",
                      side == 0 ? "left" : "right", scale.sensorOutput, int(scale.overrideHandScale));
        venture::quest_layer::pico_log::write(msg);
    }
    if (!scale.overrideHandScale) return XR_SUCCESS;
    scale.currentOutput = scale.overrideValueInput;
    const float ratio = scale.currentOutput / scale.sensorOutput;
    for (uint32_t i = 0; i < joints.jointCount; ++i) {
        if (!(samples[i].locationFlags & valid)) continue;
        auto& point = samples[i].pose.position;
        point = scaleAboutWrist(point, origin, ratio);
        samples[i].radius *= ratio;
    }
    XrHandJointVelocitiesEXT* vel = velocities;
    if (!vel) {
        for (auto* next = reinterpret_cast<XrBaseOutStructure*>(joints.next); next; next = next->next) {
            if (next->type != XR_TYPE_HAND_JOINT_VELOCITIES_EXT) continue;
            vel = reinterpret_cast<XrHandJointVelocitiesEXT*>(next);
            break;
        }
    }
    if (vel && vel->jointVelocities && vel->jointCount == joints.jointCount) {
        constexpr auto linearValid = XR_SPACE_VELOCITY_LINEAR_VALID_BIT;
        const auto wristVelocity = vel->jointVelocities[XR_HAND_JOINT_WRIST_EXT];
        for (uint32_t i = 0; i < vel->jointCount; ++i) {
            auto& velocity = vel->jointVelocities[i];
            if (!(wristVelocity.velocityFlags & linearValid)) velocity.velocityFlags &= ~linearValid;
            if (!(velocity.velocityFlags & linearValid)) continue;
            auto& v = velocity.linearVelocity;
            v = scaleAboutWrist(v, wristVelocity.linearVelocity, ratio);
        }
    }
    return XR_SUCCESS;
}

}  // namespace xrdroid
