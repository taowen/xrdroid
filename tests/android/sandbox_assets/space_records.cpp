// SPDX-License-Identifier: GPL-3.0-or-later
// Android/arm64: compile with records.cpp and VENTURE_DEBUG_INPUT.
#include "quest_layer/debug_input.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>

using namespace venture::quest_layer;

namespace {
constexpr XrSpaceLocationFlags tracked = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
    XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT |
    XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
XrResult outcome = XR_SUCCESS;
XrSpaceLocationFlags flags = tracked;
XrResult XRAPI_CALL button(XrSession, const XrActionStateGetInfo*, XrActionStateBoolean*) {
  return XR_SUCCESS;
}
XrResult XRAPI_CALL end_session(XrSession) { return XR_SUCCESS; }

XrResult XRAPI_CALL locate(XrSpace, XrSpace, XrTime, XrSpaceLocation* out) {
  if (out && outcome == XR_SUCCESS) out->locationFlags = flags;
  return outcome;
}
XrResult XRAPI_CALL many(XrSession, const XrSpacesLocateInfo*, XrSpaceLocations* out) {
  if (outcome == XR_SUCCESS) out->locations[0].locationFlags = flags;
  return outcome;
}
XrResult XRAPI_CALL path(XrInstance, const char* name, XrPath* out) {
  *out = std::string_view(name) == "/user/hand/left" ? 1 : 2;
  return XR_SUCCESS;
}
XrResult XRAPI_CALL create(XrSession, const XrActionSpaceCreateInfo* info, XrSpace* out) {
  *out = reinterpret_cast<XrSpace>(info->subactionPath);
  return XR_SUCCESS;
}
template <typename T> T wrap(const char* name, T fn) {
  auto result = reinterpret_cast<T>(records::checked(name, reinterpret_cast<PFN_xrVoidFunction>(fn)));
  assert(result != fn);
  return result;
}
}  // namespace

int main() {
  records::start(XrInstanceCreateInfo{XR_TYPE_INSTANCE_CREATE_INFO});
  auto get_path = wrap("xrStringToPath", path);
  auto make_space = wrap("xrCreateActionSpace", create);
  auto one = wrap("xrLocateSpace", locate);
  auto batch = wrap("xrLocateSpacesKHR", many);
  XrSpace spaces[2]{};
  for (int i = 0; i < 2; ++i) {
    XrActionSpaceCreateInfo action{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    assert(get_path({}, i ? "/user/hand/right" : "/user/hand/left", &action.subactionPath) == XR_SUCCESS);
    assert(make_space({}, &action, spaces + i) == XR_SUCCESS);
  }
  XrSpaceLocation out{XR_TYPE_SPACE_LOCATION};
  auto base = reinterpret_cast<XrSpace>(3);
  outcome = XR_ERROR_VALIDATION_FAILURE;
  for (int i = 0; i < 4; ++i) assert(one(spaces[0], base, 0, &out) == outcome);
  assert(one({}, {}, 0, nullptr) == outcome);
  assert(debug_input::tracked_sides == 0);
  outcome = XR_SUCCESS;
  flags = tracked & ~XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
  assert(one(spaces[0], base, 10, &out) == XR_SUCCESS && debug_input::tracked_sides == 0);
  flags = tracked;
  debug_input::enabled = true;
  assert(one(spaces[0], base, 10, &out) == XR_SUCCESS && debug_input::tracked_sides == 0);
  debug_input::enabled = false;
  assert(one(spaces[0], base, 10, &out) == XR_SUCCESS && debug_input::tracked_sides == 1);
  XrSpacesLocateInfo info{XR_TYPE_SPACES_LOCATE_INFO, nullptr, base, 10, 1, spaces + 1};
  XrSpaceLocationData data{};
  XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS, nullptr, 1, &data};
  assert(batch({}, &info, &locations) == XR_SUCCESS && debug_input::tracked_sides == 3);
  auto query = wrap("xrGetActionStateBoolean", button);
  auto destroy = wrap("xrDestroySession", end_session);
  auto session = reinterpret_cast<XrSession>(10);
  XrActionStateGetInfo info_button{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, reinterpret_cast<XrAction>(11), 1};
  XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
  state.changedSinceLastSync = state.isActive = XR_TRUE;
  auto change = [&](XrPath path, XrBool32 down, XrTime time) {
    info_button.subactionPath = path;
    state.currentState = down;
    state.lastChangeTime = time;
    assert(query(session, &info_button, &state) == XR_SUCCESS);
  };
  change(0, XR_TRUE, 1);
  change(1, XR_TRUE, 2);
  change(2, XR_FALSE, 3);
  change(1, XR_FALSE, 2);
  change(1, XR_TRUE, 4);
  state.isActive = XR_FALSE;
  change(1, XR_FALSE, 5);
  state.isActive = XR_TRUE;
  change(1, XR_TRUE, 6);
  assert(destroy(session) == XR_SUCCESS && debug_input::presses.empty());
  change(1, XR_FALSE, 7);
  debug_input::enabled = true;
  change(2, XR_TRUE, 8);
  debug_input::enabled = false;
  change(2, XR_FALSE, 9);
  assert(debug_input::released_sides == 0);
  change(1, XR_TRUE, 10);
  change(2, XR_TRUE, 10);
  change(1, XR_FALSE, 11);
  assert(debug_input::released_sides == 1);
  change(2, XR_FALSE, 12);
  assert(debug_input::released_sides == 3);
  records::summary(true);
  assert(debug_input::released_sides == 0 && debug_input::presses.empty());
  assert(debug_input::tracked_sides == 0 && debug_input::spaces.empty() && debug_input::hands.empty());
  std::puts("PASS validation, untracked, debug exclusion, individual and batch tracking, button pairs, reset");
}
