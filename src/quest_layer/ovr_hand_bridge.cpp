// SPDX-License-Identifier: GPL-3.0-or-later
#include "quest_layer/ovr_hand_bridge.h"

#include "quest_layer/hand_fit.h"
#include "quest_layer/pico_log.h"
#include "dobby.h"

#include <android/log.h>
#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <optional>
#include <string>

namespace xrdroid::ovr {
namespace {

using Joint = XrHandJointEXT;
constexpr auto wrist = XR_HAND_JOINT_WRIST_EXT;
constexpr auto thumb = XR_HAND_JOINT_THUMB_METACARPAL_EXT;
constexpr XrQuaternionf identity{0, 0, 0, 1};

// The legacy OVR hand enum puts all fingertips at the end, omits three
// metacarpals, and has a forearm stub and a separate thumb trapezium.
struct BoneMapping { Joint joint; int16_t parent; int16_t child; };
constexpr std::array<BoneMapping, 24> bones{{
    {wrist, -1, -1}, {wrist, 0, -1}, {thumb, 0, 3},
    {thumb, 2, 4}, {XR_HAND_JOINT_THUMB_PROXIMAL_EXT, 3, 5},
    {XR_HAND_JOINT_THUMB_DISTAL_EXT, 4, 19},
    {XR_HAND_JOINT_INDEX_PROXIMAL_EXT, 0, 7}, {XR_HAND_JOINT_INDEX_INTERMEDIATE_EXT, 6, 8},
    {XR_HAND_JOINT_INDEX_DISTAL_EXT, 7, 20},
    {XR_HAND_JOINT_MIDDLE_PROXIMAL_EXT, 0, 10}, {XR_HAND_JOINT_MIDDLE_INTERMEDIATE_EXT, 9, 11},
    {XR_HAND_JOINT_MIDDLE_DISTAL_EXT, 10, 21},
    {XR_HAND_JOINT_RING_PROXIMAL_EXT, 0, 13}, {XR_HAND_JOINT_RING_INTERMEDIATE_EXT, 12, 14},
    {XR_HAND_JOINT_RING_DISTAL_EXT, 13, 22},
    {XR_HAND_JOINT_LITTLE_METACARPAL_EXT, 0, 16}, {XR_HAND_JOINT_LITTLE_PROXIMAL_EXT, 15, 17},
    {XR_HAND_JOINT_LITTLE_INTERMEDIATE_EXT, 16, 18}, {XR_HAND_JOINT_LITTLE_DISTAL_EXT, 17, 23},
    {XR_HAND_JOINT_THUMB_TIP_EXT, 5, -1}, {XR_HAND_JOINT_INDEX_TIP_EXT, 8, -1},
    {XR_HAND_JOINT_MIDDLE_TIP_EXT, 11, -1}, {XR_HAND_JOINT_RING_TIP_EXT, 14, -1},
    {XR_HAND_JOINT_LITTLE_TIP_EXT, 18, -1},
}};
using BonePoses = std::array<XrPosef, bones.size()>;

// These prefixes are the standard OVRPlugin Skeleton2Internal and
// HandStateInternal records. The original plugin owns the remaining fields.
struct OvrBone { int32_t id; int16_t parent; XrPosef pose; };
struct OvrSkeleton {
    int32_t type;
    uint32_t count;
    uint32_t capsuleCount;
    std::array<OvrBone, bones.size()> links;
};
struct OvrHandState {
    uint32_t status;
    XrPosef root;
    std::array<XrQuaternionf, bones.size()> rotations;
};
static_assert(sizeof(OvrBone) == 36 && offsetof(OvrBone, pose) == 8);
static_assert(offsetof(OvrSkeleton, links) == 12);
static_assert(offsetof(OvrHandState, rotations) == 32);

using GetSkeleton = int32_t (*)(int32_t, OvrSkeleton*);
using GetHandState = int32_t (*)(int32_t, int32_t, OvrHandState*);
GetSkeleton originalSkeleton2 = nullptr;
GetSkeleton originalSkeleton3 = nullptr;
GetHandState originalState = nullptr;
using GetHandState2 = int32_t (*)(int32_t, int32_t, int32_t, OvrHandState*);
GetHandState2 originalState2 = nullptr;

struct Hand {
    const void* source = nullptr;
    std::optional<BonePoses> bind;
    std::optional<Poses> live;
};
struct BindRequest {
    const void* source = nullptr;
    const Poses* poses = nullptr;
    size_t side;
};
thread_local BindRequest* request = nullptr;
std::mutex mutex;
std::array<Hand, 2> hands;
using Clock = std::chrono::steady_clock;
std::array<Clock::time_point, 2> bareHandSamples{};

using GetControllerInHand = int32_t (*)(int32_t, int32_t, int32_t*);
GetControllerInHand originalControllerInHand = nullptr;
using GetControllerMask = int32_t (*)(uint32_t*);
GetControllerMask originalConnectedControllers = nullptr;
GetControllerMask originalActiveControllers = nullptr;

// OVRPlugin Node::ControllerLeft and Node::ControllerRight, and the
// corresponding Controller flags in the Meta XR Core SDK.
constexpr int32_t leftController = 12;
constexpr int32_t rightController = 13;
constexpr std::array<uint32_t, 2> touchFlags{0x01, 0x02};
constexpr std::array<uint32_t, 2> handFlags{0x20, 0x40};

bool hasBareHand(size_t side) {
    const auto sample = bareHandSamples[side];
    return sample != Clock::time_point{} && Clock::now() - sample < std::chrono::milliseconds(150);
}

int32_t getControllerInHand(int32_t step, int32_t node, int32_t* inHand) {
    if (inHand && node >= leftController && node <= rightController) {
        std::lock_guard lock(mutex);
        if (hasBareHand(static_cast<size_t>(node - leftController))) {
            // OVRHand treats a failed controller query as "holding a controller"
            // and disables its otherwise valid pointer and pinch.
            *inHand = 0;
            PICO_LOG_ONCE("shim: reported controller not in hand during bare-hand tracking");
            return 0;
        }
    }
    return originalControllerInHand(step, node, inHand);
}

template <GetControllerMask& original>
int32_t getControllerMask(uint32_t* mask) {
    const auto result = original(mask);
    if (result != 0 || !mask) return result;
    std::lock_guard lock(mutex);
    for (size_t side = 0; side < bareHandSamples.size(); ++side) {
        if (hasBareHand(side)) {
            *mask = (*mask & ~touchFlags[side]) | handFlags[side];
            PICO_LOG_ONCE("shim: swapped Touch controller flag for bare hand in OVRPlugin mask");
        }
    }
    return result;
}

XrVector3f sub(XrVector3f a, XrVector3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
XrVector3f scale(XrVector3f a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(XrVector3f a, XrVector3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
XrVector3f cross(XrVector3f a, XrVector3f b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
XrQuaternionf inverse(XrQuaternionf q) { return {-q.x, -q.y, -q.z, q.w}; }
XrQuaternionf multiply(XrQuaternionf a, XrQuaternionf b) { return HandFit::multiply(a, b); }
XrVector3f rotate(XrQuaternionf q, XrVector3f v) {
    const auto r = multiply(multiply(q, {v.x, v.y, v.z, 0}), inverse(q));
    return {r.x, r.y, r.z};
}

XrQuaternionf align(XrVector3f from, XrVector3f to) {
    const float norm = std::sqrt(dot(from, from) * dot(to, to));
    if (!(norm > 1e-8f)) return identity;
    auto normal = cross(from, to);
    const float w = norm + dot(from, to);
    if (w <= norm * 1e-6f) {
        const auto axis = std::abs(from.x) < .7f * std::sqrt(dot(from, from))
            ? XrVector3f{1, 0, 0} : XrVector3f{0, 1, 0};
        normal = cross(from, axis);
    }
    const float denom = std::sqrt(dot(normal, normal) + w * w);
    return {normal.x / denom, normal.y / denom, normal.z / denom, w / denom};
}

// The legacy bones are X-forward. The two bases describe that SDK convention
// in the OpenXR wrist frame. The Unity legacy bone import mirrors X, whereas
// its OpenXR/world import mirrors Z. Compose those reflections for local data.
XrQuaternionf basis(size_t side) {
    constexpr float h = .7071067811865475f;
    return side == 0 ? XrQuaternionf{-h, 0, -h, 0} : XrQuaternionf{0, h, 0, h};
}
XrQuaternionf toOvr(XrQuaternionf q) { return {-q.x, q.y, -q.z, q.w}; }
XrVector3f toOvr(XrVector3f p) { return {-p.x, p.y, -p.z}; }

BonePoses frames(const Poses& poses, size_t side) {
    BonePoses result{};
    for (size_t i = 0; i < bones.size(); ++i) {
        result[i] = poses[bones[i].joint];
        result[i].orientation = multiply(result[i].orientation, basis(side));
    }
    // PICO does not track a forearm stub or a separate thumb trapezium.
    // The stub stays at the wrist, and the trapezium divides the wrist-to-thumb link.
    result[2].position = scale(result[2].position, .5f);
    return result;
}

BonePoses localBind(const Poses& poses, size_t side) {
    const auto world = frames(poses, side);
    BonePoses local{};
    local[0] = {identity, {}};
    for (size_t i = 1; i < bones.size(); ++i) {
        const auto& parent = world[bones[i].parent];
        const auto q = inverse(parent.orientation);
        local[i] = {multiply(q, world[i].orientation),
                    rotate(q, sub(world[i].position, parent.position))};
    }
    return local;
}

template <GetSkeleton& original>
int32_t getSkeleton(int32_t type, OvrSkeleton* output) {
    if (type < 0 || type > 1 || !output) return original(type, output);
    BindRequest binding{nullptr, nullptr, static_cast<size_t>(type)};
    auto* previous = request;
    request = &binding;
    const auto result = original(type, output);
    request = previous;
    if (result != 0 || output->type != type || output->count != bones.size()) return result;
    std::lock_guard lock(mutex);
    auto& state = hands[type];
    if (binding.poses) {
        if (binding.source != state.source) state.live.reset();
        state.source = binding.source;
        state.bind = localBind(*binding.poses, type);
        venture::quest_layer::pico_log::write("Bound legacy OVR hand type=" + std::to_string(type));
    }
    if (!state.bind) return result;
    for (size_t i = 0; i < bones.size(); ++i) {
        output->links[i] = {static_cast<int32_t>(i), bones[i].parent,
            {toOvr((*state.bind)[i].orientation), toOvr((*state.bind)[i].position)}};
    }
    output->capsuleCount = 0;  // The original capsules would be in a different bone frame.
    return result;
}

int32_t convertHandState(int32_t result, int32_t hand, OvrHandState* output) {
    if (result != 0 || hand < 0 || hand > 1 || !output || !(output->status & 1u)) return result;
    std::lock_guard lock(mutex);
    const auto& state = hands[hand];
    if (!state.bind || !state.live) return result;
    auto live = frames(*state.live, hand);
    for (size_t i = 1; i < bones.size(); ++i) {
        const auto child = bones[i].child;
        if (child >= 0) {
            auto& pose = live[i];
            const auto expected = rotate(pose.orientation, (*state.bind)[child].position);
            const auto measured = sub(live[child].position, pose.position);
            pose.orientation = multiply(align(expected, measured), pose.orientation);
        }
    }
    // OVR already supplies the wrist/root poses in its own coordinate system.
    for (size_t i = 1; i < bones.size(); ++i) {
        const auto& parent = live[bones[i].parent];
        output->rotations[i] = toOvr(multiply(inverse(parent.orientation), live[i].orientation));
    }
    return result;
}

int32_t getHandState(int32_t step, int32_t hand, OvrHandState* output) {
    return convertHandState(originalState(step, hand, output), hand, output);
}

int32_t getHandState2(int32_t step, int32_t frame, int32_t hand, OvrHandState* output) {
    return convertHandState(originalState2(step, frame, hand, output), hand, output);
}

// This PICO bridge exposes optical joints only. Enabling OVR controller-driven
// hands would advertise hand input alongside Touch without tracked joints.
int32_t (*originalSetDriven)(int32_t) = nullptr;
int32_t keepOpticalHandsOnly(int32_t) {
    return originalSetDriven(0);
}

}  // namespace

void install() {
    static std::mutex installMutex;
    static bool attempted = false;
    std::lock_guard lock(installMutex);
    if (attempted) return;
    void* library = dlopen("libOVRPlugin.so", RTLD_NOW | RTLD_NOLOAD);
    // A guest in its own linker namespace may already have loaded the plugin.
    const auto resolve = [library](const char* symbol) {
        return library ? dlsym(library, symbol) : DobbySymbolResolver("libOVRPlugin.so", symbol);
    };
    void* state = resolve("ovrp_GetHandState");
    if (!state) {
        if (library) dlclose(library);
        return;
    }
    attempted = true;
    const bool drivenHook = [&] {
        void* setter = resolve("ovrp_SetControllerDrivenHandPoses");
        return setter && DobbyHook(setter, reinterpret_cast<void*>(keepOpticalHandsOnly),
                                   reinterpret_cast<void**>(&originalSetDriven)) == 0;
    }();
    const bool inHandHook = [&] {
        void* controller = resolve("ovrp_GetControllerIsInHand");
        return controller && DobbyHook(controller, reinterpret_cast<void*>(getControllerInHand),
                                       reinterpret_cast<void**>(&originalControllerInHand)) == 0;
    }();
    const auto hookControllerMask = [&](const char* name, void* replacement, GetControllerMask& original) {
        void* target = resolve(name);
        return target && DobbyHook(target, replacement, reinterpret_cast<void**>(&original)) == 0;
    };
    const bool connectedMaskHook = hookControllerMask("ovrp_GetConnectedControllers2",
        reinterpret_cast<void*>(getControllerMask<originalConnectedControllers>), originalConnectedControllers);
    const bool activeMaskHook = hookControllerMask("ovrp_GetActiveController2",
        reinterpret_cast<void*>(getControllerMask<originalActiveControllers>), originalActiveControllers);
    const bool stateHook = DobbyHook(state, reinterpret_cast<void*>(getHandState),
                                      reinterpret_cast<void**>(&originalState)) == 0;
    void* state2 = resolve("ovrp_GetHandState2");
    const bool state2Hook = !state2 || DobbyHook(state2, reinterpret_cast<void*>(getHandState2),
                                                 reinterpret_cast<void**>(&originalState2)) == 0;
    auto hookSkeleton = [&](const char* symbol, void* replacement, GetSkeleton& original) {
        void* target = resolve(symbol);
        return stateHook && state2Hook && target &&
               DobbyHook(target, replacement, reinterpret_cast<void**>(&original)) == 0;
    };
    const bool skeleton2 = hookSkeleton("ovrp_GetSkeleton2",
        reinterpret_cast<void*>(getSkeleton<originalSkeleton2>), originalSkeleton2);
    const bool skeleton3 = hookSkeleton("ovrp_GetSkeleton3",
        reinterpret_cast<void*>(getSkeleton<originalSkeleton3>), originalSkeleton3);
    char msg[192];
    std::snprintf(msg, sizeof(msg),
                  "shim: hooked libOVRPlugin.so hand ABI: driven=%d inHand=%d conn=%d active=%d state=%d state2=%d skeleton2=%d skeleton3=%d",
                  drivenHook, inHandHook, connectedMaskHook, activeMaskHook,
                  stateHook, state2Hook, skeleton2, skeleton3);
    venture::quest_layer::pico_log::write(msg);
    __android_log_print(ANDROID_LOG_INFO, "XRdroid", "%s", msg);
    if (library) dlclose(library);
}

void observeBareHand(XrHandEXT hand, bool tracked) {
    if (hand != XR_HAND_LEFT_EXT && hand != XR_HAND_RIGHT_EXT) return;
    const size_t side = hand == XR_HAND_LEFT_EXT ? 0 : 1;
    std::lock_guard lock(mutex);
    bareHandSamples[side] = tracked ? Clock::now() : Clock::time_point{};
}

void setBindSource(XrHandEXT hand, const void* source, const Poses& poses) {
    if (request && request->side == (hand == XR_HAND_LEFT_EXT ? 0u : 1u)) {
        request->source = source;
        request->poses = &poses;
    }
}

void observe(XrHandEXT hand, const void* source, const XrHandJointLocationsEXT& locations) {
    std::lock_guard lock(mutex);
    auto& state = hands[hand == XR_HAND_LEFT_EXT ? 0 : 1];
    if (state.source != source) return;
    Poses poses;
    if (HandFit::wristRelative(locations, poses)) state.live = poses;
    else state.live.reset();
}

void forget(const void* source) {
    std::lock_guard lock(mutex);
    for (auto& hand : hands) {
        if (hand.source == source) hand = {};
    }
}

}  // namespace xrdroid::ovr
