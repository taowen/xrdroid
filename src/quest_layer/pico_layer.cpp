// SPDX-License-Identifier: GPL-3.0-or-later
// Lean PICO Space Pro OpenXR 1.1 compatibility layer: instance/session lifecycle,
// Android Activity binding, extension negotiation, identity shims, refresh/perf
// caching, and optional arm64 debug input hooks.
#include "quest_layer/pico_layer.h"

#include "common/android/pico_hands.h"
#include "common/android/pico_surface.h"
#include "common/android/xr_startup.h"
#include "common/json.h"
#include "common/paths.h"
#include "quest_layer/unity_pause_bridge.h"
#include "runtime/xr/performance_metrics.h"
#ifdef VENTURE_DEBUG_INPUT
#include "quest_layer/debug_input.h"
#endif

#include <dlfcn.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <shared_mutex>

namespace venture::quest_layer {
namespace {

struct Extension {
  const char* name;
  std::uint32_t version;
};

constexpr Extension kEmulated[] = {
#include "quest_layer/extensions.inc"
};

using ExtensionSet = std::set<std::string, std::less<>>;

std::shared_mutex registry_mutex;
std::unordered_map<XrInstance, std::shared_ptr<Instance>> instances;
std::unordered_map<XrSession, std::shared_ptr<Session>> sessions;
std::shared_ptr<Instance> newest;
std::atomic<PFN_xrGetInstanceProcAddr> global_next{nullptr};

bool has_ext(const XrInstanceCreateInfo& info, std::string_view name) {
  for (std::uint32_t i = 0; i < info.enabledExtensionCount; ++i)
    if (info.enabledExtensionNames[i] == name) return true;
  return false;
}

bool is_emulated_ext(std::string_view name) {
  for (const auto& e : kEmulated)
    if (e.name == name) return true;
  return false;
}

ExtensionSet runtime_extensions(PFN_xrGetInstanceProcAddr next) {
  ExtensionSet out;
  const auto list = resolve<PFN_xrEnumerateInstanceExtensionProperties>(
      next, XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties");
  std::uint32_t count = 0;
  if (!list || XR_FAILED(list(nullptr, 0, &count, nullptr)) || !count) return out;
  std::vector<XrExtensionProperties> props(count, {XR_TYPE_EXTENSION_PROPERTIES});
  if (XR_FAILED(list(nullptr, count, &count, props.data()))) return out;
  for (std::uint32_t i = 0; i < count; ++i) out.emplace(props[i].extensionName);
  return out;
}

std::string joined(const auto& names) {
  std::string out;
  for (const auto& n : names) {
    if (!out.empty()) out += ", ";
    out += n;
  }
  return out.empty() ? "none" : out;
}

std::string rate_text(float rate) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2f Hz", rate);
  return buf;
}

void load_headset_identity(Instance& state) {
  const char* obb = std::getenv("VENTURE_GAME_OBB_DIR");
  if (!obb || !*obb) return;
  const auto file = std::filesystem::path(obb) / "venture-settings.json";
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) return;
  try {
    const auto settings = parse_json(paths::read(file, 256 * 1024));
    if (const auto* selected = named_device_identity(str(settings, "headset")))
      state.device = selected;
    pico_log::write("Game settings loaded for " + std::string(state.device->manifest_name));
  } catch (...) {
    pico_log::write("Could not read venture-settings.json, using default Quest identity");
  }
}

xr::LayerBudget query_layer_budget(const Instance& instance, XrSystemId system) {
  PFN_xrEnumerateViewConfigurationViews views = nullptr;
  PFN_xrGetSystemProperties props_fn = nullptr;
  if (!resolve(instance.next, instance.handle, "xrEnumerateViewConfigurationViews", views) ||
      !resolve(instance.next, instance.handle, "xrGetSystemProperties", props_fn))
    return {};
  XrViewConfigurationView stereo[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES};
  std::uint32_t count = 0;
  if (XR_FAILED(views(instance.handle, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, stereo)) ||
      count != 2 || XR_FAILED(props_fn(instance.handle, system, &props)))
    return {};
  xr::LayerBudget budget{};
  for (const auto& v : stereo) {
    budget.width = std::max(budget.width, v.recommendedImageRectWidth);
    budget.height = std::max(budget.height, v.recommendedImageRectHeight);
  }
  budget.max_width = props.graphicsProperties.maxSwapchainImageWidth;
  budget.max_height = props.graphicsProperties.maxSwapchainImageHeight;
  return budget;
}

XrResult ensure_metric_paths(Instance& instance) {
  std::lock_guard lock(instance.metric_mutex);
  if (!instance.metric_paths.empty()) return XR_SUCCESS;
  PFN_xrStringToPath str_to_path = nullptr;
  if (!resolve(instance.next, instance.handle, "xrStringToPath", str_to_path))
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  std::vector<XrPath> out;
  out.reserve(std::size(xr::kPerformanceCounters));
  for (const char* name : xr::kPerformanceCounters) {
    XrPath p = XR_NULL_PATH;
    if (const auto r = str_to_path(instance.handle, name, &p); XR_FAILED(r)) return r;
    out.push_back(p);
  }
  instance.metric_paths = std::move(out);
  return XR_SUCCESS;
}

void forget_session_state(XrSession session, const Instance& instance) {
  hands::forget(session);
  if (instance.hand_tracking.actions) instance.hand_tracking.actions->forget(session);
  frame_forget_session(session);
}

#ifdef VENTURE_DEBUG_INPUT
namespace dbg {
std::atomic<PFN_xrStringToPath> s2p{nullptr};
std::atomic<PFN_xrCreateAction> mk_act{nullptr};
std::atomic<PFN_xrDestroyAction> rm_act{nullptr};
std::atomic<PFN_xrCreateActionSpace> mk_spc{nullptr};
std::atomic<PFN_xrDestroySpace> rm_spc{nullptr};
std::atomic<PFN_xrSyncActions> sync{nullptr};
std::atomic<PFN_xrGetActionStateBoolean> get_bool{nullptr};
std::atomic<PFN_xrGetActionStateFloat> get_flt{nullptr};
std::atomic<PFN_xrGetActionStateVector2f> get_vec2{nullptr};
std::atomic<PFN_xrGetActionStatePose> get_pose{nullptr};
std::atomic<PFN_xrLocateSpace> loc_spc{nullptr};
std::atomic<PFN_xrLocateSpaces> loc_many{nullptr};
std::atomic<PFN_xrLocateSpacesKHR> loc_many_khr{nullptr};

XRAPI_ATTR XrResult XRAPI_CALL w_s2p(XrInstance inst, const char* path, XrPath* out) {
  auto fn = s2p.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(inst, path, out);
  if (XR_SUCCEEDED(r) && path && out) debug_input::apply(inst, path, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_mk_act(XrActionSet set, const XrActionCreateInfo* info, XrAction* out) {
  auto fn = mk_act.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(set, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(set, info, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_rm_act(XrAction action) {
  auto fn = rm_act.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(action);
  if (XR_SUCCEEDED(r)) debug_input::apply(action);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_mk_spc(XrSession sess, const XrActionSpaceCreateInfo* info, XrSpace* out) {
  auto fn = mk_spc.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_rm_spc(XrSpace space) {
  auto fn = rm_spc.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(space);
  if (XR_SUCCEEDED(r)) debug_input::apply(space);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_sync(XrSession sess, const XrActionsSyncInfo* info) {
  auto fn = sync.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (info) debug_input::apply(sess, info);
  return fn(sess, info);
}
XRAPI_ATTR XrResult XRAPI_CALL w_get_bool(XrSession sess, const XrActionStateGetInfo* info,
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
XRAPI_ATTR XrResult XRAPI_CALL w_get_flt(XrSession sess, const XrActionStateGetInfo* info,
                                         XrActionStateFloat* out) {
  auto fn = get_flt.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_get_vec2(XrSession sess, const XrActionStateGetInfo* info,
                                          XrActionStateVector2f* out) {
  auto fn = get_vec2.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_get_pose(XrSession sess, const XrActionStateGetInfo* info,
                                          XrActionStatePose* out) {
  auto fn = get_pose.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_loc_spc(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out) {
  auto fn = loc_spc.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(space, base, time, out);
  debug_input::observe(r, space, base, time, out);
  if (XR_SUCCEEDED(r) && out) debug_input::apply(space, base, time, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_loc_many(XrSession sess, const XrSpacesLocateInfo* info,
                                          XrSpaceLocations* out) {
  auto fn = loc_many.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (info && out) debug_input::observe(r, sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}
XRAPI_ATTR XrResult XRAPI_CALL w_loc_many_khr(XrSession sess, const XrSpacesLocateInfo* info,
                                              XrSpaceLocations* out) {
  auto fn = loc_many_khr.load(std::memory_order_acquire);
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto r = fn(sess, info, out);
  if (info && out) debug_input::observe(r, sess, info, out);
  if (XR_SUCCEEDED(r) && info && out) debug_input::apply(sess, info, out);
  return r;
}

PFN_xrVoidFunction wrap(std::string_view name, PFN_xrVoidFunction target) {
  const auto store = [&](auto& slot, auto wrapper) {
    slot.store(reinterpret_cast<std::remove_reference_t<decltype(slot.load())>>(target),
               std::memory_order_release);
    return reinterpret_cast<PFN_xrVoidFunction>(wrapper);
  };
  if (name == "xrStringToPath") return store(s2p, &w_s2p);
  if (name == "xrCreateAction") return store(mk_act, &w_mk_act);
  if (name == "xrDestroyAction") return store(rm_act, &w_rm_act);
  if (name == "xrCreateActionSpace") return store(mk_spc, &w_mk_spc);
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
}  // namespace dbg
#endif

// --- Identity & thin native/emulated extension handlers -------------------

XRAPI_ATTR XrResult XRAPI_CALL instance_properties(XrInstance handle, XrInstanceProperties* props) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetInstanceProperties>(instance->next, handle, "xrGetInstanceProperties");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(handle, props);
  if (XR_SUCCEEDED(result) && props) std::strcpy(props->runtimeName, "Oculus");
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL system_properties(XrInstance handle, XrSystemId system, XrSystemProperties* out) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetSystemProperties>(instance->next, handle, "xrGetSystemProperties");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(handle, system, out);
  if (XR_SUCCEEDED(result) && out) {
    const auto name = instance->device->system_name;
    out->vendorId = 0x2833;
    std::snprintf(out->systemName, sizeof(out->systemName), "%.*s", int(name.size()), name.data());
    for (auto* item = static_cast<XrBaseOutStructure*>(out->next); item; item = item->next) {
      if (item->type == XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META && instance->emulates("XR_META_headset_id")) {
        const auto& id = instance->device->headset_id;
        std::memcpy(reinterpret_cast<XrSystemHeadsetIdPropertiesMETA*>(item)->id.data, id.data(), id.size());
      } else if (item->type == XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META &&
                 instance->emulates("XR_META_boundary_visibility")) {
        reinterpret_cast<XrSystemBoundaryVisibilityPropertiesMETA*>(item)->supportsBoundaryVisibility = XR_TRUE;
      } else if (item->type == XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META &&
                 instance->emulates("XR_META_foveation_eye_tracked")) {
        reinterpret_cast<XrSystemFoveationEyeTrackedPropertiesMETA*>(item)->supportsFoveationEyeTracked = XR_FALSE;
      } else if (item->type == XR_TYPE_SYSTEM_EYE_TRACKING_PROPERTIES_FB &&
                 instance->emulates("XR_FB_eye_tracking_social")) {
        reinterpret_cast<XrSystemEyeTrackingPropertiesFB*>(item)->supportsEyeTracking = XR_FALSE;
      } else if (item->type == XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT &&
                 instance->emulates("XR_EXT_eye_gaze_interaction")) {
        reinterpret_cast<XrSystemEyeGazeInteractionPropertiesEXT*>(item)->supportsEyeGazeInteraction = XR_FALSE;
      }
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL set_performance_level(XrSession session, XrPerfSettingsDomainEXT domain,
                                                     XrPerfSettingsLevelEXT level) {
  auto state = find_session_state(session);
  if (!state) return XR_ERROR_HANDLE_INVALID;
  const auto fn = state->instance->set_perf_level;
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT &&
      state->cpu_perf_level.load(std::memory_order_relaxed) == int(level))
    return XR_SUCCESS;
  if (domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT &&
      state->gpu_perf_level.load(std::memory_order_relaxed) == int(level))
    return XR_SUCCESS;
  const auto res = fn(session, domain, level);
  if (XR_SUCCEEDED(res)) {
    if (domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT) state->cpu_perf_level.store(int(level), std::memory_order_relaxed);
    else if (domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT) state->gpu_perf_level.store(int(level), std::memory_order_relaxed);
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL get_refresh_rate(XrSession session, float* rate) {
  if (!rate) return XR_ERROR_VALIDATION_FAILURE;
  auto state = find_session_state(session);
  if (!state) return XR_ERROR_HANDLE_INVALID;
  const float cached = state->cached_refresh_rate.load(std::memory_order_relaxed);
  if (cached > 0.0f) {
    *rate = cached;
    return XR_SUCCESS;
  }
  const auto fn = state->instance->get_refresh_rate;
  if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto res = fn(session, rate);
  if (XR_SUCCEEDED(res) && *rate > 0.0f)
    state->cached_refresh_rate.store(*rate, std::memory_order_relaxed);
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL request_refresh_rate(XrSession session, float rate) {
  auto state = find_session_state(session);
  if (!state) return XR_ERROR_HANDLE_INVALID;
  const auto& instance = state->instance;
  if (!instance->request_refresh_rate) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = instance->request_refresh_rate(session, rate);
  if (XR_SUCCEEDED(result)) {
    state->cached_refresh_rate.store(0.0f, std::memory_order_relaxed);
    return result;
  }
  if ((result != XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB && result != XR_ERROR_FEATURE_UNSUPPORTED) ||
      !instance->enumerate_refresh_rates)
    return result;
  std::uint32_t count = 0;
  if (XR_FAILED(instance->enumerate_refresh_rates(session, 0, &count, nullptr)) || !count) return result;
  std::vector<float> listed(count);
  if (XR_FAILED(instance->enumerate_refresh_rates(session, count, &count, listed.data()))) return result;
  if (std::ranges::none_of(listed, [&](float v) { return std::fabs(v - rate) < 0.5f; })) return result;
  instance->refresh_fallbacks.fetch_add(1, std::memory_order_relaxed);
  pico_log::write("shim: xrRequestDisplayRefreshRateFB(" + rate_text(rate) +
                  "): runtime listed rate but returned " + pico_log::result_name(result) +
                  "; keeping runtime rate");
  state->cached_refresh_rate.store(0.0f, std::memory_order_relaxed);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL poll_event(XrInstance handle, XrEventDataBuffer* out) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!out || out->type != XR_TYPE_EVENT_DATA_BUFFER) return XR_ERROR_VALIDATION_FAILURE;
  const auto result = instance->poll(handle, out);
  if (result == XR_SUCCESS && out->type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) {
    const float next_rate =
        reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB*>(out)->toDisplayRefreshRate;
    invalidate_refresh_rate(instance.get(), next_rate);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL get_foveation_eye_tracked_state(XrSession session,
                                                               XrFoveationEyeTrackedStateMETA* state) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_foveation_eye_tracked")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!state || state->type != XR_TYPE_FOVEATION_EYE_TRACKED_STATE_META) return XR_ERROR_VALIDATION_FAILURE;
  state->foveationCenter[0] = {0.0f, 0.0f};
  state->foveationCenter[1] = {0.0f, 0.0f};
  state->flags = 0;
  PICO_LOG_ONCE("shim: eye-tracked foveation unavailable without EYE_TRACKING permission");
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL create_eye_tracker(XrSession session, const XrEyeTrackerCreateInfoFB* info,
                                                  XrEyeTrackerFB* tracker) {
  auto instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_FB_eye_tracking_social")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!info || info->type != XR_TYPE_EYE_TRACKER_CREATE_INFO_FB || !tracker) return XR_ERROR_VALIDATION_FAILURE;
  PICO_LOG_ONCE("shim: social eye tracking unavailable without EYE_TRACKING permission");
  return XR_ERROR_FEATURE_UNSUPPORTED;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_eye_tracker(XrEyeTrackerFB) { return XR_ERROR_HANDLE_INVALID; }

XRAPI_ATTR XrResult XRAPI_CALL get_eye_gazes(XrEyeTrackerFB, const XrEyeGazesInfoFB*, XrEyeGazesFB*) {
  return XR_ERROR_HANDLE_INVALID;
}

XRAPI_ATTR XrResult XRAPI_CALL list_metric_paths(XrInstance handle, std::uint32_t capacity,
                                                 std::uint32_t* count, XrPath* paths) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!count || (capacity && !paths)) return XR_ERROR_VALIDATION_FAILURE;
  if (const auto r = ensure_metric_paths(*instance); XR_FAILED(r)) return r;
  return enumerate(capacity, count, paths, instance->metric_paths);
}

XRAPI_ATTR XrResult XRAPI_CALL set_metrics(XrSession session, const XrPerformanceMetricsStateMETA* state) {
  auto s = find_session_state(session);
  if (!s) return XR_ERROR_HANDLE_INVALID;
  if (!state || state->type != XR_TYPE_PERFORMANCE_METRICS_STATE_META ||
      (state->enabled != XR_FALSE && state->enabled != XR_TRUE))
    return XR_ERROR_VALIDATION_FAILURE;
  s->collecting_metrics.store(state->enabled == XR_TRUE, std::memory_order_relaxed);
  PICO_LOG_ONCE("shim: using performance metrics fallback, no host samples");
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL get_metrics(XrSession session, XrPerformanceMetricsStateMETA* state) {
  auto s = find_session_state(session);
  if (!s) return XR_ERROR_HANDLE_INVALID;
  if (!state || state->type != XR_TYPE_PERFORMANCE_METRICS_STATE_META) return XR_ERROR_VALIDATION_FAILURE;
  state->enabled = s->collecting_metrics.load(std::memory_order_relaxed) ? XR_TRUE : XR_FALSE;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL query_metric(XrSession session, XrPath path, XrPerformanceMetricsCounterMETA* out) {
  auto s = find_session_state(session);
  if (!s) return XR_ERROR_HANDLE_INVALID;
  if (!out || out->type != XR_TYPE_PERFORMANCE_METRICS_COUNTER_META) return XR_ERROR_VALIDATION_FAILURE;
  if (!s->collecting_metrics.load(std::memory_order_relaxed)) return XR_ERROR_VALIDATION_FAILURE;
  if (const auto r = ensure_metric_paths(*s->instance); XR_FAILED(r)) return r;
  if (std::ranges::find(s->instance->metric_paths, path) == s->instance->metric_paths.end())
    return XR_ERROR_PATH_UNSUPPORTED;
  xr::unavailable_counter(*out);
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL request_boundary_visibility(XrSession session, XrBoundaryVisibilityMETA visibility) {
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  if (visibility == XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) return XR_SUCCESS;
  if (visibility == XR_BOUNDARY_VISIBILITY_SUPPRESSED_META)
    return XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META;
  return XR_ERROR_VALIDATION_FAILURE;
}

// --- Instance & session lifecycle -----------------------------------------

XRAPI_ATTR XrResult XRAPI_CALL create_session(XrInstance handle, const XrSessionCreateInfo* info, XrSession* session) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->create_session(handle, info, session);
  if (XR_SUCCEEDED(result) && session) {
    static std::atomic<std::uint32_t> next_id{0};
    pico_log::write("session created");
    const auto views = info ? query_pico_views(instance->next, handle, *info) : PicoViews{};
    instance->parallel_views.store(views.gles, std::memory_order_release);
    instance->stereo_target_created.store(false, std::memory_order_relaxed);
    if (info && instance->emulates("XR_META_recommended_layer_resolution")) {
      instance->budget = query_layer_budget(*instance, info->systemId);
      instance->predicted_time.store(0, std::memory_order_relaxed);
    }
    auto state = std::make_shared<Session>();
    state->instance = instance;
    state->views = views;
    state->id = next_id.fetch_add(1, std::memory_order_relaxed) + 1;
    std::unique_lock lock(registry_mutex);
    sessions[*session] = std::move(state);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_session(XrSession session) {
  auto state = find_session_state(session);
  if (!state) return XR_ERROR_HANDLE_INVALID;
  const auto result = state->instance->destroy_session(session);
  if (XR_SUCCEEDED(result)) {
    state->instance->haptics.forget(session);
#ifdef VENTURE_DEBUG_INPUT
    debug_input::apply(session);
#endif
    {
      std::unique_lock lock(registry_mutex);
      sessions.erase(session);
    }
    forget_session_state(session, *state->instance);
    state->stats.finish(state->id);
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_instance(XrInstance handle) {
  std::shared_ptr<Instance> owned;
  std::vector<std::shared_ptr<Session>> doomed;
  bool last = false;
  {
    std::unique_lock lock(registry_mutex);
    const auto it = instances.find(handle);
    if (it == instances.end()) return XR_ERROR_HANDLE_INVALID;
    owned = std::move(it->second);
    instances.erase(it);
    for (auto sit = sessions.begin(); sit != sessions.end();) {
      if (sit->second->instance.get() == owned.get()) {
        doomed.push_back(sit->second);
        forget_session_state(sit->first, *owned);
        sit = sessions.erase(sit);
      } else {
        ++sit;
      }
    }
    if (newest == owned) newest = instances.empty() ? nullptr : instances.begin()->second;
    last = instances.empty();
  }
  for (const auto& s : doomed) s->stats.finish(s->id);
  const auto result = owned->destroy_instance(handle);
#ifdef VENTURE_DEBUG_INPUT
  if (last) debug_input::reset();
#endif
  (void)last;
  pico_log::write("instance destroyed");
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL get_instance_proc_addr(XrInstance handle, const char* name, PFN_xrVoidFunction* out);

PFN_xrVoidFunction intercept(const Instance& instance, std::string_view name) {
  const auto fn = [](auto p) { return reinterpret_cast<PFN_xrVoidFunction>(p); };
  struct Entry {
    std::string_view name;
    PFN_xrVoidFunction fn;
  };
  static const Entry kCore[] = {
      {"xrGetInstanceProcAddr", reinterpret_cast<PFN_xrVoidFunction>(&get_instance_proc_addr)},
      {"xrGetInstanceProperties", reinterpret_cast<PFN_xrVoidFunction>(&instance_properties)},
      {"xrGetSystemProperties", reinterpret_cast<PFN_xrVoidFunction>(&system_properties)},
      {"xrDestroyInstance", reinterpret_cast<PFN_xrVoidFunction>(&destroy_instance)},
      {"xrCreateSession", reinterpret_cast<PFN_xrVoidFunction>(&create_session)},
      {"xrDestroySession", reinterpret_cast<PFN_xrVoidFunction>(&destroy_session)},
      {"xrCreateSwapchain", reinterpret_cast<PFN_xrVoidFunction>(&create_swapchain)},
      {"xrWaitFrame", reinterpret_cast<PFN_xrVoidFunction>(&wait_frame)},
      {"xrEndFrame", reinterpret_cast<PFN_xrVoidFunction>(&end_frame)},
      {"xrCreateReferenceSpace", reinterpret_cast<PFN_xrVoidFunction>(&create_reference_space)},
      {"xrSuggestInteractionProfileBindings", reinterpret_cast<PFN_xrVoidFunction>(&suggest_bindings)},
      {"xrGetCurrentInteractionProfile", reinterpret_cast<PFN_xrVoidFunction>(&current_profile)},
  };
  for (const auto& e : kCore)
    if (e.name == name) return e.fn;

  if (instance.locate_views && name == "xrLocateViews") return fn(&locate_views);
  if (instance.destroy_space && name == "xrDestroySpace") return fn(&destroy_space);
  if (instance.destroy_swapchain && name == "xrDestroySwapchain") return fn(&destroy_swapchain);
  if (instance.create_surface && name == "xrCreateSwapchainAndroidSurfaceKHR") return fn(&create_surface);
  if (instance.pico_sampler) {
    if (name == "xrUpdateSwapchainFB") return fn(&update_swapchain);
    if (name == "xrGetSwapchainStateFB") return fn(&read_swapchain);
  }
  if (instance.create_passthrough_layer && instance.destroy_passthrough_layer && instance.set_style) {
    if (name == "xrCreatePassthroughLayerFB") return fn(&create_passthrough_layer);
    if (name == "xrDestroyPassthroughLayerFB") return fn(&destroy_passthrough_layer);
    if (name == "xrPassthroughLayerSetStyleFB") return fn(&set_passthrough_style);
  }
  if (instance.set_perf_level && name == "xrPerfSettingsSetPerformanceLevelEXT")
    return fn(&set_performance_level);
  if (instance.get_refresh_rate && name == "xrGetDisplayRefreshRateFB") return fn(&get_refresh_rate);
  if (instance.request_refresh_rate && name == "xrRequestDisplayRefreshRateFB") return fn(&request_refresh_rate);
  if (instance.poll && instance.get_refresh_rate && name == "xrPollEvent") return fn(&poll_event);
  if (instance.hand_tracking.active()) {
    if (instance.hand_tracking.actions) {
      if (name == "xrAttachSessionActionSets") return fn(&attach_action_sets);
      if (name == "xrSyncActions") return fn(&sync_actions);
    }
    if (name == "xrCreateHandTrackerEXT") return fn(&create_hand_tracker);
    if (name == "xrDestroyHandTrackerEXT") return fn(&hands::destroy);
    if (name == "xrLocateHandJointsEXT") return fn(&hands::locate);
    if (instance.hand_tracking.mesh && name == "xrGetHandMeshFB") return fn(&hands::mesh);
  }
  if (name == "xrGetDeviceSampleRateFB" && instance.haptics.pcm) return fn(&sample_rate);
  if (name == "xrApplyHapticFeedback" && instance.haptics.vibrate) return fn(&apply_haptics);
  if (name == "xrStopHapticFeedback" && instance.haptics.cancel) return fn(&stop_haptics);
  if (instance.emulates("XR_META_recommended_layer_resolution") && name == "xrGetRecommendedLayerResolutionMETA")
    return fn(&recommended_resolution);
  if (instance.emulates("XR_META_foveation_eye_tracked") && name == "xrGetFoveationEyeTrackedStateMETA")
    return fn(&get_foveation_eye_tracked_state);
  if (instance.emulates("XR_FB_eye_tracking_social")) {
    if (name == "xrCreateEyeTrackerFB") return fn(&create_eye_tracker);
    if (name == "xrDestroyEyeTrackerFB") return fn(&destroy_eye_tracker);
    if (name == "xrGetEyeGazesFB") return fn(&get_eye_gazes);
  }
  if (instance.emulates("XR_META_boundary_visibility") && name == "xrRequestBoundaryVisibilityMETA")
    return fn(&request_boundary_visibility);
  if (instance.emulates("XR_META_performance_metrics")) {
    if (name == "xrEnumeratePerformanceMetricsCounterPathsMETA") return fn(&list_metric_paths);
    if (name == "xrSetPerformanceMetricsStateMETA") return fn(&set_metrics);
    if (name == "xrGetPerformanceMetricsStateMETA") return fn(&get_metrics);
    if (name == "xrQueryPerformanceMetricsCounterMETA") return fn(&query_metric);
  }
  return nullptr;
}

XRAPI_ATTR XrResult XRAPI_CALL get_instance_proc_addr(XrInstance handle, const char* name, PFN_xrVoidFunction* out) {
  if (!name || !out) return XR_ERROR_VALIDATION_FAILURE;
  if (handle == XR_NULL_HANDLE) {
    const auto next = global_next.load(std::memory_order_acquire);
    return next ? next(handle, name, out) : XR_ERROR_FUNCTION_UNSUPPORTED;
  }
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  PFN_xrVoidFunction target = intercept(*instance, name);
  if (!target) {
    const auto r = instance->next(handle, name, out);
    if (XR_FAILED(r)) return r;
    target = *out;
  }
#ifdef VENTURE_DEBUG_INPUT
  target = dbg::wrap(name, target);
#endif
  *out = target;
  return XR_SUCCESS;
}

#ifdef __ANDROID__
JavaVM* game_looper_vm(const XrInstanceCreateInfo& info) {
  if (gettid() == getpid() || !android::xr_startup::pico_looper()) return nullptr;
  const auto* item = static_cast<const XrBaseInStructure*>(info.next);
  if (!item || item->type != XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR || item->next) return nullptr;
  const auto& app = *reinterpret_cast<const XrInstanceCreateInfoAndroidKHR*>(item);
  auto* vm = static_cast<JavaVM*>(app.applicationVM);
  auto activity = static_cast<jobject>(app.applicationActivity);
  if (!vm || !activity) return nullptr;
  JNIEnv* env = nullptr;
  const auto status = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (status == JNI_EDETACHED) {
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
  } else if (status != JNI_OK) return nullptr;
  const bool global = !env->ExceptionCheck() && env->GetObjectRefType(activity) == JNIGlobalRefType;
  if (status == JNI_EDETACHED) vm->DetachCurrentThread();
  return global ? vm : nullptr;
}

JavaVM* prepare_android_info(Instance& state, const XrInstanceCreateInfo& info,
                             const XrApiLayerCreateInfo& layer_info, const ExtensionSet& available,
                             std::vector<const char*>& names, XrInstanceCreateInfo& forwarded,
                             XrInstanceCreateInfoAndroidKHR& synth) {
  bool has_android_info = false;
  for (auto* item = static_cast<const XrBaseInStructure*>(info.next); item; item = item->next) {
    if (item->type != XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR) continue;
    has_android_info = true;
    const auto* android_info = reinterpret_cast<const XrInstanceCreateInfoAndroidKHR*>(item);
    if (auto* app_vm = static_cast<JavaVM*>(android_info->applicationVM)) {
      install_unity_pause_bridge(app_vm);
      if (static_cast<const XrBaseInStructure*>(info.next)->type == XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR) {
        if (jobject stub_ref = android_activity::find_stub(app_vm)) {
          state.android_vm = app_vm;
          state.android_activity_ref = stub_ref;
          synth = *android_info;
          synth.applicationActivity = stub_ref;
          forwarded.next = &synth;
          pico_log::write("shim: bound XrInstanceCreateInfoAndroidKHR to host StubActivity");
        }
      }
    }
    break;
  }
  const bool ext_listed = std::ranges::any_of(names, [](const char* n) {
    return std::string_view(n) == XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME;
  });
  if (!ext_listed && available.contains(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME)) {
    if (has_android_info) {
      names.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
    } else {
      using ContextFn = int (*)(void**, void**);
      void* vm_ptr = nullptr;
      void* ctx_ptr = nullptr;
      void* loader = dlopen("libopenxr_loader.so", RTLD_NOLOAD | RTLD_LOCAL);
      auto get_context = reinterpret_cast<ContextFn>(
          dlsym(loader ? loader : RTLD_DEFAULT, "venture_openxr_android_context"));
      const bool ok = get_context && get_context(&vm_ptr, &ctx_ptr) && vm_ptr && ctx_ptr;
      if (loader) dlclose(loader);
      if (ok) {
        auto* app_vm = static_cast<JavaVM*>(vm_ptr);
        install_unity_pause_bridge(app_vm);
        std::string act_class;
        jobject act_ref = android_activity::find_resumed(app_vm, act_class);
        if (act_ref) {
          state.android_vm = app_vm;
          state.android_activity_ref = act_ref;
          synth.applicationActivity = act_ref;
        } else {
          synth.applicationActivity = ctx_ptr;
          act_class = "Application";
        }
        synth.next = forwarded.next;
        synth.applicationVM = app_vm;
        forwarded.next = &synth;
        names.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
        pico_log::write("shim: supplied XrInstanceCreateInfoAndroidKHR (" + act_class +
                        ") for runtime validation");
      }
    }
  }
  return !layer_info.nextInfo->next && available.contains("XR_BD_controller_interaction") &&
                 has_ext(info, XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME)
             ? game_looper_vm(info)
             : nullptr;
}
#endif

XRAPI_ATTR XrResult XRAPI_CALL create_api_layer_instance(const XrInstanceCreateInfo* info,
                                                        const XrApiLayerCreateInfo* layer_info,
                                                        XrInstance* handle) {
  if (!info || !layer_info || !layer_info->nextInfo || !handle) return XR_ERROR_INITIALIZATION_FAILED;
  const auto log_folder = pico_log::start(*info);
#ifdef VENTURE_DEBUG_INPUT
  if (!log_folder.empty()) debug_input::configure(log_folder);
#else
  (void)log_folder;
#endif
  const auto* link = layer_info->nextInfo;
  auto state = std::make_shared<Instance>();
  load_headset_identity(*state);
  state->next = link->nextGetInstanceProcAddr;
  global_next.store(state->next, std::memory_order_release);
  const auto available = runtime_extensions(state->next);
  const auto has = [&](const char* ext) { return available.contains(ext); };
  const char* eye_env = std::getenv("VENTURE_PICO_EYE_TRACKING");
  const bool block_eye_tracking = eye_env && std::string_view(eye_env) == "0";
  const bool hand_joints = has_ext(*info, pico_hands::provider) && pico_hands::supported(has);

  std::vector<const char*> names;
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const std::string_view name = info->enabledExtensionNames[i];
    if (block_eye_tracking &&
        (name == "XR_META_foveation_eye_tracked" || name == "XR_FB_eye_tracking_social" ||
         name == "XR_EXT_eye_gaze_interaction")) {
      state->emulated.emplace(name);
      continue;
    }
    if (name == pico_surface::extension && has_ext(*info, pico_surface::provider) && pico_surface::supported(has)) {
      state->emulated.emplace(name);
      continue;
    }
    if (hand_joints && !available.contains(name) &&
        std::ranges::any_of(pico_hands::extensions, [&](auto e) { return name == e.name; })) {
      state->emulated.emplace(name);
      continue;
    }
    if (!available.contains(name) && is_emulated_ext(name)) state->emulated.emplace(name);
    else names.push_back(info->enabledExtensionNames[i]);
  }
  const auto enabled = [&](std::string_view ext) {
    return std::ranges::any_of(names, [&](const char* n) { return std::string_view(n) == ext; });
  };
  const auto enable_if_present = [&](const char* ext) {
    if (!available.contains(ext)) return false;
    if (!enabled(ext)) names.push_back(ext);
    return true;
  };
  state->has_pico_controller = enable_if_present("XR_BD_controller_interaction");
  state->has_palm_pose = enabled("XR_EXT_palm_pose");
  // Floor spaces and the clock the layer needs to emulate them when the
  // runtime has no local-floor support. Apps never request these themselves
  // (Quest's legacy spaces are private Oculus types), so the layer enables
  // them for the runtime instance when it can.
  (void)enable_if_present("XR_EXT_local_floor");
  (void)enable_if_present("XR_KHR_convert_timespec_time");
  const bool use_hand_actions = state->emulates(pico_hands::aim) && enable_if_present("XR_EXT_hand_interaction");
  state->runtime_space_warp = enabled("XR_FB_space_warp");
  state->runtime_foveation = enabled("XR_FB_foveation");

  XrApiLayerCreateInfo next_info = *layer_info;
  next_info.nextInfo = link->next;
  XrInstanceCreateInfo forwarded = *info;
#ifdef __ANDROID__
  XrInstanceCreateInfoAndroidKHR synth{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
  JavaVM* vm = prepare_android_info(*state, *info, *layer_info, available, names, forwarded, synth);
#endif
  forwarded.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  forwarded.enabledExtensionNames = names.data();

  XrResult result = XR_ERROR_INITIALIZATION_FAILED;
#ifdef __ANDROID__
  if (vm) {
    pico_log::write("shim: protected the Android game looper at OpenXR startup");
    const bool ok = android::xr_startup::on_fresh_thread(vm, [&] {
      result = link->nextCreateApiLayerInstance(&forwarded, &next_info, handle);
    });
    if (!ok) result = XR_ERROR_INITIALIZATION_FAILED;
  } else
#endif
  {
    result = link->nextCreateApiLayerInstance(&forwarded, &next_info, handle);
  }
  if (XR_FAILED(result)) {
    pico_log::write("instance creation failed: " + pico_log::result_name(result));
    return result;
  }

  state->handle = *handle;
  const auto next = state->next;
  resolve(next, *handle, "xrDestroyInstance", state->destroy_instance);
  resolve(next, *handle, "xrCreateSession", state->create_session);
  resolve(next, *handle, "xrDestroySession", state->destroy_session);
  resolve(next, *handle, "xrWaitFrame", state->wait_frame);
  resolve(next, *handle, "xrEndFrame", state->end_frame);
  resolve(next, *handle, "xrLocateViews", state->locate_views);
  resolve(next, *handle, "xrLocateSpace", state->locate_space);
  resolve(next, *handle, "xrCreateReferenceSpace", state->create_reference_space);
  resolve(next, *handle, "xrDestroySpace", state->destroy_space);
  resolve(next, *handle, "xrDestroySwapchain", state->destroy_swapchain);
  resolve(next, *handle, "xrPollEvent", state->poll);
  if (has_ext(*info, pico_surface::provider))
    resolve(next, *handle, "xrCreateSwapchainAndroidSurfaceKHR", state->create_surface);
  if (has_ext(*info, "XR_FB_passthrough")) {
    resolve(next, *handle, "xrCreatePassthroughLayerFB", state->create_passthrough_layer);
    resolve(next, *handle, "xrDestroyPassthroughLayerFB", state->destroy_passthrough_layer);
    resolve(next, *handle, "xrPassthroughLayerSetStyleFB", state->set_style);
  }
  const bool vulkan = available.contains("XR_FB_swapchain_update_state_vulkan") &&
                      (has_ext(*info, "XR_KHR_vulkan_enable") || has_ext(*info, "XR_KHR_vulkan_enable2"));
  if (vulkan && has_ext(*info, "XR_FB_swapchain_update_state")) {
    resolve(next, *handle, "xrUpdateSwapchainFB", state->update_chain);
    resolve(next, *handle, "xrGetSwapchainStateFB", state->read_chain);
    state->pico_sampler = state->update_chain && state->read_chain;
  }
  if (has_ext(*info, "XR_EXT_performance_settings"))
    resolve(next, *handle, "xrPerfSettingsSetPerformanceLevelEXT", state->set_perf_level);
  if (has_ext(*info, "XR_FB_display_refresh_rate")) {
    resolve(next, *handle, "xrEnumerateDisplayRefreshRatesFB", state->enumerate_refresh_rates);
    resolve(next, *handle, "xrGetDisplayRefreshRateFB", state->get_refresh_rate);
    resolve(next, *handle, "xrRequestDisplayRefreshRateFB", state->request_refresh_rate);
  }
  auto& hand = state->hand_tracking;
  hand.aim = state->emulates(pico_hands::aim);
  hand.mesh = state->emulates(pico_hands::mesh);
  hand.capsules = state->emulates(pico_hands::capsules);
  if (hand.active()) {
    resolve(next, *handle, "xrCreateHandTrackerEXT", hand.create);
    resolve(next, *handle, "xrDestroyHandTrackerEXT", hand.destroy);
    resolve(next, *handle, "xrLocateHandJointsEXT", hand.locate);
  }
  if (use_hand_actions) hand.actions = hands::Actions::prepare(*handle, next);
  state->haptics.pcm = state->emulates("XR_FB_haptic_pcm");
  state->haptics.envelope = state->emulates("XR_FB_haptic_amplitude_envelope");
  if (state->haptics.pcm || state->haptics.envelope) {
    resolve(next, *handle, "xrApplyHapticFeedback", state->haptics.vibrate);
    resolve(next, *handle, "xrStopHapticFeedback", state->haptics.cancel);
  }
  if (!state->destroy_instance || !state->create_session || !state->destroy_session ||
      !state->wait_frame || !state->end_frame || !state->create_reference_space ||
      !state->locate_space || (hand.active() && (!hand.create || !hand.destroy || !hand.locate))) {
    if (state->destroy_instance) state->destroy_instance(*handle);
    pico_log::write("instance creation failed: runtime lacks required core function");
    return XR_ERROR_INITIALIZATION_FAILED;
  }

  pico_log::write("created PICO Space Pro layer; answered here: " + joined(state->emulated));
  std::unique_lock lock(registry_mutex);
  newest = state;
  instances[*handle] = std::move(state);
  return XR_SUCCESS;
}

}  // namespace

std::shared_ptr<Instance> find_instance(XrInstance handle) {
  std::shared_lock lock(registry_mutex);
  const auto it = instances.find(handle);
  return it == instances.end() ? nullptr : it->second;
}

std::shared_ptr<Session> find_session_state(XrSession handle) {
  std::shared_lock lock(registry_mutex);
  const auto it = sessions.find(handle);
  return it == sessions.end() ? nullptr : it->second;
}

std::shared_ptr<Instance> find_session(XrSession handle) {
  auto s = find_session_state(handle);
  return s ? s->instance : nullptr;
}

void invalidate_refresh_rate(const Instance* instance, float rate) {
  const float cached = rate > 0.0f ? rate : 0.0f;
  std::shared_lock lock(registry_mutex);
  for (auto& [_, s] : sessions) {
    if (s->instance.get() == instance) s->cached_refresh_rate.store(cached, std::memory_order_relaxed);
  }
}

PFN_xrDestroySpace current_destroy_space() {
  std::shared_lock lock(registry_mutex);
  return newest ? newest->destroy_space : nullptr;
}

}  // namespace venture::quest_layer

// --- Exported OpenXR API layer entry points -------------------------------

extern "C" __attribute__((visibility("default"))) XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(
    const XrNegotiateLoaderInfo* loader, const char*, XrNegotiateApiLayerRequest* request) {
  if (!loader || !request || loader->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
      loader->structVersion != XR_LOADER_INFO_STRUCT_VERSION || loader->structSize != sizeof(XrNegotiateLoaderInfo) ||
      request->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
      request->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
      request->structSize != sizeof(XrNegotiateApiLayerRequest) ||
      loader->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
      loader->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION ||
      XR_VERSION_MAJOR(loader->minApiVersion) > 1 || XR_VERSION_MAJOR(loader->maxApiVersion) < 1)
    return XR_ERROR_INITIALIZATION_FAILED;
  request->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
  request->layerApiVersion = XR_API_VERSION_1_1;
  request->getInstanceProcAddr = &venture::quest_layer::get_instance_proc_addr;
  request->createApiLayerInstance = &venture::quest_layer::create_api_layer_instance;
  return XR_SUCCESS;
}

extern "C" __attribute__((visibility("default"))) std::size_t ventureQuestLayerReport(char* buffer,
                                                                                        std::size_t size) {
  std::string emulated;
  std::uint32_t fallbacks = 0;
  {
    std::shared_lock lock(venture::quest_layer::registry_mutex);
    if (venture::quest_layer::newest) {
      fallbacks = venture::quest_layer::newest->refresh_fallbacks.load(std::memory_order_relaxed);
      for (const auto& name : venture::quest_layer::newest->emulated) {
        if (!emulated.empty()) emulated += ',';
        emulated += name;
      }
    }
  }
  const auto text = "lowered=0;emulated=" + emulated + ";refresh_fallbacks=" + std::to_string(fallbacks);
  if (buffer && size) {
    const auto n = std::min(size - 1, text.size());
    std::memcpy(buffer, text.data(), n);
    buffer[n] = '\0';
  }
  return text.size();
}
