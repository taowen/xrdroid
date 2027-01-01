// SPDX-License-Identifier: GPL-3.0-or-later
// Identity, performance/refresh caching, eye-tracking permission gating,
// performance metrics, and boundary visibility handlers for PICO Space Pro.
#include "quest_layer/pico_layer.h"

#include "runtime/xr/performance_metrics.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace venture::quest_layer {
namespace {

std::string rate_text(float rate) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.2f Hz", rate);
  return buf;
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

}  // namespace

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

XRAPI_ATTR XrResult XRAPI_CALL enumerate_views(XrInstance handle, XrSystemId system, XrViewConfigurationType type,
                                               std::uint32_t capacity, std::uint32_t* count,
                                               XrViewConfigurationView* views) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto next = resolve<PFN_xrEnumerateViewConfigurationViews>(
      instance->next, handle, "xrEnumerateViewConfigurationViews");
  if (!next) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = next(handle, system, type, capacity, count, views);
  if (XR_SUCCEEDED(result) && views && count && *count > 0 && capacity >= *count &&
      (type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO || type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO)) {
    const auto host_w = views[0].recommendedImageRectWidth;
    const auto host_h = views[0].recommendedImageRectHeight;
    for (std::uint32_t i = 0; i < *count; ++i) {
      const auto size = xr::override_view_size(instance->display, views[i]);
      if (size.width > 0 && size.height > 0) {
        views[i].recommendedImageRectWidth = std::uint32_t(size.width);
        views[i].recommendedImageRectHeight = std::uint32_t(size.height);
      }
    }
    char msg[128];
    std::snprintf(msg, sizeof(msg), "shim: overrode recommended eye resolution to %ux%u (from %ux%u)",
                  views[0].recommendedImageRectWidth, views[0].recommendedImageRectHeight, host_w, host_h);
    PICO_LOG_ONCE(std::string(msg));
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
  } else if (result == XR_SUCCESS && out->type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
    instance->profile_generation.fetch_add(1, std::memory_order_release);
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

}  // namespace venture::quest_layer
