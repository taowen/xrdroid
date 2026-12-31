// SPDX-License-Identifier: GPL-3.0-or-later
// Refresh rate, color space, performance, metrics, properties, and event handlers.
// Split out of src/quest_layer/layer.cpp.
#include "quest_layer/layer_state.h"

#include "runtime/xr/performance_metrics.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace venture::quest_layer::detail {
namespace {

XrResult metric_paths(Instance& instance) {
  std::lock_guard lock(instance.metric_mutex);
  if (!instance.metric_paths.empty()) return XR_SUCCESS;
  const auto path = resolve<PFN_xrStringToPath>(instance.next, instance.handle, "xrStringToPath");
  if (!path) return XR_ERROR_FUNCTION_UNSUPPORTED;
  std::vector<XrPath> values;
  values.reserve(std::size(xr::kPerformanceCounters));
  for (const auto* name : xr::kPerformanceCounters) {
    XrPath value{};
    const auto result = path(instance.handle, name, &value);
    if (XR_FAILED(result)) return result;
    values.push_back(value);
  }
  instance.metric_paths = std::move(values);
  return XR_SUCCESS;
}

}  // namespace

XRAPI_ATTR XrResult XRAPI_CALL enumerate_refresh_rates(XrSession session, std::uint32_t capacity,
                                                       std::uint32_t* count, float* rates) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const float rate = display_rate(*instance);
  VENTURE_QUEST_RECORD_ONCE("shim: refresh rates emulated; the game sees the display rate, " + rate_text(rate));
  return enumerate(capacity, count, rates, std::vector<float>{rate});
}

XRAPI_ATTR XrResult XRAPI_CALL get_refresh_rate(XrSession session, float* rate) {
  if (!rate) return XR_ERROR_VALIDATION_FAILURE;
  Instance* instance = nullptr;
  PFN_xrGetDisplayRefreshRateFB fn = nullptr;
  {
    std::lock_guard lock(mutex);
    const auto found = sessions.find(session);
    if (found == sessions.end()) return XR_ERROR_HANDLE_INVALID;
    instance = found->second.instance;
    if (!instance->emulates("XR_FB_display_refresh_rate")) {
      if (found->second.cached_refresh_rate > 0.0f) {
        *rate = found->second.cached_refresh_rate;
        return XR_SUCCESS;
      }
      fn = instance->get_refresh_rate;
    }
  }
  if (!fn) {
    if (instance->emulates("XR_FB_display_refresh_rate")) {
      *rate = display_rate(*instance);
      return XR_SUCCESS;
    }
    return XR_ERROR_FUNCTION_UNSUPPORTED;
  }
  const auto result = fn(session, rate);
  if (XR_SUCCEEDED(result) && *rate > 0.0f) {
    std::lock_guard lock(mutex);
    if (const auto found = sessions.find(session); found != sessions.end())
      found->second.cached_refresh_rate = *rate;
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL request_refresh_rate(XrSession session, float rate) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
#ifdef VENTURE_TEST_XR_FALLBACKS
  records::write("Test xrRequestDisplayRefreshRateFB rate=" + std::to_string(rate));
#endif
  if (!instance->runtime_refresh) {
    // Emulated: the one listed rate, or 0 (the runtime's choice).
    if (rate == 0.0f || std::fabs(rate - display_rate(*instance)) < 0.5f) return XR_SUCCESS;
    return XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
  }
  auto clear_cached_rate = [&] {
    std::lock_guard lock(mutex);
    if (const auto found = sessions.find(session); found != sessions.end())
      found->second.cached_refresh_rate = 0.0f;
  };
  if (instance->display.rate > 0 && XR_SUCCEEDED(instance->request_refresh_rate(session, instance->display.rate))) {
    clear_cached_rate();
    return XR_SUCCESS;
  }
  const auto result = instance->request_refresh_rate(session, rate);
  if (XR_SUCCEEDED(result)) {
    clear_cached_rate();
    return result;
  }
  if (result != XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB && result != XR_ERROR_FEATURE_UNSUPPORTED) return result;
  // The runtime lists the rate but will not switch to it: a Quest game treats
  // a listed rate as granted, so the request succeeds at the runtime's rate.
  std::uint32_t count = 0;
  if (XR_FAILED(instance->enumerate_refresh_rates(session, 0, &count, nullptr))) return result;
  std::vector<float> listed(count);
  if (XR_FAILED(instance->enumerate_refresh_rates(session, count, &count, listed.data()))) return result;
  if (std::ranges::none_of(listed, [&](float value) { return std::fabs(value - rate) < 0.5f; })) return result;
  instance->refresh_fallbacks.fetch_add(1, std::memory_order_relaxed);
  records::write("shim: xrRequestDisplayRefreshRateFB(" + rate_text(rate) + "): the runtime lists the rate but returned " +
                 records::result_name(result) + "; the request succeeds at the runtime's rate");
  clear_cached_rate();
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL enumerate_color_spaces(XrSession session, std::uint32_t capacity, std::uint32_t* count,
                                                      XrColorSpaceFB* spaces) {
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  // The runtime presents in the display's own color space.
  return enumerate(capacity, count, spaces, std::vector<XrColorSpaceFB>{XR_COLOR_SPACE_UNMANAGED_FB});
}

XRAPI_ATTR XrResult XRAPI_CALL set_color_space(XrSession session, XrColorSpaceFB space) {
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  // Quest games set the space they were mastered for and treat a refusal as
  // fatal; the display keeps its own space either way.
  if (space < XR_COLOR_SPACE_UNMANAGED_FB || space > XR_COLOR_SPACE_ADOBE_RGB_FB) return XR_ERROR_VALIDATION_FAILURE;
  VENTURE_QUEST_RECORD_ONCE("shim: xrSetColorSpaceFB(" + std::to_string(space) +
                            ") accepted; the display keeps its own color space");
  return XR_SUCCESS;
}

// Emulate when the host lacks the extension; on native hosts deduplicate
// repeated identical level hints so per-frame calls avoid redundant IPC.
XRAPI_ATTR XrResult XRAPI_CALL set_performance_level(XrSession session, XrPerfSettingsDomainEXT domain,
                                                     XrPerfSettingsLevelEXT level) {
  Instance* instance = nullptr;
  PFN_xrPerfSettingsSetPerformanceLevelEXT fn = nullptr;
  {
    std::lock_guard lock(mutex);
    const auto found = sessions.find(session);
    if (found == sessions.end()) return XR_ERROR_HANDLE_INVALID;
    instance = found->second.instance;
    if (!instance->emulates("XR_EXT_performance_settings")) {
      fn = instance->set_perf_level;
      if (!fn) return XR_ERROR_FUNCTION_UNSUPPORTED;
      if (domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT && found->second.cpu_perf_level == int(level))
        return XR_SUCCESS;
      if (domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT && found->second.gpu_perf_level == int(level))
        return XR_SUCCESS;
    }
  }
  if (!fn) {
    if (!xr::valid_performance_hint(domain, level)) return XR_ERROR_VALIDATION_FAILURE;
    VENTURE_QUEST_RECORD_ONCE(std::string("shim: performance hint accepted, runtime controls CPU and GPU levels"));
    return XR_SUCCESS;
  }
  const auto res = fn(session, domain, level);
  if (XR_SUCCEEDED(res)) {
    std::lock_guard lock(mutex);
    if (const auto found = sessions.find(session); found != sessions.end()) {
      if (domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT) found->second.cpu_perf_level = int(level);
      else if (domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT) found->second.gpu_perf_level = int(level);
    }
  }
  return res;
}

XRAPI_ATTR XrResult XRAPI_CALL get_foveation_eye_tracked_state(XrSession session,
                                                               XrFoveationEyeTrackedStateMETA* state) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_foveation_eye_tracked")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!state || state->type != XR_TYPE_FOVEATION_EYE_TRACKED_STATE_META) return XR_ERROR_VALIDATION_FAILURE;
  state->foveationCenter[0] = {0.0f, 0.0f};
  state->foveationCenter[1] = {0.0f, 0.0f};
  state->flags = 0;
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: eye-tracked foveation unavailable without EYE_TRACKING permission"));
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL list_metric_paths(XrInstance handle, std::uint32_t capacity,
                                                std::uint32_t* count, XrPath* paths) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!count || (capacity && !paths)) return XR_ERROR_VALIDATION_FAILURE;
  if (const auto result = metric_paths(*instance); XR_FAILED(result)) return result;
  return enumerate(capacity, count, paths, instance->metric_paths);
}

XRAPI_ATTR XrResult XRAPI_CALL set_metrics(XrSession session, const XrPerformanceMetricsStateMETA* state) {
  std::lock_guard lock(mutex);
  const auto it = sessions.find(session);
  if (it == sessions.end()) return XR_ERROR_HANDLE_INVALID;
  if (!it->second.instance->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!state || state->type != XR_TYPE_PERFORMANCE_METRICS_STATE_META ||
      (state->enabled != XR_FALSE && state->enabled != XR_TRUE)) return XR_ERROR_VALIDATION_FAILURE;
  if (state->enabled) collecting_metrics.insert(session);
  else collecting_metrics.erase(session);
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: using performance metrics fallback, no host samples"));
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL get_metrics(XrSession session, XrPerformanceMetricsStateMETA* state) {
  std::lock_guard lock(mutex);
  const auto it = sessions.find(session);
  if (it == sessions.end()) return XR_ERROR_HANDLE_INVALID;
  if (!it->second.instance->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!state || state->type != XR_TYPE_PERFORMANCE_METRICS_STATE_META) return XR_ERROR_VALIDATION_FAILURE;
  state->enabled = collecting_metrics.contains(session) ? XR_TRUE : XR_FALSE;
  return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL query_metric(XrSession session, XrPath path, XrPerformanceMetricsCounterMETA* out) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_performance_metrics")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!out || out->type != XR_TYPE_PERFORMANCE_METRICS_COUNTER_META) return XR_ERROR_VALIDATION_FAILURE;
  {
    std::lock_guard lock(mutex);
    if (!collecting_metrics.contains(session)) return XR_ERROR_VALIDATION_FAILURE;
  }
  if (const auto result = metric_paths(*instance); XR_FAILED(result)) return result;
  if (std::ranges::find(instance->metric_paths, path) == instance->metric_paths.end())
    return XR_ERROR_PATH_UNSUPPORTED;
  xr::unavailable_counter(*out);
  return XR_SUCCESS;
}

// A host without the visibility extension keeps sole control of its
// boundary. Match the desktop runtime and decline every suppression request.
XRAPI_ATTR XrResult XRAPI_CALL request_boundary_visibility(XrSession session, XrBoundaryVisibilityMETA visibility) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!instance->emulates("XR_META_boundary_visibility")) return XR_ERROR_FUNCTION_UNSUPPORTED;
  if (visibility == XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META) return XR_SUCCESS;
  if (visibility == XR_BOUNDARY_VISIBILITY_SUPPRESSED_META)
    return XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META;
  return XR_ERROR_VALIDATION_FAILURE;
}

XRAPI_ATTR XrResult XRAPI_CALL set_android_thread(XrSession session, std::int32_t, std::uint32_t) {
  // Thread hints for the runtime's scheduler; without the extension there is
  // nothing to tell it.
  if (!find_session(session)) return XR_ERROR_HANDLE_INVALID;
  VENTURE_QUEST_RECORD_ONCE(std::string("shim: xrSetAndroidApplicationThreadKHR accepted; the runtime takes no thread hints"));
  return XR_SUCCESS;
}

// Unity's Oculus XR Plugin can reject a runtime by name after successful
// instance creation. Give the guest the same compatibility identity as
// Venture's OpenXR HLE. Diagnostics below still query the host directly.
XRAPI_ATTR XrResult XRAPI_CALL instance_properties(XrInstance handle, XrInstanceProperties* properties) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetInstanceProperties>(instance->next, handle, "xrGetInstanceProperties");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(handle, properties);
  if (XR_SUCCEEDED(result) && properties) std::strcpy(properties->runtimeName, "Oculus");
  return result;
}

// A model UUID, shared with the desktop OpenXR implementation. No device
// serial number or platform account information is queried.
XRAPI_ATTR XrResult XRAPI_CALL system_properties(XrInstance handle, XrSystemId system, XrSystemProperties* out) {
  const auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto get = resolve<PFN_xrGetSystemProperties>(instance->next, handle, "xrGetSystemProperties");
  if (!get) return XR_ERROR_FUNCTION_UNSUPPORTED;
  const auto result = get(handle, system, out);
  if (XR_SUCCEEDED(result) && out) {
    // Older engines identify the selected headset by system name, even
    // without XR_META_headset_id. Leave real display limits and tracking intact.
    const auto name = instance->device->system_name;
    out->vendorId = 0x2833;
    std::snprintf(out->systemName, sizeof(out->systemName), "%.*s", int(name.size()), name.data());
    for (auto* item = static_cast<XrBaseOutStructure*>(out->next); item; item = item->next) {
      if (item->type == XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB && instance->spatial.entities)
        reinterpret_cast<XrSystemSpatialEntityPropertiesFB*>(item)->supportsSpatialEntity = XR_TRUE;
      if (item->type == XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META &&
          instance->emulates("XR_META_spatial_entity_discovery"))
        reinterpret_cast<XrSystemSpaceDiscoveryPropertiesMETA*>(item)->supportsSpaceDiscovery = XR_TRUE;
      if (item->type == XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META &&
          instance->emulates("XR_META_boundary_visibility"))
        reinterpret_cast<XrSystemBoundaryVisibilityPropertiesMETA*>(item)->supportsBoundaryVisibility = XR_TRUE;
      if (item->type == XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META &&
          instance->emulates("XR_META_foveation_eye_tracked"))
        reinterpret_cast<XrSystemFoveationEyeTrackedPropertiesMETA*>(item)->supportsFoveationEyeTracked = XR_FALSE;
      if (item->type == XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB && instance->emulates("XR_FB_color_space"))
        reinterpret_cast<XrSystemColorSpacePropertiesFB*>(item)->colorSpace = XR_COLOR_SPACE_UNMANAGED_FB;
      if (item->type == XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META && instance->emulates("XR_META_headset_id")) {
        const auto& id = instance->device->headset_id;
        std::memcpy(reinterpret_cast<XrSystemHeadsetIdPropertiesMETA*>(item)->id.data, id.data(), id.size());
      }
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL poll_event(XrInstance handle, XrEventDataBuffer* out) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  if (!out || out->type != XR_TYPE_EVENT_DATA_BUFFER) {
#ifdef VENTURE_TEST_XR_FALLBACKS
    VENTURE_QUEST_RECORD_ONCE("Test xrPollEvent invalid type=" + std::to_string(out ? out->type : 0));
#endif
    return XR_ERROR_VALIDATION_FAILURE;
  }
  auto result = instance->poll(handle, out);
  if (instance->spatial.active()) {
    while (result == XR_SUCCESS && anchors::internal_event(handle, *out)) {
      out->type = XR_TYPE_EVENT_DATA_BUFFER;
      out->next = nullptr;
      result = instance->poll(handle, out);
    }
    if (result == XR_EVENT_UNAVAILABLE) return anchors::poll(handle, out);
  }
  if (result == XR_SUCCESS && out->type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) {
    const float next_rate =
        reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB*>(out)->toDisplayRefreshRate;
    std::lock_guard lock(mutex);
    for (auto& [s, entry] : sessions) {
      if (entry.instance == instance) entry.cached_refresh_rate = next_rate > 0.0f ? next_rate : 0.0f;
    }
  }
  return result;
}
}  // namespace venture::quest_layer::detail
