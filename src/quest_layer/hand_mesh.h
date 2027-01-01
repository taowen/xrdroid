// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>
#include <openxr/openxr.h>

extern "C" const unsigned char xrDroidHandTemplateLeft[];
extern "C" const unsigned char xrDroidHandTemplateRight[];

namespace xrdroid {

struct HandMesh {
    struct Vertex {
        XrVector3f position;
        XrVector3f normal;
        XrVector2f uv;
        XrVector4sFB joints;
        XrVector4f weights;
    };
    static_assert(sizeof(Vertex) == 56);

    std::array<XrPosef, XR_HAND_JOINT_COUNT_EXT> joints{};
    std::array<float, XR_HAND_JOINT_COUNT_EXT> radii{};
    std::array<XrHandJointEXT, XR_HAND_JOINT_COUNT_EXT> parents{};
    std::vector<Vertex> vertices;
    std::vector<int16_t> triangles;

    explicit HandMesh(bool left, const std::array<XrPosef, XR_HAND_JOINT_COUNT_EXT>* poses = nullptr,
                      const std::array<float, XR_HAND_JOINT_COUNT_EXT>* jointRadii = nullptr) : left_(left) {
        parents[XR_HAND_JOINT_WRIST_EXT] = XR_HAND_JOINT_MAX_ENUM_EXT;
        parents[XR_HAND_JOINT_PALM_EXT] = XR_HAND_JOINT_WRIST_EXT;
        int joint = XR_HAND_JOINT_THUMB_METACARPAL_EXT;
        for (int finger = 0; finger < 5; ++finger) {
            const int count = finger == 0 ? 4 : 5;
            for (int bone = 0; bone < count; ++bone, ++joint) {
                parents[joint] = bone == 0 ? XR_HAND_JOINT_WRIST_EXT : static_cast<XrHandJointEXT>(joint - 1);
            }
            isTip_[joint - 1] = true;
        }
        if (poses && jointRadii) {
            joints = *poses;
            radii = *jointRadii;
        } else {
            bindReferenceSurface();
        }
        alignThumbToMetaTrapezium();
        buildSurface();
    }

    XrResult read(XrHandTrackingMeshFB& output) const {
        output.jointCountOutput = joints.size();
        output.vertexCountOutput = vertices.size();
        output.indexCountOutput = triangles.size();
        if (!output.jointCapacityInput || !output.vertexCapacityInput || !output.indexCapacityInput) return XR_SUCCESS;
        if (output.jointCapacityInput < joints.size() || output.vertexCapacityInput < vertices.size() ||
            output.indexCapacityInput < triangles.size()) return XR_ERROR_SIZE_INSUFFICIENT;
        if (!output.jointBindPoses || !output.jointRadii || !output.jointParents ||
            !output.vertexPositions || !output.vertexNormals || !output.vertexUVs ||
            !output.vertexBlendIndices || !output.vertexBlendWeights || !output.indices) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        std::copy(joints.begin(), joints.end(), output.jointBindPoses);
        std::copy(radii.begin(), radii.end(), output.jointRadii);
        std::copy(parents.begin(), parents.end(), output.jointParents);
        std::copy(triangles.begin(), triangles.end(), output.indices);
        for (size_t i = 0; i < vertices.size(); ++i) {
            output.vertexPositions[i] = vertices[i].position;
            output.vertexNormals[i] = vertices[i].normal;
            output.vertexUVs[i] = vertices[i].uv;
            output.vertexBlendIndices[i] = vertices[i].joints;
            output.vertexBlendWeights[i] = vertices[i].weights;
        }
        return XR_SUCCESS;
    }

private:
    using Points = std::array<XrVector3f, XR_HAND_JOINT_COUNT_EXT>;

    struct Basis {
        XrVector3f across;
        XrVector3f up;
        XrVector3f forward;

        XrVector3f transform(XrVector3f offset, const Basis& target, float width, float length) const {
            return add(add(mul(target.across, dot(offset, across)*width),
                           mul(target.up, dot(offset, up)*width)),
                       mul(target.forward, dot(offset, forward)*length));
        }
    };

    const bool left_;
    std::array<bool, XR_HAND_JOINT_COUNT_EXT> isTip_{};

    static XrVector3f add(XrVector3f a, XrVector3f b) { return {a.x+b.x, a.y+b.y, a.z+b.z}; }
    static XrVector3f sub(XrVector3f a, XrVector3f b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
    static XrVector3f mul(XrVector3f a, float scale) { return {a.x*scale, a.y*scale, a.z*scale}; }
    static float dot(XrVector3f a, XrVector3f b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
    static XrVector3f cross(XrVector3f a, XrVector3f b) {
        return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x};
    }
    static float length(XrVector3f v) { return std::sqrt(dot(v,v)); }
    static XrVector3f unit(XrVector3f v) {
        const float size = length(v);
        return size > 0.00001f ? mul(v, 1.0f/size) : XrVector3f{0,0,0};
    }

    static XrVector3f palmWidth(const Points& p) {
        return sub(p[XR_HAND_JOINT_INDEX_PROXIMAL_EXT], p[XR_HAND_JOINT_LITTLE_PROXIMAL_EXT]);
    }

    const unsigned char* templateData() const {
        return left_ ? xrDroidHandTemplateLeft : xrDroidHandTemplateRight;
    }

    void alignThumbToMetaTrapezium() {
        // Meta's OVRPlugin hardcodes legacy Hand_Thumb0 (trapezium) in wrist space
        // and rotates it at runtime assuming XR_HAND_JOINT_THUMB_METACARPAL_EXT lies
        // strictly along Hand_Thumb0's X-axis. Projecting the bind thumb chain onto
        // that ray (preserving ThumbMeta->Prox->Dist->Tip bone vectors and skinning)
        // eliminates the ~1.1 cm backward thumb shift during live tracking.
        const float sign = left_ ? 1.0f : -1.0f;
        const XrVector3f origin{sign * 0.01050f, -0.01155f, -0.02007f};
        const XrVector3f rayDir{sign * 0.705436f, -0.305949f, -0.639340f};
        const auto& metaPos = joints[XR_HAND_JOINT_THUMB_METACARPAL_EXT].position;
        const float dist = length(sub(metaPos, origin));
        if (!(dist > 0.002f && dist < 0.08f)) return;
        const XrVector3f target = add(origin, mul(rayDir, dist));
        const XrVector3f delta = sub(target, metaPos);
        for (int j = XR_HAND_JOINT_THUMB_METACARPAL_EXT; j <= XR_HAND_JOINT_THUMB_TIP_EXT; ++j) {
            joints[j].position = add(joints[j].position, delta);
        }
    }

    void bindReferenceSurface() {
        constexpr XrQuaternionf identity{0, 0, 0, 1};
        Points source{}, points{};
        std::memcpy(source.data(), templateData() + 2 * sizeof(uint32_t), sizeof(source));
        const auto wrist = source[XR_HAND_JOINT_WRIST_EXT];
        const auto forward = unit(sub(source[XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT], wrist));
        const auto across = mul(palmWidth(source), left_ ? 1.0f : -1.0f);
        const auto right = unit(sub(across, mul(forward, dot(forward, across))));
        const auto up = cross(right, forward);
        for (size_t i = 0; i < joints.size(); ++i) {
            const auto offset = sub(source[i], wrist);
            points[i] = {dot(offset, right), dot(offset, up), -dot(offset, forward)};
        }
        // Normalize the oversized Godot template (~21.2 cm) to realistic ~17.5 cm
        // length while keeping its ~6.7 cm palm width, so first-launch HandScale
        // stays close to 1.0 even before PICO open-hand calibration is saved.
        const float rawLength = length(points[XR_HAND_JOINT_MIDDLE_TIP_EXT]);
        if (rawLength > 0.001f) {
            constexpr float kTargetLength = 0.175f;
            const float lengthScale = kTargetLength / rawLength;
            for (auto& p : points) {
                p.z *= lengthScale;
            }
        }
        for (size_t i = 0; i < joints.size(); ++i) {
            const auto forwardOfBone = unit(bone(points, i));
            const float w = 1.0f - forwardOfBone.z;
            const float size = std::sqrt(w*w + forwardOfBone.x*forwardOfBone.x + forwardOfBone.y*forwardOfBone.y);
            const auto orientation = i > XR_HAND_JOINT_WRIST_EXT && size > .001f
                ? XrQuaternionf{forwardOfBone.y/size, -forwardOfBone.x/size, 0, w/size} : identity;
            joints[i] = {orientation, points[i]};
            radii[i] = std::clamp(.25f * length(bone(points, i)), .004f, .02f);
        }
        radii[XR_HAND_JOINT_PALM_EXT] = .5f * length(palmWidth(points));
    }

    XrVector3f bone(const Points& p, size_t joint) const {
        if (joint <= XR_HAND_JOINT_WRIST_EXT)
            return sub(p[XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT], p[XR_HAND_JOINT_WRIST_EXT]);
        return isTip_[joint] ? sub(p[joint], p[joint - 1]) : sub(p[joint + 1], p[joint]);
    }

    Basis basis(const Points& p, size_t joint) const {
        const auto forward = unit(bone(p, joint));
        const auto handUp = unit(cross(bone(p, XR_HAND_JOINT_WRIST_EXT), palmWidth(p)));
        auto across = unit(cross(handUp, forward));
        if (dot(across, across) < 0.01f) across = unit(cross(forward, palmWidth(p)));
        return {across, cross(forward, across), forward};
    }

    void buildSurface() {
        const auto* data = templateData();
        std::array<uint32_t, 2> counts{};
        std::memcpy(counts.data(), data, sizeof(counts));
        Points original{}, measured{};
        std::memcpy(original.data(), data + sizeof(counts), sizeof(original));
        for (size_t i = 0; i < joints.size(); ++i) measured[i] = joints[i].position;

        vertices.resize(counts[0]);
        triangles.resize(counts[1]);
        const auto headerSize = sizeof(counts) + sizeof(original);
        const auto verticesSize = vertices.size() * sizeof(Vertex);
        std::memcpy(vertices.data(), data + headerSize, verticesSize);
        std::memcpy(triangles.data(), data + headerSize + verticesSize, triangles.size() * sizeof(int16_t));

        std::array<Basis, XR_HAND_JOINT_COUNT_EXT> fromBasis{}, toBasis{};
        std::array<float, XR_HAND_JOINT_COUNT_EXT> lengths{};
        const float width = std::clamp(length(palmWidth(measured)) / length(palmWidth(original)), 0.4f, 1.4f);
        for (size_t i = 0; i < joints.size(); ++i) {
            fromBasis[i] = basis(original, i);
            toBasis[i] = basis(measured, i);
            lengths[i] = std::clamp(length(bone(measured, i)) / std::max(length(bone(original, i)), 0.001f),
                                    0.35f, 2.5f);
        }

        for (auto& vertex : vertices) {
            const std::array indices{vertex.joints.x, vertex.joints.y, vertex.joints.z, vertex.joints.w};
            const std::array weights{vertex.weights.x, vertex.weights.y, vertex.weights.z, vertex.weights.w};
            XrVector3f position{}, normal{};
            for (size_t i = 0; i < indices.size(); ++i) {
                if (weights[i] <= 0) continue;
                const auto joint = indices[i];
                const auto offset = sub(vertex.position, original[joint]);
                const auto point = add(measured[joint], fromBasis[joint].transform(offset, toBasis[joint], width, lengths[joint]));
                position = add(position, mul(point, weights[i]));
                const auto direction = fromBasis[joint].transform(vertex.normal, toBasis[joint], 1/width, 1/lengths[joint]);
                normal = add(normal, mul(direction, weights[i]));
            }
            vertex.position = position;
            vertex.normal = unit(normal);
        }
    }
};

}  // namespace xrdroid
