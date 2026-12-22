#include "quest_layer/input_debug.h"
#include "xr/hands.h"
#include <android/log.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/system_properties.h>
#include <time.h>
#include <unistd.h>
#include <unordered_map>

namespace venture::quest_layer::input_debug {
namespace {
#define TRACE(...)                                                             \
  __android_log_print(ANDROID_LOG_INFO, "VentureInput", __VA_ARGS__)
XrPath handProfile;
PFN_xrApplyHapticFeedback applyFeedback;
PFN_xrGetActionStateFloat getFloat;
PFN_xrGetActionStateBoolean getBool;
PFN_xrGetActionStatePose getPose;
PFN_xrCreateActionSpace createSpace;
PFN_xrDestroySpace destroySpace;
PFN_xrLocateSpace locateSpace;
PFN_xrPathToString pathText;
XrPath leftHand, right, touch;
XrSession pending{};
enum class Control { None, Pose, Trigger, Contact, A, B, Grip };

std::unordered_map<XrAction, Control> actions;
std::unordered_map<XrSpace, XrActionSpaceCreateInfo> spaces;
std::mutex guard;
// Wire format shared with tools/android/xr_input.py.
constexpr int ButtonMask = 0x0f, HandFlag = 0x10, MirrorFlag = 0x20;
constexpr bool validInput(int bits) {
  if (bits & HandFlag) return (bits & ~(HandFlag | MirrorFlag | 1)) == 0;
  return (bits & ~ButtonMask) == 0;
}

struct Command {
  XrPosef pose{};
  bool hand = false, mirror = false;
  int mask = 0, changed = 0;
  XrTime until = 0, release = 0, change[4]{};
  bool live = false;
  unsigned reads = 0;
  std::string raw;
} cmd;
XrTime now() {
  timespec t{};
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000000000LL + t.tv_nsec;
}
Control find(XrAction a, XrPath hand) {
  auto it = actions.find(a);
  if (it == actions.end() || (hand && hand != right))
    return Control::None;
  return it->second;
}
void update(XrSession s) {
  char buf[PROP_VALUE_MAX]{};
  __system_property_get("debug.venture.input", buf);
  std::lock_guard lock(guard);
  auto t = now();
  int old = cmd.mask;
  bool wasLive = cmd.live;
  bool wasHand = cmd.hand, wasMirror = cmd.mirror;
  if (cmd.raw != buf) {
    cmd.raw = buf;
    int pid, seq, duration, bits;
    float x, y, z, pitch, yaw;
    cmd.live = false;
    if (sscanf(buf, "%d,%d,%f,%f,%f,%f,%f,%d,%d", &pid, &seq, &x, &y, &z,
               &pitch, &yaw, &bits, &duration) == 9 &&
        pid == getpid() && validInput(bits) && duration >= 0 &&
        duration <= 3000 && fabs(x) <= 10 && fabs(y) <= 10 && fabs(z) <= 10 &&
        fabs(pitch) <= 90 && fabs(yaw) <= 360) {
      float a = pitch * 0.00872664626f, b = yaw * 0.00872664626f;
      cmd.pose = {{sinf(a) * cosf(b), cosf(a) * sinf(b), -sinf(a) * sinf(b),
                   cosf(a) * cosf(b)},
                  {x, y, z}};
      cmd.hand = bits & HandFlag;
      cmd.mirror = bits & MirrorFlag;
      cmd.mask = bits & ButtonMask;
      cmd.release = t + duration * 1000000LL;
      cmd.until = t + 20000000000LL;
      cmd.live = true;
      cmd.reads = 0;
      TRACE("seq=%d pose %.3f %.3f %.3f pitch %.1f yaw %.1f mask=%d spaces=%zu "
            "actions=%zu",
            seq, x, y, z, pitch, yaw, bits, spaces.size(), actions.size());
    } else
      TRACE("physical input restored");
  }
  if (cmd.live && t >= cmd.until) {
    cmd.live = false;
    TRACE("expired");
  }
  if (wasLive != cmd.live || (cmd.live && (wasHand != cmd.hand || wasMirror != cmd.mirror)))
    pending = s;
  if (!cmd.live || t >= cmd.release)
    cmd.mask = 0;
  cmd.changed = old ^ cmd.mask;
  if (cmd.changed) {
    for (int i = 0; i < 4; i++)
      if (cmd.changed & (1 << i))
        cmd.change[i] = t;
    TRACE("buttons=%d reads=%x", cmd.mask, cmd.reads);
  }
}
template <class State>
void button(const XrActionStateGetInfo &info, State &out) {
  std::lock_guard lock(guard);
  if (!cmd.live || cmd.hand)
    return;
  int index;
  switch (find(info.action, info.subactionPath)) {
  case Control::Trigger:
  case Control::Contact:
    index = 0;
    break;
  case Control::A:
    index = 1;
    break;
  case Control::B:
    index = 2;
    break;
  case Control::Grip:
    index = 3;
    break;
  default:
    return;
  }
  int bit = 1 << index;
  if (!(cmd.reads & bit))
    TRACE("read bit=%d native active=%d value=%f", bit, out.isActive,
          double(out.currentState));
  cmd.reads |= bit;
  out.currentState = (cmd.mask & bit) != 0;
  out.changedSinceLastSync = (cmd.changed & bit) != 0;
  out.lastChangeTime = cmd.change[index];
  out.isActive = XR_TRUE;
}
XrResult XRAPI_CALL scalar(XrSession s, const XrActionStateGetInfo *info,
                           XrActionStateFloat *out) {
  auto r = getFloat(s, info, out);
  if (r == XR_SUCCESS)
    button(*info, *out);
  return r;
}
XrResult XRAPI_CALL boolean(XrSession s, const XrActionStateGetInfo *info,
                            XrActionStateBoolean *out) {
  auto r = getBool(s, info, out);
  if (r == XR_SUCCESS)
    button(*info, *out);
  return r;
}
XrResult XRAPI_CALL pose(XrSession s, const XrActionStateGetInfo *info,
                         XrActionStatePose *out) {
  auto r = getPose(s, info, out);
  std::lock_guard lock(guard);
  if (r == XR_SUCCESS && cmd.live && !cmd.hand &&
      find(info->action, info->subactionPath) == Control::Pose)
    out->isActive = XR_TRUE;
  return r;
}
XrResult XRAPI_CALL create(XrSession s, const XrActionSpaceCreateInfo *info,
                           XrSpace *out) {
  auto r = createSpace(s, info, out);
  if (r == XR_SUCCESS) {
    std::lock_guard lock(guard);
    spaces[*out] = *info;
    spaces[*out].next = nullptr;
  }
  return r;
}
XrResult XRAPI_CALL destroy(XrSpace s) {
  std::lock_guard lock(guard);
  spaces.erase(s);
  return destroySpace(s);
}
XrQuaternionf mul(XrQuaternionf a, XrQuaternionf b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
          a.w * b.y + a.y * b.w + a.z * b.x - a.x * b.z,
          a.w * b.z + a.z * b.w + a.x * b.y - a.y * b.x,
          a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrResult XRAPI_CALL locate(XrSpace s, XrSpace base, XrTime t,
                           XrSpaceLocation *out) {
  auto r = locateSpace(s, base, t, out);
  if (r != XR_SUCCESS)
    return r;
  std::lock_guard lock(guard);
  if (!cmd.live || cmd.hand)
    return r;
  auto it = spaces.find(s);
  if (it == spaces.end() ||
      find(it->second.action, it->second.subactionPath) != Control::Pose)
    return r;
  if (!(cmd.reads & 16))
    TRACE("located right controller native flags=%llu",
          static_cast<unsigned long long>(out->locationFlags));
  cmd.reads |= 16;
  const auto &offset = it->second.poseInActionSpace;
  auto p = offset.position;
  auto q = cmd.pose.orientation;
  auto v = mul(mul(q, {p.x, p.y, p.z, 0}), {-q.x, -q.y, -q.z, q.w});
  out->pose = cmd.pose;
  out->pose.position.x += v.x;
  out->pose.position.y += v.y;
  out->pose.position.z += v.z;
  out->pose.orientation = mul(q, offset.orientation);
  out->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT |
                       XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                       XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
                       XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
  for (auto *ext = static_cast<XrBaseOutStructure *>(out->next); ext;
       ext = ext->next)
    if (ext->type == XR_TYPE_SPACE_VELOCITY)
      reinterpret_cast<XrSpaceVelocity *>(ext)->velocityFlags = 0;
  return r;
}
XrResult XRAPI_CALL feedback(XrSession session, const XrHapticActionInfo* action,
                             const XrHapticBaseHeader* info) {
  const auto result = applyFeedback(session, action, info);
  if (info && info->type == XR_TYPE_HAPTIC_VIBRATION) {
    const auto& vibration = *reinterpret_cast<const XrHapticVibration*>(info);
    std::lock_guard lock(guard);
    if (cmd.live && now() < cmd.until)
      TRACE("haptic amplitude=%.3f duration=%lld result=%d", vibration.amplitude,
            static_cast<long long>(vibration.duration), int(result));
  }
  return result;
}
} // namespace
void init(XrInstance h, PFN_xrGetInstanceProcAddr next) {
  std::lock_guard lock(guard);
  pending = nullptr;
  actions.clear();
  spaces.clear();
  cmd = {};
  auto load = [&](const char *name, auto &dest) {
    PFN_xrVoidFunction p = nullptr;
    next(h, name, &p);
    dest = reinterpret_cast<std::remove_reference_t<decltype(dest)>>(p);
  };

  load("xrApplyHapticFeedback", applyFeedback);
  load("xrGetActionStateFloat", getFloat);
  load("xrGetActionStateBoolean", getBool);
  load("xrGetActionStatePose", getPose);
  load("xrCreateActionSpace", createSpace);
  load("xrDestroySpace", destroySpace);
  load("xrLocateSpace", locateSpace);
  load("xrPathToString", pathText);
  PFN_xrStringToPath path{};
  load("xrStringToPath", path);
  path(h, "/interaction_profiles/ext/hand_interaction_ext", &handProfile);
  path(h, "/user/hand/left", &leftHand);
  path(h, "/user/hand/right", &right);
  path(h, "/interaction_profiles/oculus/touch_controller", &touch);
  TRACE("ready pid=%d", getpid());
}
void bindings(XrInstance h, const XrInteractionProfileSuggestedBinding &b) {
  if (!b.suggestedBindings || b.interactionProfile != touch)
    return;
  std::lock_guard lock(guard);
  for (uint32_t i = 0; i < b.countSuggestedBindings; i++) {
    auto entry = b.suggestedBindings[i];
    char buf[XR_MAX_PATH_LENGTH]{};
    uint32_t n = 0;
    if (XR_FAILED(pathText(h, entry.binding, sizeof(buf), &n, buf)))
      continue;
    std::string_view path(buf);
    if (!path.starts_with("/user/hand/right/input/"))
      continue;
    Control c = Control::None;
    if (path.ends_with("/pose"))
      c = Control::Pose;
    else if (path.ends_with("/trigger/value") ||
             path.ends_with("/trigger/click") ||
             path.ends_with("/select/click"))
      c = Control::Trigger;
    else if (path.ends_with("/trigger/touch"))
      c = Control::Contact;
    else if (path.ends_with("/a/click"))
      c = Control::A;
    else if (path.ends_with("/b/click"))
      c = Control::B;
    else if (path.ends_with("/squeeze/value"))
      c = Control::Grip;
    if (c != Control::None &&
        (b.interactionProfile == touch || !actions.contains(entry.action))) {
      actions[entry.action] = c;
      TRACE("binding %s", buf);
    }
  }
}
void synced(XrSession s) { update(s); }
bool injectHand(XrHandEXT hand, XrHandJointLocationsEXT &out, XrHandTrackingAimStateFB &aim) {
  std::lock_guard lock(guard);
  const bool left = hand == XR_HAND_LEFT_EXT;
  if (!cmd.live || !cmd.hand || (left && !cmd.mirror))
    return false;
  XrSpaceLocation grip{XR_TYPE_SPACE_LOCATION, nullptr,
                       XR_SPACE_LOCATION_POSITION_VALID_BIT |
                           XR_SPACE_LOCATION_POSITION_TRACKED_BIT |
                           XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                           XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT,
                       cmd.pose};
  if (left) {
    // Reflect the grip across the YZ plane. The hand model mirrors the bones.
    grip.pose.position.x *= -1;
    grip.pose.orientation.y *= -1;
    grip.pose.orientation.z *= -1;
  }
  xr::controller_hand_joints(left, grip, float(cmd.mask & 1), 0, out);
  aim.aimPose = grip.pose;
  aim.status = XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB |
               XR_HAND_TRACKING_AIM_VALID_BIT_FB;
  if (!left)
    aim.status |= XR_HAND_TRACKING_AIM_DOMINANT_HAND_BIT_FB;
  if (cmd.mask & 1)
    aim.status |= XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB;
  aim.pinchStrengthIndex = float(cmd.mask & 1);
  const unsigned readBit = left ? 128 : 64;
  if (!(cmd.reads & readBit))
    TRACE("%s hand delivered pinch=%d active=%d", left ? "left" : "right", cmd.mask & 1, out.isActive);
  cmd.reads |= readBit;
  return true;
}
bool poll(XrEventDataBuffer &out) {
  std::lock_guard lock(guard);
  if (!pending)
    return false;
  XrEventDataInteractionProfileChanged event{
      XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED, nullptr, pending};
  std::memcpy(&out, &event, sizeof(event));
  pending = nullptr;
  TRACE("profile changed");
  return true;
}
void layers(const XrFrameEndInfo &info) {
  std::lock_guard lock(guard);
  if (!cmd.live || (cmd.reads & 32))
    return;
  for (uint32_t i = 0; i < info.layerCount; i++) {
    auto *b = info.layers[i];
    if (b && b->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && !(cmd.reads & 256)) {
      const auto &layer = *reinterpret_cast<const XrCompositionLayerProjection *>(b);
      if (layer.views && layer.viewCount == 2) {
        const auto &a = layer.views[0].pose.position;
        const auto &z = layer.views[1].pose.position;
        const auto &q = layer.views[0].pose.orientation;
        TRACE("stereo center=%.3f %.3f %.3f left rotation=%.3f %.3f %.3f %.3f",
              (a.x + z.x) / 2, (a.y + z.y) / 2, (a.z + z.z) / 2, q.x, q.y, q.z, q.w);
        cmd.reads |= 256;
      }
    }
    if (!b || b->type != XR_TYPE_COMPOSITION_LAYER_QUAD)
      continue;
    auto *q = reinterpret_cast<const XrCompositionLayerQuad *>(b);
    auto p = q->pose.position;
    auto o = q->pose.orientation;
    TRACE("quad center=%.3f %.3f %.3f rotation=%.3f %.3f %.3f %.3f size=%.3f "
          "%.3f",
          p.x, p.y, p.z, o.x, o.y, o.z, o.w, q->size.width, q->size.height);
    cmd.reads |= 32;
  }
}
bool profile(XrPath user, XrInteractionProfileState &out) {
  std::lock_guard lock(guard);
  if (!cmd.live || (user != right && !(cmd.mirror && user == leftHand)))
    return false;
  TRACE("%s profile queried", cmd.hand ? "hand" : "touch");
  out.interactionProfile = cmd.hand ? handProfile : touch;
  return true;
}
PFN_xrVoidFunction intercept(std::string_view name) {
#define HOOK(symbol, fn)                                                       \
  if (name == #symbol)                                                         \
  return reinterpret_cast<PFN_xrVoidFunction>(&fn)

  if (applyFeedback) { HOOK(xrApplyHapticFeedback, feedback); }
  HOOK(xrGetActionStateBoolean, boolean);
  HOOK(xrGetActionStateFloat, scalar);
  HOOK(xrGetActionStatePose, pose);
  HOOK(xrCreateActionSpace, create);
  HOOK(xrDestroySpace, destroy);
  HOOK(xrLocateSpace, locate);
#undef HOOK
  return nullptr;
}
} // namespace venture::quest_layer::input_debug
