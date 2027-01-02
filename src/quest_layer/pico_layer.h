// SPDX-License-Identifier: GPL-3.0-or-later
// Internal state and cross-module declarations for the lean PICO Space Pro OpenXR 1.1 layer.
#pragma once

#ifdef __ANDROID__
#include <jni.h>
#ifndef XR_USE_PLATFORM_ANDROID
#define XR_USE_PLATFORM_ANDROID
#endif
#endif
#if __has_include(<vulkan/vulkan.h>)
#include "runtime/xr/sampler_types.h"
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>
#include <openxr/openxr_platform.h>

#include "quest_layer/android_activity.h"
#include "quest_layer/hands.h"
#include "quest_layer/haptics.h"
#include "quest_layer/local_origin.h"
#include "quest_layer/pico_log.h"
#include "quest_layer/pico_views.h"
#include "runtime/core/device_identity.h"
#include "runtime/xr/display_size.h"
#include "runtime/xr/layer_resolution.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace venture::quest_layer {

struct Instance {
  LaunchAlignment launch_alignment = LaunchAlignment::Disabled;
  XrInstance handle = XR_NULL_HANDLE;
  PFN_xrGetInstanceProcAddr next = nullptr;
  std::set<std::string, std::less<>> emulated;
  std::mutex profile_mutex;
  std::unordered_map<XrPath, XrPath> translated_profiles;
  std::unordered_map<XrPath, std::size_t> translated_binding_counts;
  std::set<XrPath> native_profiles;
  const DeviceIdentity* device = &native_device_identity();
  xr::DisplayOverride display{};
  xr::LayerBudget budget{};
  std::atomic<XrTime> predicted_time{0};
  std::atomic<bool> stereo_target_created{false};
  std::atomic<unsigned> retired_spaces{0};
  std::atomic<std::uint32_t> refresh_fallbacks{0};
  bool runtime_foveation = false;
  bool runtime_space_warp = false;
  bool pico_sampler = false;
  bool has_pico_controller = false;
  bool has_palm_pose = false;
  std::mutex metric_mutex;
  std::vector<XrPath> metric_paths;

  PFN_xrDestroyInstance destroy_instance = nullptr;
  PFN_xrCreateSession create_session = nullptr;
  PFN_xrDestroySession destroy_session = nullptr;
  PFN_xrWaitFrame wait_frame = nullptr;
  PFN_xrEndFrame end_frame = nullptr;
  PFN_xrLocateViews locate_views = nullptr;
  PFN_xrLocateSpace locate_space = nullptr;
  PFN_xrCreateReferenceSpace create_reference_space = nullptr;
  PFN_xrDestroySpace destroy_space = nullptr;
  PFN_xrCreateAction create_action = nullptr;
  PFN_xrDestroyAction destroy_action = nullptr;
  PFN_xrDestroyActionSet destroy_action_set = nullptr;
  PFN_xrCreateActionSpace create_action_space = nullptr;
  PFN_xrGetActionStatePose get_action_state_pose = nullptr;
  PFN_xrDestroySwapchain destroy_swapchain = nullptr;
  PFN_xrCreateSwapchainAndroidSurfaceKHR create_surface = nullptr;
  PFN_xrUpdateSwapchainFB update_chain = nullptr;
  PFN_xrGetSwapchainStateFB read_chain = nullptr;
  PFN_xrCreatePassthroughLayerFB create_passthrough_layer = nullptr;
  PFN_xrDestroyPassthroughLayerFB destroy_passthrough_layer = nullptr;
  PFN_xrPassthroughLayerSetStyleFB set_style = nullptr;
  PFN_xrEnumerateDisplayRefreshRatesFB enumerate_refresh_rates = nullptr;
  PFN_xrGetDisplayRefreshRateFB get_refresh_rate = nullptr;
  PFN_xrRequestDisplayRefreshRateFB request_refresh_rate = nullptr;
  PFN_xrPerfSettingsSetPerformanceLevelEXT set_perf_level = nullptr;
  PFN_xrPollEvent poll = nullptr;

  PFN_xrGetCurrentInteractionProfile get_current_profile = nullptr;
  XrPath hand_interaction_profile = XR_NULL_PATH;
  std::atomic<std::uint64_t> profile_generation{1};

  hands::Runtime hand_tracking{};
  Haptics haptics;
#ifdef __ANDROID__
  JavaVM* android_vm = nullptr;
  jobject android_activity_ref = nullptr;
  ~Instance() { android_activity::delete_global_ref(android_vm, android_activity_ref); }
#endif

  bool emulates(std::string_view name) const { return emulated.find(name) != emulated.end(); }
};

struct Session {
  std::shared_ptr<Instance> instance;
  PicoViews views;
  FrameStats stats;
  std::once_flag home_origin_once;
  XrPosef home_origin{{0, 0, 0, 1}, {}};
  std::once_flag stage_origin_once;
  XrPosef stage_origin{{0, 0, 0, 1}, {}};
  std::uint32_t id = 0;
  std::atomic<int> cpu_perf_level{-1};
  std::atomic<int> gpu_perf_level{-1};
  std::atomic<float> cached_refresh_rate{0.0f};
  std::atomic<bool> collecting_metrics{false};
#ifdef __ANDROID__
  void* shared_egl_display = nullptr;
  void* shared_egl_context = nullptr;
#endif
};

template <typename F>
inline F resolve(PFN_xrGetInstanceProcAddr next, XrInstance instance, const char* name) {
  PFN_xrVoidFunction fn = nullptr;
  if (!next || XR_FAILED(next(instance, name, &fn))) return nullptr;
  return reinterpret_cast<F>(fn);
}

template <typename F>
inline bool resolve(PFN_xrGetInstanceProcAddr next, XrInstance instance, const char* name, F& out) {
  out = resolve<F>(next, instance, name);
  return out != nullptr;
}

template <typename T>
inline XrResult enumerate(std::uint32_t capacity, std::uint32_t* count, T* out, const std::vector<T>& values) {
  if (!count) return XR_ERROR_VALIDATION_FAILURE;
  *count = static_cast<std::uint32_t>(values.size());
  if (!capacity) return XR_SUCCESS;
  if (capacity < values.size()) return XR_ERROR_SIZE_INSUFFICIENT;
  if (!out) return XR_ERROR_VALIDATION_FAILURE;
  std::copy(values.begin(), values.end(), out);
  return XR_SUCCESS;
}

// Registry accessors (pico_layer.cpp).
std::shared_ptr<Instance> current_instance();
std::shared_ptr<Instance> find_instance(XrInstance handle);
std::shared_ptr<Session> find_session_state(XrSession handle);
std::shared_ptr<Instance> find_session(XrSession handle);
void invalidate_refresh_rate(const Instance* instance, float rate);
PFN_xrDestroySpace current_destroy_space();

// Identity, performance/refresh caching, eye tracking, metrics & boundary (pico_extensions.cpp).
XRAPI_ATTR XrResult XRAPI_CALL instance_properties(XrInstance handle, XrInstanceProperties* props);
XRAPI_ATTR XrResult XRAPI_CALL system_properties(XrInstance handle, XrSystemId system, XrSystemProperties* out);
XRAPI_ATTR XrResult XRAPI_CALL enumerate_views(XrInstance handle, XrSystemId system, XrViewConfigurationType type,
                                               std::uint32_t capacity, std::uint32_t* count,
                                               XrViewConfigurationView* views);
XRAPI_ATTR XrResult XRAPI_CALL set_performance_level(XrSession session, XrPerfSettingsDomainEXT domain,
                                                     XrPerfSettingsLevelEXT level);
XRAPI_ATTR XrResult XRAPI_CALL get_refresh_rate(XrSession session, float* rate);
XRAPI_ATTR XrResult XRAPI_CALL request_refresh_rate(XrSession session, float rate);
XRAPI_ATTR XrResult XRAPI_CALL poll_event(XrInstance handle, XrEventDataBuffer* out);
XRAPI_ATTR XrResult XRAPI_CALL get_foveation_eye_tracked_state(XrSession session,
                                                               XrFoveationEyeTrackedStateMETA* state);
XRAPI_ATTR XrResult XRAPI_CALL create_eye_tracker(XrSession session, const XrEyeTrackerCreateInfoFB* info,
                                                  XrEyeTrackerFB* tracker);
XRAPI_ATTR XrResult XRAPI_CALL destroy_eye_tracker(XrEyeTrackerFB);
XRAPI_ATTR XrResult XRAPI_CALL get_eye_gazes(XrEyeTrackerFB, const XrEyeGazesInfoFB*, XrEyeGazesFB*);
XRAPI_ATTR XrResult XRAPI_CALL list_metric_paths(XrInstance handle, std::uint32_t capacity,
                                                 std::uint32_t* count, XrPath* paths);
XRAPI_ATTR XrResult XRAPI_CALL set_metrics(XrSession session, const XrPerformanceMetricsStateMETA* state);
XRAPI_ATTR XrResult XRAPI_CALL get_metrics(XrSession session, XrPerformanceMetricsStateMETA* state);
XRAPI_ATTR XrResult XRAPI_CALL query_metric(XrSession session, XrPath path, XrPerformanceMetricsCounterMETA* out);
XRAPI_ATTR XrResult XRAPI_CALL request_boundary_visibility(XrSession session, XrBoundaryVisibilityMETA visibility);

// Frame, swapchain, passthrough, view & reference-space handlers (pico_frame.cpp).
void frame_forget_session(XrSession session);
XRAPI_ATTR XrResult XRAPI_CALL wait_frame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state);
XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession session, const XrFrameEndInfo* info);
XRAPI_ATTR XrResult XRAPI_CALL locate_views(XrSession session, const XrViewLocateInfo* info, XrViewState* state,
                                            std::uint32_t capacity, std::uint32_t* count, XrView* views);
XRAPI_ATTR XrResult XRAPI_CALL create_reference_space(XrSession session, const XrReferenceSpaceCreateInfo* info,
                                                      XrSpace* space);
XRAPI_ATTR XrResult XRAPI_CALL destroy_space(XrSpace space);
XRAPI_ATTR XrResult XRAPI_CALL create_swapchain(XrSession session, const XrSwapchainCreateInfo* info,
                                                XrSwapchain* out);
XRAPI_ATTR XrResult XRAPI_CALL create_surface(XrSession session, const XrSwapchainCreateInfo* info,
                                              XrSwapchain* out, jobject* surface);
XRAPI_ATTR XrResult XRAPI_CALL destroy_swapchain(XrSwapchain swapchain);
XRAPI_ATTR XrResult XRAPI_CALL update_swapchain(XrSwapchain swapchain, const XrSwapchainStateBaseHeaderFB* state);
XRAPI_ATTR XrResult XRAPI_CALL read_swapchain(XrSwapchain swapchain, XrSwapchainStateBaseHeaderFB* state);
XRAPI_ATTR XrResult XRAPI_CALL create_passthrough_layer(XrSession session, const XrPassthroughLayerCreateInfoFB* info,
                                                        XrPassthroughLayerFB* out);
XRAPI_ATTR XrResult XRAPI_CALL destroy_passthrough_layer(XrPassthroughLayerFB layer);
XRAPI_ATTR XrResult XRAPI_CALL set_passthrough_style(XrPassthroughLayerFB layer, const XrPassthroughStyleFB* style);
XRAPI_ATTR XrResult XRAPI_CALL recommended_resolution(XrSession session,
                                                      const XrRecommendedLayerResolutionGetInfoMETA* info,
                                                      XrRecommendedLayerResolutionMETA* out);

// PICO 4 controller translation, hand tracking & haptics (pico_input.cpp).
void input_forget_session(XrSession session);
void input_forget_instance();
void input_forget_space(XrSpace space);
XRAPI_ATTR XrResult XRAPI_CALL create_action(XrActionSet set, const XrActionCreateInfo* info, XrAction* action);
XRAPI_ATTR XrResult XRAPI_CALL destroy_action(XrAction action);
XRAPI_ATTR XrResult XRAPI_CALL destroy_action_set(XrActionSet set);
XRAPI_ATTR XrResult XRAPI_CALL create_action_space(XrSession session, const XrActionSpaceCreateInfo* info,
                                                   XrSpace* space);
XRAPI_ATTR XrResult XRAPI_CALL get_action_state_pose(XrSession session, const XrActionStateGetInfo* info,
                                                     XrActionStatePose* state);
XRAPI_ATTR XrResult XRAPI_CALL locate_space(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location);
XRAPI_ATTR XrResult XRAPI_CALL suggest_bindings(XrInstance handle,
                                                const XrInteractionProfileSuggestedBinding* info);
XRAPI_ATTR XrResult XRAPI_CALL current_profile(XrSession session, XrPath user, XrInteractionProfileState* out);
XRAPI_ATTR XrResult XRAPI_CALL create_hand_tracker(XrSession session, const XrHandTrackerCreateInfoEXT* info,
                                                   XrHandTrackerEXT* tracker);
XRAPI_ATTR XrResult XRAPI_CALL sample_rate(XrSession session, const XrHapticActionInfo* info,
                                           XrDevicePcmSampleRateStateFB* rate);
XRAPI_ATTR XrResult XRAPI_CALL apply_haptics(XrSession session, const XrHapticActionInfo* action,
                                             const XrHapticBaseHeader* payload);
XRAPI_ATTR XrResult XRAPI_CALL stop_haptics(XrSession session, const XrHapticActionInfo* action);

}  // namespace venture::quest_layer
