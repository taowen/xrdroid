// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "quest_layer/pico_log.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <sys/system_properties.h>
#include <time.h>
#include <tuple>
#include <type_traits>
#include <unistd.h>

namespace venture::quest_layer::debug_input {
using Clock = std::chrono::steady_clock;
inline std::mutex mutex;
inline std::filesystem::path command;
inline std::string session;
inline std::atomic_bool enabled{false};
inline std::atomic<float> head_pitch_rad{0.0f};
inline std::atomic<float> head_yaw_rad{0.0f};
inline std::atomic_bool dump_layers_pending{false};
inline std::atomic<Clock::duration::rep> ui_only_until{0};
inline std::atomic<XrTime> last_xr_time{0};
inline std::map<XrAction, std::string> names;
inline std::map<XrAction, XrActionType> types;
inline std::map<XrPath, std::string> hands;
inline std::map<XrSpace, XrActionSpaceCreateInfo> spaces;
inline XrSpace view_space = XR_NULL_HANDLE;
inline std::atomic_uint tracked_sides{0};
inline std::map<std::tuple<XrSession, XrAction, XrPath>, XrTime> presses;
inline std::atomic_uint released_sides{0};
inline std::atomic_uint locate_failures{0};
struct ActionSlot {
  std::string hand;
  float x = 0.0f, y = 0.0f;
  Clock::time_point until{};
  bool changed = false, release = false, reported = false;
  XrTime change_time = 0;
  bool idle = false;
};

struct PoseSlot {
  std::string hand;
  float x = 0.0f, y = 0.0f;
  Clock::time_point until{};
  bool controller = false, checked = false, location_checked = false, reported = false, release = false;
};

struct HandSlot {
  float x = 0.0f, y = 0.0f;
  Clock::time_point until{};
  bool pinch = false, reported = false;
};

inline std::map<std::string, ActionSlot> active_actions;
inline std::map<std::string, PoseSlot> active_poses;
inline std::map<std::string, HandSlot> active_hands;
inline Clock::time_point next_check;

inline void configure(const std::filesystem::path& folder) {
  if (folder.parent_path().filename() != "com.xrdroid.venture") return;
  session = std::to_string(getpid()) + "-" + std::to_string(Clock::now().time_since_epoch().count());
  command = folder / ("input-" + session + ".txt");
  pico_log::write("input debug session " + session + " ready");
}

inline bool apply(XrInstance, const char* path, XrPath* out) {
  std::lock_guard lock(mutex);
  if (std::string_view(path) == "/user/hand/left") hands[*out] = "left";
  if (std::string_view(path) == "/user/hand/right") hands[*out] = "right";
  return false;
}
inline bool apply(XrActionSet, const XrActionCreateInfo* info, XrAction* out) {
  std::lock_guard lock(mutex);
  names[*out] = info->actionName;
  types[*out] = info->actionType;
  if (enabled) pico_log::write("DEBUG input action " + names[*out] + " type=" + std::to_string(info->actionType));
  return false;
}
inline bool apply(XrAction action) {
  std::lock_guard lock(mutex);
  std::erase_if(presses, [action](const auto& p) { return std::get<1>(p.first) == action; });
  names.erase(action);
  types.erase(action);
  return false;
}
inline bool apply(XrSession session_handle) {
  std::lock_guard lock(mutex);
  std::erase_if(presses, [session_handle](const auto& p) { return std::get<0>(p.first) == session_handle; });
  return false;
}
inline bool apply(XrSession, const XrActionSpaceCreateInfo* info, XrSpace* out) {
  std::lock_guard lock(mutex);
  spaces[*out] = *info;
  spaces[*out].next = nullptr;
  return false;
}
inline bool apply(XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* out) {
  if (info && out && info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW) {
    std::lock_guard lock(mutex);
    view_space = *out;
  }
  return false;
}
inline bool apply(XrSpace space) {
  std::lock_guard lock(mutex);
  spaces.erase(space);
  if (space == view_space) view_space = XR_NULL_HANDLE;
  return false;
}

// Observe runtime results before debug adjustments. A hand subaction is a
// path, not proof of whether the source is a controller or hand tracking.
inline void observe_tracking(XrSpace space, XrSpaceLocationFlags flags) {
  constexpr auto required = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                            XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
  if ((flags & required) != required || enabled || tracked_sides.load(std::memory_order_relaxed) == 3) return;
  std::lock_guard lock(mutex);
  const auto it = spaces.find(space);
  if (it == spaces.end()) return;
  const auto side = hands.find(it->second.subactionPath);
  if (side == hands.end()) return;
  const unsigned bit = side->second == "left" ? 1 : 2;
  if (!(tracked_sides.fetch_or(bit, std::memory_order_relaxed) & bit))
    pico_log::write("input: " + side->second + " action space orientation and position valid and tracked");
}

// Pair transitions on the same runtime action and subaction. Aggregate
// queries cannot establish which hand supplied the input.
inline void observe(XrResult result, XrSession owner, const XrActionStateGetInfo* info,
                    const XrActionStateBoolean* state) {
  if (released_sides.load(std::memory_order_relaxed) == 3) return;
  if (result != XR_SUCCESS) {
    std::lock_guard lock(mutex);
    std::erase_if(presses, [owner](const auto& p) { return std::get<0>(p.first) == owner; });
    return;
  }
  if (!info || !info->subactionPath || !state || (state->isActive && !state->changedSinceLastSync)) return;
  std::lock_guard lock(mutex);
  const auto side = hands.find(info->subactionPath);
  if (side == hands.end()) return;
  const auto key = std::make_tuple(owner, info->action, info->subactionPath);
  if (enabled || !state->isActive || state->lastChangeTime <= 0) {
    presses.erase(key);
    return;
  }
  if (state->currentState) {
    presses[key] = state->lastChangeTime;
    return;
  }
  auto press = presses.extract(key);
  if (press.empty() || press.mapped() >= state->lastChangeTime) return;
  const unsigned bit = side->second == "left" ? 1 : 2;
  if (!(released_sides.fetch_or(bit, std::memory_order_relaxed) & bit))
    pico_log::write("input: " + side->second + " active boolean action pressed and released");
}

inline void observe(XrResult result, XrSpace space, XrSpace base, XrTime time, const XrSpaceLocation* out) {
  if (result == XR_SUCCESS) {
    if (out) observe_tracking(space, out->locationFlags);
    return;
  }
  if (result != XR_ERROR_VALIDATION_FAILURE && result != XR_ERROR_HANDLE_INVALID &&
      result != XR_ERROR_TIME_INVALID) return;
  // Log one example per result and input category. Never log handle values,
  // times, pose data, or the contents of an extension output on a failure.
  const unsigned kind = result == XR_ERROR_VALIDATION_FAILURE ? 0 : result == XR_ERROR_HANDLE_INVALID ? 1 : 2;
  std::lock_guard lock(mutex);
  const auto it = spaces.find(space);
  const unsigned category = !space ? 0 : it == spaces.end() ? 1 : 2;
  const unsigned bit = 1u << (kind * 3 + category);
  if (locate_failures.fetch_or(bit, std::memory_order_relaxed) & bit) return;
  std::string line = "xrLocateSpace diagnostic " + pico_log::result_name(result);
  line += !space ? " space=null" : it == spaces.end() ? " space=unclassified" : " space=action";
  line += !base ? " base=null" : base == space ? " base=same" : " base=present";
  line += time > 0 ? " time=positive" : time == 0 ? " time=zero" : " time=negative";
  line += !out ? " output=null" : out->type == XR_TYPE_SPACE_LOCATION ? " output=location" : " output=unexpected";
  if (out) line += out->next ? " chain=present" : " chain=none";
  pico_log::write(line);
}

inline void observe(XrResult result, XrSession, const XrSpacesLocateInfo* info, const XrSpaceLocations* out) {
  if (result != XR_SUCCESS || !info || !out || !info->spaces || !out->locations || enabled ||
      tracked_sides.load(std::memory_order_relaxed) == 3) return;
  for (uint32_t i = 0; i < info->spaceCount && i < out->locationCount; ++i)
    observe_tracking(info->spaces[i], out->locations[i].locationFlags);
}

inline void reset() {
  std::lock_guard lock(mutex);
  spaces.clear();
  view_space = XR_NULL_HANDLE;
  hands.clear();
  names.clear();
  types.clear();
  presses.clear();
  released_sides = 0;
  tracked_sides = locate_failures = 0;
  active_actions.clear();
  active_poses.clear();
  active_hands.clear();
  enabled = false;
  ui_only_until = 0;
  head_pitch_rad.store(0.0f, std::memory_order_relaxed);
  head_yaw_rad.store(0.0f, std::memory_order_relaxed);
  dump_layers_pending.store(false, std::memory_order_relaxed);
  last_xr_time.store(0, std::memory_order_relaxed);
  next_check = {};
}

inline XrQuaternionf quat_mul(const XrQuaternionf& a, const XrQuaternionf& b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
          a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
          a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

inline XrQuaternionf quat_conj(const XrQuaternionf& q) {
  return {-q.x, -q.y, -q.z, q.w};
}

inline XrVector3f quat_rotate(const XrQuaternionf& q, const XrVector3f& v) {
  const XrQuaternionf p{v.x, v.y, v.z, 0.0f};
  const auto r = quat_mul(quat_mul(q, p), quat_conj(q));
  return {r.x, r.y, r.z};
}

inline bool has_view_offset() {
  return std::abs(head_pitch_rad.load(std::memory_order_relaxed)) > 1e-4f ||
         std::abs(head_yaw_rad.load(std::memory_order_relaxed)) > 1e-4f;
}

inline XrQuaternionf view_offset_quat() {
  const float p = head_pitch_rad.load(std::memory_order_relaxed) * 0.5f;
  const float y = head_yaw_rad.load(std::memory_order_relaxed) * 0.5f;
  const XrQuaternionf qy{0.0f, std::sin(y), 0.0f, std::cos(y)};
  const XrQuaternionf qx{std::sin(p), 0.0f, 0.0f, std::cos(p)};
  return quat_mul(qy, qx);
}

inline bool consume_layer_dump() {
  return dump_layers_pending.exchange(false, std::memory_order_relaxed);
}

inline XrTime current_xr_time() {
  if (const XrTime t = last_xr_time.load(std::memory_order_relaxed); t > 0) return t;
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<XrTime>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

inline bool has_ctrl_pose_for(const std::string& slot_hand) {
  for (const auto& [_, p] : active_poses) {
    if (p.controller && !p.release && (slot_hand == "any" || p.hand == slot_hand)) return true;
  }
  return false;
}

// Read at sync boundaries so repeated queries within one frame agree.
inline bool apply(XrSession, const XrActionsSyncInfo*) {
  std::lock_guard lock(mutex);
  const auto now = Clock::now();
  for (auto it = active_hands.begin(); it != active_hands.end();) {
    if (now >= it->second.until) {
      pico_log::write("DEBUG input release hand " + it->first +
                      (it->second.reported ? "" : " (not queried)"));
      it = active_hands.erase(it);
      continue;
    }
    ++it;
  }
  for (auto it = active_poses.begin(); it != active_poses.end();) {
    if (it->second.release) {
      it = active_poses.erase(it);
      continue;
    }
    if (now >= it->second.until) {
      it->second.release = true;
      pico_log::write("DEBUG input release " + it->first + (it->second.reported ? "" :
          it->second.location_checked ? " (orientation unavailable)" :
          it->second.checked ? " (location not queried)" : " (not queried)"));
    }
    ++it;
  }
  for (auto it = active_actions.begin(); it != active_actions.end();) {
    auto& slot = it->second;
    if (slot.idle) {
      if (!has_ctrl_pose_for(slot.hand)) {
        it = active_actions.erase(it);
        continue;
      }
      slot.changed = false;
      ++it;
      continue;
    }
    if (slot.release) {
      if (has_ctrl_pose_for(slot.hand)) {
        slot.release = false;
        slot.changed = false;
        slot.idle = true;
        ++it;
        continue;
      }
      it = active_actions.erase(it);
      continue;
    }
    slot.changed = false;
    if (now >= slot.until) {
      slot.release = slot.changed = true;
      slot.change_time = std::max(slot.change_time + 1, current_xr_time());
      pico_log::write("DEBUG input release " + it->first + (slot.reported ? "" : " (not queried)"));
    }
    ++it;
  }
  if (now < next_check || command.empty()) return false;
  next_check = now + std::chrono::milliseconds(100);
  char value[PROP_VALUE_MAX]{};
  __system_property_get("debug.xrdroid.input", value);
  if (session != value) {
    ui_only_until = 0;
    head_pitch_rad.store(0.0f, std::memory_order_relaxed);
    head_yaw_rad.store(0.0f, std::memory_order_relaxed);
    dump_layers_pending.store(false, std::memory_order_relaxed);
    if (enabled.exchange(false)) {
      active_actions.clear();
      active_poses.clear();
      active_hands.clear();
      pico_log::write("DEBUG input disabled");
    }
    return false;
  }
  if (!enabled.exchange(true)) {
    presses.clear();
    pico_log::write("DEBUG input enabled for " + session);
    for (const auto& [key, action] : names)
      pico_log::write("DEBUG input action " + action + " type=" + std::to_string(types.at(key)));
  }
  std::ifstream in(command);
  if (!in) return false;
  if (unlink(command.c_str()) != 0) return false;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream iss(line);
    std::string cmd;
    if (!(iss >> cmd)) continue;
    if (cmd == "head") {
      float pitch_deg = 0.0f, yaw_deg = 0.0f;
      if (!(iss >> pitch_deg) || !std::isfinite(pitch_deg)) {
        pico_log::write("DEBUG input rejected invalid head command");
        continue;
      }
      if (iss >> yaw_deg) {
        if (!std::isfinite(yaw_deg)) {
          pico_log::write("DEBUG input rejected invalid head command");
          continue;
        }
      } else {
        yaw_deg = 0.0f;
      }
      constexpr float kDegToRad = 3.14159265f / 180.0f;
      const float cp = std::clamp(pitch_deg, -85.0f, 85.0f);
      const float cy = std::clamp(yaw_deg, -180.0f, 180.0f);
      head_pitch_rad.store(cp * kDegToRad, std::memory_order_relaxed);
      head_yaw_rad.store(cy * kDegToRad, std::memory_order_relaxed);
      pico_log::write("DEBUG input head pitch=" + std::to_string(cp) + " yaw=" + std::to_string(cy));
      continue;
    }
    if (cmd == "hand") {
      std::string side;
      int ms = 0, pinch = 0;
      float x = 0.0f, y = 0.0f;
      if (!(iss >> side >> ms >> x >> y >> pinch) ||
          (side != "left" && side != "right") ||
          ms < 30 || ms > 10000 || !std::isfinite(x) || !std::isfinite(y) ||
          std::abs(x) > 1.0f || std::abs(y) > 1.0f || (pinch != 0 && pinch != 1)) {
        pico_log::write("DEBUG input rejected invalid hand command");
        continue;
      }
      active_hands[side] = HandSlot{x, y, now + std::chrono::milliseconds(ms), pinch != 0, false};
      pico_log::write("DEBUG input begin hand " + side + (pinch ? " pinch" : " open"));
      continue;
    }
    if (cmd == "ui-only") {
      ui_only_until = (now + std::chrono::seconds(20)).time_since_epoch().count();
      pico_log::write("DEBUG omitting secure layers for 20s");
      continue;
    }
    if (cmd == "layers") {
      dump_layers_pending.store(true, std::memory_order_relaxed);
      pico_log::write("DEBUG input layers requested");
      continue;
    }
    std::string action = std::move(cmd);
    std::string side;
    int ms = 0, virtual_controller = 0;
    float a = 0.0f, b = 0.0f;
    if (action.size() >= XR_MAX_ACTION_NAME_SIZE ||
        !(iss >> side >> ms >> a >> b >> virtual_controller) ||
        (virtual_controller != 0 && virtual_controller != 1) ||
        (side != "left" && side != "right" && side != "any") ||
        ms < 30 || ms > 10000 || !std::isfinite(a) || !std::isfinite(b) ||
        std::abs(a) > 1 || std::abs(b) > 1) {
      pico_log::write("DEBUG input rejected invalid command");
      continue;
    }
    bool found = false;
    for (const auto& [key, val] : names) {
      if (action != val) continue;
      found = true;
      const auto kind = types.at(key);
      if (virtual_controller && (side == "any" || kind != XR_ACTION_TYPE_POSE_INPUT)) {
        pico_log::write("DEBUG input rejected invalid command");
        break;
      }
      if (kind == XR_ACTION_TYPE_POSE_INPUT) {
        active_poses[action] = PoseSlot{side, a, b, now + std::chrono::milliseconds(ms),
                                        virtual_controller != 0, false, false, false, false};
        pico_log::write("DEBUG input begin " + action + " " + side +
                       (virtual_controller ? " virtual controller" : ""));
      } else {
        active_actions[action] = ActionSlot{side, a, b, now + std::chrono::milliseconds(ms),
                                            true, false, false, current_xr_time(), false};
        pico_log::write("DEBUG input begin " + action + " " + side);
      }
      break;
    }
    if (!found) pico_log::write("DEBUG input rejected unknown action");
  }
  return false;
}

inline std::pair<const std::string, PoseSlot>* find_pose_slot(XrAction action, XrPath path) {
  const auto nit = names.find(action);
  if (nit == names.end()) return nullptr;
  const auto pit = active_poses.find(nit->second);
  if (pit == active_poses.end() || pit->second.release) return nullptr;
  if (pit->second.hand != "any") {
    const auto side = hands.find(path);
    if (side == hands.end() || side->second != pit->second.hand) return nullptr;
  }
  return &(*pit);
}

inline bool apply(XrSession, const XrActionStateGetInfo* info, XrActionStatePose* out) {
  if (!enabled) return false;
  std::lock_guard lock(mutex);
  auto* entry = find_pose_slot(info->action, info->subactionPath);
  if (!entry) return false;
  auto& slot = entry->second;
  if (!slot.checked) {
    pico_log::write(out->isActive ? "DEBUG input pose action active" : "DEBUG input pose action inactive");
    slot.checked = true;
  }
  if (slot.controller) out->isActive = XR_TRUE;
  return slot.controller;
}

template<class State>
bool apply(XrSession, const XrActionStateGetInfo* info, State* out) {
  if (!enabled) return false;
  std::lock_guard lock(mutex);
  const auto nit = names.find(info->action);
  if (nit == names.end()) return false;
  const auto ait = active_actions.find(nit->second);
  if (ait == active_actions.end()) return false;
  auto& slot = ait->second;
  if (slot.hand != "any") {
    const auto side = hands.find(info->subactionPath);
    if (side == hands.end() || side->second != slot.hand) return false;
  }
  if (!slot.reported && !slot.release && !slot.idle) {
    pico_log::write("DEBUG input simulated " + nit->second);
    slot.reported = true;
  }
  out->isActive = XR_TRUE;
  out->changedSinceLastSync = slot.changed;
  out->lastChangeTime = slot.change_time;
  const bool zero = slot.release || slot.idle;
  if constexpr (std::is_same_v<State, XrActionStateVector2f>)
    out->currentState = zero ? XrVector2f{} : XrVector2f{slot.x, slot.y};
  else if constexpr (std::is_same_v<State, XrActionStateBoolean>)
    out->currentState = !zero && slot.x > 0;
  else
    out->currentState = zero ? 0 : slot.x;
  return true;
}

template<class Location>
bool adjust(XrSpace space, Location* out, const XrSpaceLocation* head) {
  const auto it = spaces.find(space);
  if (it == spaces.end()) return false;
  auto* entry = find_pose_slot(it->second.action, it->second.subactionPath);
  if (!entry) return false;
  auto& slot = entry->second;
  bool valid = out->locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  if (!slot.location_checked) {
    pico_log::write(valid ? "DEBUG input pose orientation valid" : "DEBUG input pose orientation unavailable");
    slot.location_checked = true;
  }
  if (!valid && !slot.controller) return false;
  if (slot.controller) {
    // Explicit virtual hand controller anchored to the HMD view pose when
    // available so the simulated ray follows the viewer's facing direction.
    const XrVector3f v{slot.hand == "right" ? .22f : -.22f, -.18f, -.35f};
    if (head) {
      const auto d = quat_rotate(head->pose.orientation, v);
      out->pose.orientation = head->pose.orientation;
      out->pose.position = {head->pose.position.x + d.x,
                            head->pose.position.y + d.y,
                            head->pose.position.z + d.z};
    } else {
      out->pose = {{0, 0, 0, 1}, v};
    }
    out->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                         XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
  }
  if (!slot.reported) {
    pico_log::write("DEBUG input simulated " + entry->first);
    slot.reported = true;
  }
  // Relative yaw/pitch in radians for an already valid aim or gaze action.
  const float a = std::cos(slot.x/2), b = std::sin(slot.x/2), c = std::cos(slot.y/2), d = std::sin(slot.y/2);
  const XrQuaternionf r{a*d, b*c, -b*d, a*c};
  out->pose.orientation = quat_mul(out->pose.orientation, r);
  if (!slot.controller) out->locationFlags &= ~XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
  return true;
}

inline bool locate_debug_hand(bool left, XrSpace base, XrTime time, PFN_xrLocateSpace loc_fn,
                              XrSpaceLocation& out_pose, bool& out_pinch) {
  if (!enabled) return false;
  if (time > 0) last_xr_time.store(time, std::memory_order_relaxed);
  float x = 0.0f, y = 0.0f;
  bool pinch = false;
  XrSpace view = XR_NULL_HANDLE;
  {
    std::lock_guard lock(mutex);
    const std::string side = left ? "left" : "right";
    const auto it = active_hands.find(side);
    if (it == active_hands.end()) return false;
    if (Clock::now() >= it->second.until) return false;
    x = it->second.x;
    y = it->second.y;
    pinch = it->second.pinch;
    view = view_space;
    if (!it->second.reported) {
      pico_log::write("DEBUG input simulated hand " + side + (pinch ? " pinch" : " open"));
      it->second.reported = true;
    }
  }
  bool have_head = false;
  XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
  if (loc_fn && view != XR_NULL_HANDLE) {
    constexpr auto need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if (XR_SUCCEEDED(loc_fn(view, base, time, &head)) && (head.locationFlags & need) == need) {
      head.pose.orientation = quat_mul(head.pose.orientation, view_offset_quat());
      have_head = true;
    }
  }
  const XrVector3f v{left ? -0.18f : 0.18f, -0.16f, -0.35f};
  out_pose = {XR_TYPE_SPACE_LOCATION};
  if (have_head) {
    const auto d = quat_rotate(head.pose.orientation, v);
    out_pose.pose.orientation = head.pose.orientation;
    out_pose.pose.position = {head.pose.position.x + d.x,
                              head.pose.position.y + d.y,
                              head.pose.position.z + d.z};
  } else {
    out_pose.pose = {{0, 0, 0, 1}, v};
  }
  const float a = std::cos(x / 2), b = std::sin(x / 2), c = std::cos(y / 2), d = std::sin(y / 2);
  const XrQuaternionf r{a * d, b * c, -b * d, a * c};
  out_pose.pose.orientation = quat_mul(out_pose.pose.orientation, r);
  out_pose.locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                           XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
  out_pinch = pinch;
  return true;
}

inline XrSpaceLocation locate_head(XrSpace base, XrTime time, PFN_xrLocateSpace loc_fn, bool& have_head) {
  have_head = false;
  XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
  if (!enabled || !loc_fn) return head;
  XrSpace view = XR_NULL_HANDLE;
  bool ctrl = false;
  {
    std::lock_guard lock(mutex);
    view = view_space;
    for (const auto& [_, slot] : active_poses) {
      if (slot.controller && !slot.release) {
        ctrl = true;
        break;
      }
    }
  }
  if (!ctrl || view == XR_NULL_HANDLE) return head;
  constexpr auto need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  if (XR_SUCCEEDED(loc_fn(view, base, time, &head)) && (head.locationFlags & need) == need)
    have_head = true;
  return head;
}

inline bool apply(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out,
                  PFN_xrLocateSpace loc_fn = nullptr) {
  if (!enabled) return false;
  if (time > 0) last_xr_time.store(time, std::memory_order_relaxed);
  bool have_head = false;
  const XrSpaceLocation head = locate_head(base, time, loc_fn, have_head);
  std::lock_guard lock(mutex);
  if (!adjust(space, out, have_head ? &head : nullptr)) return false;
  for (auto* node = static_cast<XrBaseOutStructure*>(out->next); node; node = node->next)
    if (node->type == XR_TYPE_SPACE_VELOCITY)
      reinterpret_cast<XrSpaceVelocity*>(node)->velocityFlags = 0;
  return true;
}

inline bool apply(XrSession, const XrSpacesLocateInfo* info, XrSpaceLocations* out,
                  PFN_xrLocateSpace loc_fn = nullptr) {
  if (!enabled) return false;
  if (info && info->time > 0) last_xr_time.store(info->time, std::memory_order_relaxed);
  bool have_head = false;
  const XrSpaceLocation head = locate_head(info->baseSpace, info->time, loc_fn, have_head);
  std::lock_guard lock(mutex);
  bool modified = false;
  for (uint32_t i = 0; i < info->spaceCount && i < out->locationCount; ++i) {
    if (!adjust(info->spaces[i], &out->locations[i], have_head ? &head : nullptr)) continue;
    modified = true;
    for (auto* node = static_cast<XrBaseOutStructure*>(out->next); node; node = node->next) {
      if (node->type != XR_TYPE_SPACE_VELOCITIES) continue;
      auto* v = reinterpret_cast<XrSpaceVelocities*>(node);
      if (i < v->velocityCount) v->velocities[i].velocityFlags = 0;
    }
  }
  return modified;
}
}  // namespace venture::quest_layer::debug_input
