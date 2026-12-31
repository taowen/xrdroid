// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "quest_layer/pico_log.h"
#include <chrono>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <sys/system_properties.h>
#include <tuple>
#include <type_traits>
#include <unistd.h>

namespace venture::quest_layer::debug_input {
using Clock = std::chrono::steady_clock;
inline std::mutex mutex;
inline std::filesystem::path command;
inline std::string session;
inline std::atomic_bool enabled{false};
inline std::map<XrAction, std::string> names;
inline std::map<XrAction, XrActionType> types;
inline std::map<XrPath, std::string> hands;
inline std::map<XrSpace, XrActionSpaceCreateInfo> spaces;
inline std::atomic_uint tracked_sides{0};
inline std::map<std::tuple<XrSession, XrAction, XrPath>, XrTime> presses;
inline std::atomic_uint released_sides{0};
inline std::atomic_uint locate_failures{0};
inline Clock::time_point next_check, until, pose_until;
inline std::string name, hand, pose_name, pose_hand;
inline float x, y, pose_x, pose_y;
inline bool changed, release, reported;
inline bool pose_controller, pose_checked, location_checked, pose_reported, pose_release;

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
inline bool apply(XrSpace space) {
  std::lock_guard lock(mutex);
  spaces.erase(space);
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
  hands.clear();
  names.clear();
  types.clear();
  presses.clear();
  released_sides = 0;
  tracked_sides = locate_failures = 0;
  name.clear();
  pose_name.clear();
  enabled = false;
  release = changed = reported = pose_controller = pose_release = pose_reported = false;
  next_check = {};
}

// Read at sync boundaries so repeated queries within one frame agree.
inline bool apply(XrSession, const XrActionsSyncInfo*) {
  std::lock_guard lock(mutex);
  const auto now = Clock::now();
  changed = false;
  if (release) {
    name.clear();
    release = false;
  }
  if (pose_release) {
    pose_name.clear();
    pose_controller = false;
    pose_release = false;
  }
  if (!name.empty() && now >= until) {
    release = changed = true;
    pico_log::write("DEBUG input release " + name + (reported ? "" : " (not queried)"));
  }
  if (!pose_name.empty() && now >= pose_until) {
    pose_release = true;
    pico_log::write("DEBUG input release " + pose_name + (pose_reported ? "" : location_checked
        ? " (orientation unavailable)" : pose_checked ? " (location not queried)" : " (not queried)"));
  }
  if (now < next_check || command.empty()) return false;
  next_check = now + std::chrono::milliseconds(100);
  char value[PROP_VALUE_MAX]{};
  __system_property_get("debug.xrdroid.input", value);
  if (session != value) {
    if (enabled.exchange(false)) pico_log::write("DEBUG input disabled");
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
  std::string action, side;
  int ms, virtual_controller;
  float a, b;
  in.width(XR_MAX_ACTION_NAME_SIZE);
  if (!(in >> action) || !(in.width(8), in >> side >> ms >> a >> b >> virtual_controller) ||
      (virtual_controller != 0 && virtual_controller != 1) ||
      (side != "left" && side != "right" && side != "any") ||
      ms < 30 || ms > 10000 || !std::isfinite(a) || !std::isfinite(b) ||
      std::abs(a) > 1 || std::abs(b) > 1) {
    pico_log::write("DEBUG input rejected invalid command");
    return false;
  }
  for (const auto& [key, value] : names) {
    if (action != value) continue;
    const auto kind = types.at(key);
    if (virtual_controller && (side == "any" || kind != XR_ACTION_TYPE_POSE_INPUT)) break;
    if (kind == XR_ACTION_TYPE_POSE_INPUT) {
      pose_controller = virtual_controller;
      pose_checked = location_checked = pose_reported = pose_release = false;
      pose_name = action;
      pose_hand = side;
      pose_x = a;
      pose_y = b;
      pose_until = now + std::chrono::milliseconds(ms);
      pico_log::write("DEBUG input begin " + pose_name + " " + pose_hand +
                     (pose_controller ? " virtual controller" : ""));
    } else {
      name = action;
      hand = side;
      x = a;
      y = b;
      until = now + std::chrono::milliseconds(ms);
      changed = true;
      release = reported = false;
      pico_log::write("DEBUG input begin " + name + " " + hand);
    }
    return false;
  }
  pico_log::write("DEBUG input rejected unknown action");
  return false;
}

inline bool match_slot(const std::string& slot_name, const std::string& slot_hand, XrAction action, XrPath path) {
  if (slot_name.empty()) return false;
  const auto it = names.find(action);
  if (it == names.end() || it->second != slot_name) return false;
  const auto side = hands.find(path);
  if (slot_hand != "any" && (side == hands.end() || side->second != slot_hand)) return false;
  return true;
}

inline bool selected(XrAction action, XrPath path) { return match_slot(name, hand, action, path); }
inline bool pose_selected(XrAction action, XrPath path) { return match_slot(pose_name, pose_hand, action, path); }

inline void report() {
  if (!reported && !release) pico_log::write("DEBUG input simulated " + name);
  reported = true;
}

inline void report_pose() {
  if (!pose_reported && !pose_release) pico_log::write("DEBUG input simulated " + pose_name);
  pose_reported = true;
}

inline bool apply(XrSession, const XrActionStateGetInfo* info, XrActionStatePose* out) {
  if (!enabled) return false;
  std::lock_guard lock(mutex);
  if (pose_release || !pose_selected(info->action, info->subactionPath)) return false;
  if (!pose_checked) {
    pico_log::write(out->isActive ? "DEBUG input pose action active" : "DEBUG input pose action inactive");
    pose_checked = true;
  }
  if (pose_controller) out->isActive = XR_TRUE;
  return pose_controller;
}

template<class State>
bool apply(XrSession, const XrActionStateGetInfo* info, State* out) {
  if (!enabled) return false;
  std::lock_guard lock(mutex);
  if (!selected(info->action, info->subactionPath)) return false;
  report();
  out->isActive = XR_TRUE;
  out->changedSinceLastSync = changed;
  if constexpr (std::is_same_v<State, XrActionStateVector2f>)
    out->currentState = release ? XrVector2f{} : XrVector2f{x, y};
  else if constexpr (std::is_same_v<State, XrActionStateBoolean>)
    out->currentState = !release && x > 0;
  else
    out->currentState = release ? 0 : x;
  return true;
}

template<class Location>
bool adjust(XrSpace space, Location* out) {
  if (pose_release || pose_name.empty()) return false;
  const auto it = spaces.find(space);
  if (it == spaces.end() || !pose_selected(it->second.action, it->second.subactionPath)) return false;
  bool valid = out->locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  if (!location_checked) {
    pico_log::write(valid ? "DEBUG input pose orientation valid" : "DEBUG input pose orientation unavailable");
    location_checked = true;
  }
  if (!valid && !pose_controller) return false;
  if (pose_controller) {
    // Explicit virtual hand controller in the caller's base space. Never
    // report its position or orientation as physically tracked.
    out->pose = {{0, 0, 0, 1}, {pose_hand == "right" ? .22f : -.22f, -.18f, -.35f}};
    out->locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
  }
  report_pose();
  // Relative yaw/pitch in radians for an already valid aim or gaze action.
  const auto q = out->pose.orientation;
  const float a = std::cos(pose_x/2), b = std::sin(pose_x/2), c = std::cos(pose_y/2), d = std::sin(pose_y/2);
  const XrQuaternionf r{a*d, b*c, -b*d, a*c};
  out->pose.orientation = {q.w*r.x + q.x*r.w + q.y*r.z - q.z*r.y,
                           q.w*r.y - q.x*r.z + q.y*r.w + q.z*r.x,
                           q.w*r.z + q.x*r.y - q.y*r.x + q.z*r.w,
                           q.w*r.w - q.x*r.x - q.y*r.y - q.z*r.z};
  out->locationFlags &= ~XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
  return true;
}

inline bool apply(XrSpace space, XrSpace, XrTime, XrSpaceLocation* out) {
  if (!enabled) return false;
  std::lock_guard lock(mutex);
  if (!adjust(space, out)) return false;
  for (auto* node = static_cast<XrBaseOutStructure*>(out->next); node; node = node->next)
    if (node->type == XR_TYPE_SPACE_VELOCITY)
      reinterpret_cast<XrSpaceVelocity*>(node)->velocityFlags = 0;
  return true;
}

inline bool apply(XrSession, const XrSpacesLocateInfo* info, XrSpaceLocations* out) {
  if (!enabled) return false;
  std::lock_guard lock(mutex);
  bool modified = false;
  for (uint32_t i = 0; i < info->spaceCount && i < out->locationCount; ++i) {
    if (!adjust(info->spaces[i], &out->locations[i])) continue;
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
