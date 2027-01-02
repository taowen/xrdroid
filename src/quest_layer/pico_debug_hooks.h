// SPDX-License-Identifier: GPL-3.0-or-later
// Optional arm64 OpenXR input observation and simulation wrapper thunks.
#pragma once

#include "quest_layer/debug_input.h"

#include <atomic>
#include <string_view>
#include <type_traits>

namespace venture::quest_layer::dbg {

inline std::atomic<PFN_xrStringToPath> s2p{nullptr};
inline std::atomic<PFN_xrCreateAction> mk_act{nullptr};
inline std::atomic<PFN_xrDestroyAction> rm_act{nullptr};
inline std::atomic<PFN_xrCreateActionSpace> mk_spc{nullptr};
inline std::atomic<PFN_xrCreateReferenceSpace> mk_ref{nullptr};
inline std::atomic<PFN_xrDestroySpace> rm_spc{nullptr};
inline std::atomic<PFN_xrSyncActions> sync{nullptr};
inline std::atomic<PFN_xrGetActionStateBoolean> get_bool{nullptr};
inline std::atomic<PFN_xrGetActionStateFloat> get_flt{nullptr};
inline std::atomic<PFN_xrGetActionStateVector2f> get_vec2{nullptr};
inline std::atomic<PFN_xrGetActionStatePose> get_pose{nullptr};
inline std::atomic<PFN_xrLocateSpace> loc_spc{nullptr};
inline std::atomic<PFN_xrLocateSpaces> loc_many{nullptr};
inline std::atomic<PFN_xrLocateSpacesKHR> loc_many_khr{nullptr};

inline XRAPI_ATTR XrResult XRAPI_CALL w_s2p(XrInstance inst, const char* path, XrPath* out) {
  auto fn = s2p.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(inst, path, out);
  if (XR_SUCCEEDED(r) && path && out) debug_input::apply(inst, path, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_mk_act(XrActionSet set, const XrActionCreateInfo* info, XrAction* out) {
  auto fn = mk_act.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(set, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(set, info, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_rm_act(XrAction action) {
  auto fn = rm_act.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(action);
  if (XR_SUCCEEDED(r)) debug_input::apply(action);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_mk_spc(XrSession sess, const XrActionSpaceCreateInfo* info, XrSpace* out) {
  auto fn = mk_spc.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_mk_ref(XrSession sess, const XrReferenceSpaceCreateInfo* info, XrSpace* out) {
  auto fn = mk_ref.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_rm_spc(XrSpace space) {
  auto fn = rm_spc.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(space);
  if (XR_SUCCEEDED(r)) debug_input::apply(space);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_sync(XrSession sess, const XrActionsSyncInfo* info) {
  auto fn = sync.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (info) debug_input::apply(sess, info);
  return fn(sess, info);
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_get_bool(XrSession sess, const XrActionStateGetInfo* info,
                                                 XrActionStateBoolean* out) {
  auto fn = get_bool.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) {
    debug_input::observe(r, sess, info, out);
    debug_input::apply(sess, info, out);
  }
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_get_flt(XrSession sess, const XrActionStateGetInfo* info,
                                                XrActionStateFloat* out) {
  auto fn = get_flt.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_get_vec2(XrSession sess, const XrActionStateGetInfo* info,
                                                 XrActionStateVector2f* out) {
  auto fn = get_vec2.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_get_pose(XrSession sess, const XrActionStateGetInfo* info,
                                                 XrActionStatePose* out) {
  auto fn = get_pose.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_loc_spc(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out) {
  auto fn = loc_spc.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(space, base, time, out);
  debug_input::observe(r, space, base, time, out);
  if (XR_SUCCEEDED(r) && out) debug_input::apply(space, base, time, out, fn);
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_loc_many(XrSession sess, const XrSpacesLocateInfo* info,
                                                 XrSpaceLocations* out) {
  auto fn = loc_many.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (info && out) debug_input::observe(r, sess, info, out);
  if (XR_SUCCEEDED(r) && info && out)
    debug_input::apply(sess, info, out, loc_spc.load(std::memory_order_acquire));
  return r;
}

inline XRAPI_ATTR XrResult XRAPI_CALL w_loc_many_khr(XrSession sess, const XrSpacesLocateInfo* info,
                                                     XrSpaceLocations* out) {
  auto fn = loc_many_khr.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (info && out) debug_input::observe(r, sess, info, out);
  if (XR_SUCCEEDED(r) && info && out)
    debug_input::apply(sess, info, out, loc_spc.load(std::memory_order_acquire));
  return r;
}

inline PFN_xrVoidFunction wrap(std::string_view name, PFN_xrVoidFunction target) {
  const auto store = [&](auto& slot, auto wrapper) {
    slot.store(reinterpret_cast<std::remove_reference_t<decltype(slot.load())>>(target),
               std::memory_order_release);
    return reinterpret_cast<PFN_xrVoidFunction>(wrapper);
  };
  if (name == "xrStringToPath") return store(s2p, &w_s2p);
  if (name == "xrCreateAction") return store(mk_act, &w_mk_act);
  if (name == "xrDestroyAction") return store(rm_act, &w_rm_act);
  if (name == "xrCreateActionSpace") return store(mk_spc, &w_mk_spc);
  if (name == "xrCreateReferenceSpace") return store(mk_ref, &w_mk_ref);
  if (name == "xrDestroySpace") return store(rm_spc, &w_rm_spc);
  if (name == "xrSyncActions") return store(sync, &w_sync);
  if (name == "xrGetActionStateBoolean") return store(get_bool, &w_get_bool);
  if (name == "xrGetActionStateFloat") return store(get_flt, &w_get_flt);
  if (name == "xrGetActionStateVector2f") return store(get_vec2, &w_get_vec2);
  if (name == "xrGetActionStatePose") return store(get_pose, &w_get_pose);
  if (name == "xrLocateSpace") return store(loc_spc, &w_loc_spc);
  if (name == "xrLocateSpaces") return store(loc_many, &w_loc_many);
  if (name == "xrLocateSpacesKHR") return store(loc_many_khr, &w_loc_many_khr);
  return target;
}

}  // namespace venture::quest_layer::dbg
