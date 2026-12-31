// SPDX-License-Identifier: GPL-3.0-or-later
// Internal shared state and handler declarations for the Quest compatibility layer.
// Split out of src/quest_layer/layer.cpp.
#pragma once

#ifdef __ANDROID__
#include <jni.h>
#ifndef XR_USE_PLATFORM_ANDROID
#define XR_USE_PLATFORM_ANDROID
#endif
#endif
#include "quest_layer/layer.h"

#include "quest_layer/anchors.h"
#include "quest_layer/frame_timing.h"
#include "quest_layer/hand_actions.h"
#include "quest_layer/hands.h"
#include "quest_layer/haptics.h"
#include "quest_layer/records.h"
#ifdef __ANDROID__
#include "quest_layer/android_activity.h"
#include "quest_layer/android_overlay.h"
#endif
#include "common/controls.h"
#include "runtime/core/device_identity.h"
#include "runtime/xr/display_size.h"
#include "runtime/xr/layer_resolution.h"
#if __has_include(<vulkan/vulkan.h>)
#include "runtime/xr/sampler_types.h"
#endif
#include "quest_layer/pico_views.h"
#include "quest_layer/surface.h"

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

namespace venture::quest_layer::detail {

// XR_KHR_android_thread_settings is declared under XR_USE_PLATFORM_ANDROID;
// the layer answers it on every platform, so its one function is spelled out.
using PFN_setAndroidThread = XrResult(XRAPI_PTR*)(XrSession, std::int32_t, std::uint32_t);

struct Instance {
  XrInstance handle = XR_NULL_HANDLE;
  PFN_xrGetInstanceProcAddr next = nullptr;
  std::set<std::string, std::less<>> emulated;  // enabled by the game, answered here
  bool lowered = false;                          // runtime refused 1.1; created at 1.0
  std::atomic<bool> simple_bindings{false};
  std::mutex profile_mutex;
  std::unordered_map<XrPath, XrPath> translated_profiles;
  std::set<XrPath> native_profiles;
  controls::Config mappings;
  std::string preferred_profile;
  xr::DisplayOverride display;
  xr::LayerBudget budget;  // Fixed for the session's stereo system.
  std::atomic<XrTime> predicted_time{0};
#ifdef __ANDROID__
  bool show_stats = false;
  std::unique_ptr<AndroidOverlay> stats;
#endif
  std::vector<const controls::Profile*> host_profiles;
  const DeviceIdentity* device = &native_device_identity();
  bool runtime_local_floor = false;              // XR_EXT_local_floor enabled downstream
  bool runtime_refresh = false;                  // the runtime's XR_FB_display_refresh_rate is in use
  bool runtime_foveation = false;
  std::mutex metric_mutex;
  std::vector<XrPath> metric_paths;  // Interned by this instance's runtime.
  PFN_xrDestroySwapchain destroy_chain = nullptr;
  CreateSurface create_surface = nullptr;
  PFN_xrUpdateSwapchainFB update_chain = nullptr;
  PFN_xrGetSwapchainStateFB read_chain = nullptr;
  bool pico_runtime = false;
  bool pico_sampler = false;
  PFN_xrCreatePassthroughLayerFB create_passthrough_layer = nullptr;
  PFN_xrDestroyPassthroughLayerFB destroy_passthrough_layer = nullptr;
  PFN_xrPassthroughLayerSetStyleFB set_style = nullptr;
  bool runtime_space_warp = false;
  std::atomic<bool> stereo_target_created{false};
  anchors::Runtime spatial{};
  hands::Runtime hand_tracking{};
  PFN_xrPollEvent poll = nullptr;
  std::atomic<std::int64_t> display_period{0};   // from xrWaitFrame, for the emulated refresh rate
  std::atomic<std::uint32_t> refresh_fallbacks{0};
  PFN_xrDestroyInstance destroy_instance = nullptr;
  PFN_xrCreateSession create_session = nullptr;
  PFN_xrDestroySession destroy_session = nullptr;
  PFN_xrWaitFrame wait_frame = nullptr;
  PFN_xrEndFrame end_frame = nullptr;
  PFN_xrLocateViews locate_views = nullptr;
  std::atomic<bool> parallel_views{false};
  std::unique_ptr<FrameTiming> timing;  // the session's frame timing (frame_timing.h)
  XrSession timing_session = XR_NULL_HANDLE;
  PFN_xrLocateSpace locate_space = nullptr;
  PFN_xrLocateSpaces locate_many = nullptr;
  bool batch_core = false, batch_khr = false;
  PFN_xrCreateReferenceSpace create_reference_space = nullptr;
  PFN_xrDestroySpace destroy_space = nullptr;
  std::atomic<unsigned> retired_spaces{0};
  PFN_xrEnumerateReferenceSpaces enumerate_reference_spaces = nullptr;
  PFN_xrEnumerateDisplayRefreshRatesFB enumerate_refresh_rates = nullptr;
  PFN_xrGetDisplayRefreshRateFB get_refresh_rate = nullptr;
  PFN_xrRequestDisplayRefreshRateFB request_refresh_rate = nullptr;
  PFN_xrPerfSettingsSetPerformanceLevelEXT set_perf_level = nullptr;
#ifdef __ANDROID__
  JavaVM* android_vm = nullptr;
  jobject android_activity_ref = nullptr;
  ~Instance() { android_activity::delete_global_ref(android_vm, android_activity_ref); }
#endif
  Haptics haptics;
  bool emulates(std::string_view name) const { return emulated.find(name) != emulated.end(); }
};

struct Session {
  Instance* instance;
  PicoViews views;
  int cpu_perf_level = -1;
  int gpu_perf_level = -1;
  float cached_refresh_rate = 0.0f;
};

// Where the compositor lacks foveation, keep profile state for the game
// and render ordinary full-resolution images. A native sampler update
// extension on the same device can still process its own update types.
struct Profile {
  XrSession session;
};

struct Chain {
  Instance* instance;
  XrSession session;
  std::uint32_t width, height, mip_count;
  PicoViews views;
  bool flip_external = false;
  XrFoveationProfileFB profile = XR_NULL_HANDLE;
#ifdef XR_USE_GRAPHICS_API_VULKAN
  xr::SamplerOpenGLES gles{};
  XrSwapchainStateSamplerVulkanFB vulkan = xr::default_sampler();
  enum class Sampler { untouched, retained, native } sampler = Sampler::untouched;
#endif
};

struct PassthroughLayer {
  Instance* instance;
  XrSession session;
  bool plain = true;
};

// Unity's main thread can recenter while the render thread is finishing
// a frame on the old origin. As on the desktop path, retain that actual
// reference space until a submitted frame no longer uses it.
struct Reference {
  Instance* instance;
  XrSession session;
  bool retired = false;
};

// Shared state defined in layer.cpp.
extern std::mutex mutex;
extern std::unordered_map<XrInstance, std::unique_ptr<Instance>> instances;
extern std::unordered_map<XrSession, Session> sessions;
extern std::set<XrSession> collecting_metrics;  // protected by mutex, cleared in forget_session
extern std::unordered_map<XrPassthroughLayerFB, PassthroughLayer> passthrough_layers;
extern std::unordered_map<XrFoveationProfileFB, std::unique_ptr<Profile>> profiles;
extern std::unordered_map<XrSwapchain, Chain> chains;
// Swapchain dimensions are immutable. A destroyed handle can be reused by
// the runtime, including after a whole session is destroyed implicitly.
extern std::atomic<std::uint64_t> extent_generation;
extern std::unordered_map<XrSpace, Reference> references;
extern Instance* newest;
extern std::atomic<PFN_xrLocateSpace> next_locate;
extern std::atomic<PFN_xrGetInstanceProcAddr> global_next;
extern std::atomic<XrSession> hot_session;
extern std::atomic<Instance*> hot_instance;
extern std::atomic<std::uint32_t> session_count;

// Shared inline utilities.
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

template <typename F>
inline F resolve(PFN_xrGetInstanceProcAddr next, XrInstance instance, const char* name) {
  PFN_xrVoidFunction function = nullptr;
  if (XR_FAILED(next(instance, name, &function))) return nullptr;
  return reinterpret_cast<F>(function);
}

// Shared helpers defined in layer.cpp.
Instance* find_instance(XrInstance handle);
Instance* find_session(XrSession handle);
Instance* frame_instance(XrSession session);
void forget_session(XrSession session, const Instance& instance);
float display_rate(const Instance& instance);
std::string rate_text(float rate);

// Frame loop & reference spaces (layer_frame.cpp).
XRAPI_ATTR XrResult XRAPI_CALL wait_frame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state);
XRAPI_ATTR XrResult XRAPI_CALL destroy_space(XrSpace space);
XRAPI_ATTR XrResult XRAPI_CALL end_frame(XrSession session, const XrFrameEndInfo* info);
XRAPI_ATTR XrResult XRAPI_CALL locate_views(XrSession session, const XrViewLocateInfo* info, XrViewState* state,
                                            std::uint32_t capacity, std::uint32_t* count, XrView* views);
XRAPI_ATTR XrResult XRAPI_CALL locate_space(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* out);
XRAPI_ATTR XrResult XRAPI_CALL locate_spaces(XrSession session, const XrSpacesLocateInfo* info,
                                             XrSpaceLocations* locations);
XRAPI_ATTR XrResult XRAPI_CALL create_reference_space(XrSession session, const XrReferenceSpaceCreateInfo* info,
                                                      XrSpace* space);
XRAPI_ATTR XrResult XRAPI_CALL enumerate_reference_spaces(XrSession session, std::uint32_t capacity,
                                                          std::uint32_t* count, XrReferenceSpaceType* spaces);

// Swapchains, foveation, passthrough & views (layer_swapchain.cpp).
XRAPI_ATTR XrResult XRAPI_CALL create_profile(XrSession session, const XrFoveationProfileCreateInfoFB* info,
                                              XrFoveationProfileFB* out);
XRAPI_ATTR XrResult XRAPI_CALL destroy_profile(XrFoveationProfileFB profile);
XRAPI_ATTR XrResult XRAPI_CALL destroy_swapchain(XrSwapchain swapchain);
XRAPI_ATTR XrResult XRAPI_CALL update_swapchain(XrSwapchain swapchain, const XrSwapchainStateBaseHeaderFB* state);
XRAPI_ATTR XrResult XRAPI_CALL read_swapchain(XrSwapchain swapchain, XrSwapchainStateBaseHeaderFB* state);
XRAPI_ATTR XrResult XRAPI_CALL create_passthrough_layer(XrSession session, const XrPassthroughLayerCreateInfoFB* info,
                                                        XrPassthroughLayerFB* out);
XRAPI_ATTR XrResult XRAPI_CALL destroy_passthrough_layer(XrPassthroughLayerFB layer);
XRAPI_ATTR XrResult XRAPI_CALL set_passthrough_style(XrPassthroughLayerFB layer, const XrPassthroughStyleFB* style);
XRAPI_ATTR XrResult XRAPI_CALL create_swapchain(XrSession session, const XrSwapchainCreateInfo* info, XrSwapchain* out);
XRAPI_ATTR XrResult XRAPI_CALL create_surface(XrSession session, const XrSwapchainCreateInfo* info,
                                              XrSwapchain* out, SurfaceHandle* surface);
XRAPI_ATTR XrResult XRAPI_CALL enumerate_views(XrInstance handle, XrSystemId system, XrViewConfigurationType type,
                                               uint32_t capacity, uint32_t* count, XrViewConfigurationView* views);
XRAPI_ATTR XrResult XRAPI_CALL recommended_resolution(XrSession session,
    const XrRecommendedLayerResolutionGetInfoMETA* info, XrRecommendedLayerResolutionMETA* out);

// Interaction profiles, hands & haptics (layer_profiles.cpp).
XRAPI_ATTR XrResult XRAPI_CALL create_hand_tracker(XrSession session, const XrHandTrackerCreateInfoEXT* info,
                                                   XrHandTrackerEXT* tracker);
XRAPI_ATTR XrResult XRAPI_CALL attach_action_sets(XrSession session, const XrSessionActionSetsAttachInfo* info);
XRAPI_ATTR XrResult XRAPI_CALL sync_actions(XrSession session, const XrActionsSyncInfo* info);
XRAPI_ATTR XrResult XRAPI_CALL current_profile(XrSession session, XrPath user, XrInteractionProfileState* out);
XRAPI_ATTR XrResult XRAPI_CALL suggest_simple(XrInstance handle, const XrInteractionProfileSuggestedBinding* info);
XRAPI_ATTR XrResult XRAPI_CALL sample_rate(XrSession session, const XrHapticActionInfo* info,
                                           XrDevicePcmSampleRateStateFB* rate);
XRAPI_ATTR XrResult XRAPI_CALL apply_haptics(XrSession session, const XrHapticActionInfo* action,
                                             const XrHapticBaseHeader* payload);
XRAPI_ATTR XrResult XRAPI_CALL stop_haptics(XrSession session, const XrHapticActionInfo* action);

// Extensions, properties & events (layer_extensions.cpp).
XRAPI_ATTR XrResult XRAPI_CALL enumerate_refresh_rates(XrSession session, std::uint32_t capacity,
                                                       std::uint32_t* count, float* rates);
XRAPI_ATTR XrResult XRAPI_CALL get_refresh_rate(XrSession session, float* rate);
XRAPI_ATTR XrResult XRAPI_CALL request_refresh_rate(XrSession session, float rate);
XRAPI_ATTR XrResult XRAPI_CALL enumerate_color_spaces(XrSession session, std::uint32_t capacity, std::uint32_t* count,
                                                      XrColorSpaceFB* spaces);
XRAPI_ATTR XrResult XRAPI_CALL set_color_space(XrSession session, XrColorSpaceFB space);
XRAPI_ATTR XrResult XRAPI_CALL set_performance_level(XrSession session, XrPerfSettingsDomainEXT domain,
                                                     XrPerfSettingsLevelEXT level);
XRAPI_ATTR XrResult XRAPI_CALL get_foveation_eye_tracked_state(XrSession session,
                                                               XrFoveationEyeTrackedStateMETA* state);
XRAPI_ATTR XrResult XRAPI_CALL list_metric_paths(XrInstance handle, std::uint32_t capacity,
                                                 std::uint32_t* count, XrPath* paths);
XRAPI_ATTR XrResult XRAPI_CALL set_metrics(XrSession session, const XrPerformanceMetricsStateMETA* state);
XRAPI_ATTR XrResult XRAPI_CALL get_metrics(XrSession session, XrPerformanceMetricsStateMETA* state);
XRAPI_ATTR XrResult XRAPI_CALL query_metric(XrSession session, XrPath path, XrPerformanceMetricsCounterMETA* out);
XRAPI_ATTR XrResult XRAPI_CALL request_boundary_visibility(XrSession session, XrBoundaryVisibilityMETA visibility);
XRAPI_ATTR XrResult XRAPI_CALL set_android_thread(XrSession session, std::int32_t, std::uint32_t);
XRAPI_ATTR XrResult XRAPI_CALL instance_properties(XrInstance handle, XrInstanceProperties* properties);
XRAPI_ATTR XrResult XRAPI_CALL system_properties(XrInstance handle, XrSystemId system, XrSystemProperties* out);
XRAPI_ATTR XrResult XRAPI_CALL poll_event(XrInstance handle, XrEventDataBuffer* out);

}  // namespace venture::quest_layer::detail
