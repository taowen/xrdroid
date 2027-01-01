// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "quest_layer/hand_fit.h"
#include "quest_layer/hand_mesh.h"

namespace xrdroid {

// The first bind request fixes the mesh for the lifetime of the OpenXR instance.
class HandMeshProfile {
public:
    explicit HandMeshProfile(std::string directory);

    std::shared_ptr<const HandMesh> bind(XrHandEXT hand);
    void observe(XrHandEXT hand, const XrHandJointLocationsEXT& joints);
    XrResult applyScale(XrHandEXT hand, XrHandJointLocationsEXT& joints,
                        XrHandJointVelocitiesEXT* velocities, XrHandTrackingScaleFB& scale);

private:
    std::string profilePath(size_t side) const;

    const std::string directory_;
    std::mutex mutex_;
    std::array<std::shared_ptr<const HandMesh>, 2> meshes_;
    std::array<std::optional<HandFit>, 2> calibration_;
};

}  // namespace xrdroid
