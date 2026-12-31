// SPDX-License-Identifier: GPL-3.0-or-later
// Quest compatibility OpenXR API layer core: shared state, instance/session
// lifecycle, dispatch table, and loader entry points.
#include "quest_layer/layer_state.h"

#ifdef __ANDROID__
#include <dlfcn.h>
#include <unistd.h>
#include "common/android/xr_startup.h"
#include "quest_layer/unity_pause_bridge.h"
#endif
#include "common/android/pico_hands.h"
#include "common/android/pico_scene.h"
#include "common/android/pico_surface.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace venture::quest_layer {
namespace detail {

std::mutex mutex;
std::unordered_map<XrInstance, std::unique_ptr<Instance>> instances;
std::unordered_map<XrSession, Session> sessions;
std::set<XrSession> collecting_metrics;
std::unordered_map<XrPassthroughLayerFB, PassthroughLayer> passthrough_layers;
std::unordered_map<XrFoveationProfileFB, std::unique_ptr<Profile>> profiles;
std::unordered_map<XrSwapchain, Chain> chains;
std::atomic<std::uint64_t> extent_generation{};
std::unordered_map<XrSpace, Reference> references;
Instance* newest = nullptr;
std::atomic<PFN_xrLocateSpace> next_locate{nullptr};
std::atomic<PFN_xrGetInstanceProcAddr> global_next{nullptr};
std::atomic<XrSession> hot_session{XR_NULL_HANDLE};
std::atomic<Instance*> hot_instance{nullptr};
std::atomic<std::uint32_t> session_count{0};

void forget_session(XrSession session, const Instance& instance) {
  anchors::finish(session);
  hands::forget(session);
  if (instance.hand_tracking.actions) instance.hand_tracking.actions->forget(session);
  collecting_metrics.erase(session);
  std::erase_if(references, [&](const auto& entry) {
    if (entry.second.session != session) return false;
    if (entry.second.retired) --entry.second.instance->retired_spaces;
    return true;
  });
  std::erase_if(profiles, [&](const auto& entry) { return entry.second->session == session; });
  std::erase_if(passthrough_layers, [&](const auto& entry) { return entry.second.session == session; });
  if (std::erase_if(chains, [&](const auto& entry) { return entry.second.session == session; }))
    extent_generation.fetch_add(1, std::memory_order_release);
}

Instance* find_instance(XrInstance handle) {
  std::lock_guard lock(mutex);
  const auto found = instances.find(handle);
  return found == instances.end() ? nullptr : found->second.get();
}

Instance* find_session(XrSession handle) {
  std::lock_guard lock(mutex);
  const auto found = sessions.find(handle);
  return found == sessions.end() ? nullptr : found->second.instance;
}

// The instance of a session in the frame loop: the newest session's without a
// lock, the others' through the map.
Instance* frame_instance(XrSession session) {
  if (session != XR_NULL_HANDLE && session == hot_session.load(std::memory_order_acquire))
    return hot_instance.load(std::memory_order_acquire);
  return find_session(session);
}

// The rate a Quest game sees on a runtime without XR_FB_display_refresh_rate:
// use the period reported in xrWaitFrame. Before that, use the display
// hosting the Android activity if available, with 90 Hz as a fallback.
float display_rate(const Instance& instance) {
  const auto period = instance.display_period.load(std::memory_order_relaxed);
  if (period <= 0) return 90.0f;
  return std::round(1e11f / static_cast<float>(period)) / 100.0f;
}

std::string rate_text(float rate) {
  char text[32];
  std::snprintf(text, sizeof text, "%.2f Hz", rate);
  return text;
}

}  // namespace detail

namespace {
using namespace detail;

constexpr Extension kEmulated[] = {
#include "quest_layer/extensions.inc"
};

std::set<std::string, std::less<>> runtime_extensions(PFN_xrGetInstanceProcAddr next) {
  std::set<std::string, std::less<>> names;
  const auto list = resolve<PFN_xrEnumerateInstanceExtensionProperties>(
      next, XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties");
  std::uint32_t count = 0;
  if (!list || XR_FAILED(list(nullptr, 0, &count, nullptr))) return names;
  std::vector<XrExtensionProperties> properties(count, {XR_TYPE_EXTENSION_PROPERTIES});
  if (XR_FAILED(list(nullptr, count, &count, properties.data()))) return names;
  for (std::uint32_t i = 0; i < count; ++i) names.emplace(properties[i].extensionName);
  return names;
}

const Extension* emulated_extension(std::string_view name) {
  for (const auto& extension : kEmulated)
    if (name == extension.name) return &extension;
  return nullptr;
}

std::string version_text(XrVersion version) {
  return std::to_string(XR_VERSION_MAJOR(version)) + "." + std::to_string(XR_VERSION_MINOR(version)) + "." +
         std::to_string(XR_VERSION_PATCH(version));
}

std::string joined(const auto& names) {
  std::string out;
  for (const auto& name : names) {
    if (!out.empty()) out += ", ";
    out += name;
  }
  return out.empty() ? "none" : out;
}

// --- Functions answered here ----------------------------------------------

XRAPI_ATTR XrResult XRAPI_CALL destroy_instance(XrInstance handle) {
  std::unique_ptr<Instance> owned;
  bool last = false;
  {
    std::lock_guard lock(mutex);
    const auto found = instances.find(handle);
    if (found == instances.end()) return XR_ERROR_HANDLE_INVALID;
    owned = std::move(found->second);
    instances.erase(found);
    std::erase_if(sessions, [&](const auto& entry) {
      if (entry.second.instance != owned.get()) return false;
      anchors::stop(entry.first);
      forget_session(entry.first, *owned);
      return true;
    });
    if (newest == owned.get()) {
      newest = instances.empty() ? nullptr : instances.begin()->second.get();
      next_locate.store(newest ? newest->locate_space : nullptr, std::memory_order_release);
    }
    if (hot_instance.load(std::memory_order_relaxed) == owned.get()) hot_session.store(XR_NULL_HANDLE);
    last = instances.empty();
  }
#ifdef __ANDROID__
  owned->stats.reset();
#endif
  const auto result = owned->destroy_instance(handle);
  owned->timing.reset();  // its final summary
  records::summary(last);
  records::write("instance destroyed");
  return result;
}

// Use the host's recommended eye size and Venture's display settings,
// never the largest image the GPU could allocate. Query once per session.
xr::LayerBudget layer_budget(const Instance& instance, XrSystemId system) {
  const auto views = resolve<PFN_xrEnumerateViewConfigurationViews>(
      instance.next, instance.handle, "xrEnumerateViewConfigurationViews");
  const auto properties = resolve<PFN_xrGetSystemProperties>(instance.next, instance.handle, "xrGetSystemProperties");
  XrViewConfigurationView stereo[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
  XrSystemProperties props{XR_TYPE_SYSTEM_PROPERTIES};
  std::uint32_t count{};
  if (!views || !properties ||
      XR_FAILED(views(instance.handle, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, stereo)) ||
      count != 2 || XR_FAILED(properties(instance.handle, system, &props))) return {};
  xr::LayerBudget budget{};
  for (const auto& view : stereo) {
    const auto size = xr::override_view_size(instance.display, view);
    if (size.width <= 0 || size.height <= 0) return {};
    budget.width = std::max(budget.width, std::uint32_t(size.width));
    budget.height = std::max(budget.height, std::uint32_t(size.height));
  }
  budget.max_width = props.graphicsProperties.maxSwapchainImageWidth;
  budget.max_height = props.graphicsProperties.maxSwapchainImageHeight;
  return budget;
}

XRAPI_ATTR XrResult XRAPI_CALL create_session(XrInstance handle, const XrSessionCreateInfo* info, XrSession* session) {
  auto* instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  const auto result = instance->create_session(handle, info, session);
#ifdef VENTURE_TEST_XR_FALLBACKS
  records::write("Test xrCreateSession result=" + std::to_string(result));
#endif
  if (XR_SUCCEEDED(result)) {
    // An instance has one session at a time; its frame timing starts here.
    records::write("session created");
    const auto views = instance->pico_runtime && info ? query_pico_views(instance->next, handle, *info) : PicoViews{};
    instance->parallel_views.store(instance->pico_runtime && views.gles, std::memory_order_release);
    if (instance->spatial.active()) anchors::start(*session, instance->spatial);
    instance->stereo_target_created.store(false, std::memory_order_relaxed);
    if (info && instance->emulates("XR_META_recommended_layer_resolution")) {
      instance->budget = layer_budget(*instance, info->systemId);
      instance->predicted_time.store(0, std::memory_order_relaxed);
    }
    auto timing = std::make_unique<FrameTiming>(session_count.fetch_add(1, std::memory_order_relaxed) + 1);
    std::unique_ptr<FrameTiming> previous;
    {
      std::lock_guard lock(mutex);
      sessions[*session] = {instance, views};
      previous = std::move(instance->timing);
      instance->timing = std::move(timing);
      instance->timing_session = *session;
      hot_instance.store(instance, std::memory_order_release);
      hot_session.store(*session, std::memory_order_release);
    }
#ifdef __ANDROID__
    if (instance->show_stats && info)
      instance->stats.reset(new (std::nothrow) AndroidOverlay(handle, instance->next, *session, *info));
#endif
    if (instance->runtime_refresh && instance->display.rate > 0 &&
        XR_FAILED(instance->request_refresh_rate(*session, instance->display.rate)))
      records::write("Requested refresh rate unavailable, keeping the runtime rate");
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL destroy_session(XrSession session) {
  auto* instance = find_session(session);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
#ifdef __ANDROID__
  if (session == instance->timing_session) instance->stats.reset();
#endif
  anchors::stop(session);
  const auto result = instance->destroy_session(session);
  if (XR_SUCCEEDED(result)) {
    instance->haptics.forget(session);
    std::unique_ptr<FrameTiming> timing;  // its final summary, outside the lock
    std::lock_guard lock(mutex);
    forget_session(session, *instance);
    sessions.erase(session);
    if (hot_session.load(std::memory_order_relaxed) == session) hot_session.store(XR_NULL_HANDLE);
    if (instance->timing_session == session) {
      timing = std::move(instance->timing);
      instance->timing_session = XR_NULL_HANDLE;
    }
  }
  return result;
}

XRAPI_ATTR XrResult XRAPI_CALL get_instance_proc_addr(XrInstance handle, const char* name, PFN_xrVoidFunction* function);

PFN_xrVoidFunction intercept(const Instance& instance, std::string_view name) {
  const auto fn = [](auto pointer) { return reinterpret_cast<PFN_xrVoidFunction>(pointer); };
  if (name == "xrEnumerateViewConfigurationViews" && instance.display.resizes()) return fn(&enumerate_views);
  if (name == "xrGetCurrentInteractionProfile") return fn(&current_profile);
  if (name == "xrSuggestInteractionProfileBindings") return fn(&suggest_simple);
  if (name == "xrGetInstanceProcAddr") return fn(&get_instance_proc_addr);
  if (name == "xrGetInstanceProperties") return fn(&instance_properties);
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
  if (name == "xrGetSystemProperties") return fn(&system_properties);
  if (name == "xrGetDeviceSampleRateFB" && instance.haptics.pcm) return fn(&sample_rate);
  if (name == "xrApplyHapticFeedback" && instance.haptics.vibrate) return fn(&apply_haptics);
  if (name == "xrStopHapticFeedback" && instance.haptics.cancel) return fn(&stop_haptics);
  if (instance.poll && (instance.spatial.active() || (instance.runtime_refresh && instance.get_refresh_rate))) {
    if (name == "xrPollEvent") return fn(&poll_event);
  }
  if (instance.poll && instance.spatial.active()) {
    if (auto handler = anchors::function(instance.spatial, name)) return handler;
  }
  if (name == "xrDestroyInstance") return fn(&destroy_instance);
  if (name == "xrCreateSession") return fn(&create_session);
  if (name == "xrCreateSwapchain") return fn(&create_swapchain);
  if (instance.create_surface && name == "xrCreateSwapchainAndroidSurfaceKHR") return fn(&create_surface);
  if (instance.destroy_chain && name == "xrDestroySwapchain") return fn(&destroy_swapchain);
  if (instance.create_passthrough_layer && instance.destroy_passthrough_layer && instance.set_style) {
    if (name == "xrCreatePassthroughLayerFB") return fn(&create_passthrough_layer);
    if (name == "xrDestroyPassthroughLayerFB") return fn(&destroy_passthrough_layer);
    if (name == "xrPassthroughLayerSetStyleFB") return fn(&set_passthrough_style);
  }
  if (name == "xrGetRecommendedLayerResolutionMETA" && instance.emulates("XR_META_recommended_layer_resolution"))
    return fn(&recommended_resolution);
  if (instance.destroy_chain && (instance.pico_sampler || instance.emulates("XR_FB_foveation") ||
                                 instance.emulates("XR_FB_swapchain_update_state"))) {
    if (name == "xrUpdateSwapchainFB") return fn(&update_swapchain);
    if (name == "xrGetSwapchainStateFB") return fn(&read_swapchain);
  }
  if (instance.emulates("XR_FB_foveation")) {
    if (name == "xrCreateFoveationProfileFB") return fn(&create_profile);
    if (name == "xrDestroyFoveationProfileFB") return fn(&destroy_profile);
  }
  if (name == "xrDestroySession") return fn(&destroy_session);
  const bool emulated_refresh = instance.emulates("XR_FB_display_refresh_rate");
  // Every session's frame timing (frame_timing.h), and the display rate an
  // emulated XR_FB_display_refresh_rate reports.
  if (name == "xrWaitFrame") return fn(&wait_frame);
  if (name == "xrEndFrame") return fn(&end_frame);
  if (instance.pico_runtime && instance.locate_views && name == "xrLocateViews") return fn(&locate_views);
  if (name == "xrCreateReferenceSpace") return fn(&create_reference_space);
  if (name == "xrDestroySpace" && instance.destroy_space) return fn(&destroy_space);
  if (instance.spatial.entities) {
    if (name == "xrLocateSpace") return fn(&locate_space);
    if (name == "xrLocateSpaces" && instance.batch_core) return fn(&locate_spaces);
    if (name == "xrLocateSpacesKHR" && instance.batch_khr) return fn(&locate_spaces);
  }
  if (instance.lowered) {
    if (name == "xrLocateSpaces") return fn(&locate_spaces);
    if (name == "xrEnumerateReferenceSpaces") return fn(&enumerate_reference_spaces);
  }
  if (name == "xrLocateSpacesKHR" && instance.emulates("XR_KHR_locate_spaces")) return fn(&locate_spaces);
  if (emulated_refresh) {
    if (name == "xrEnumerateDisplayRefreshRatesFB") return fn(&enumerate_refresh_rates);
  }
  if (name == "xrGetDisplayRefreshRateFB" && (emulated_refresh || (instance.runtime_refresh && instance.get_refresh_rate)))
    return fn(&get_refresh_rate);
  if (name == "xrRequestDisplayRefreshRateFB" && (emulated_refresh || instance.runtime_refresh))
    return fn(&request_refresh_rate);
  if (instance.emulates("XR_FB_color_space")) {
    if (name == "xrEnumerateColorSpacesFB") return fn(&enumerate_color_spaces);
    if (name == "xrSetColorSpaceFB") return fn(&set_color_space);
  }
  if (name == "xrPerfSettingsSetPerformanceLevelEXT" &&
      (instance.emulates("XR_EXT_performance_settings") || instance.set_perf_level))
    return fn(&set_performance_level);
  if (name == "xrGetFoveationEyeTrackedStateMETA" && instance.emulates("XR_META_foveation_eye_tracked"))
    return fn(&get_foveation_eye_tracked_state);
  if (instance.emulates("XR_META_performance_metrics")) {
    if (name == "xrEnumeratePerformanceMetricsCounterPathsMETA") return fn(&list_metric_paths);
    if (name == "xrSetPerformanceMetricsStateMETA") return fn(&set_metrics);
    if (name == "xrGetPerformanceMetricsStateMETA") return fn(&get_metrics);
    if (name == "xrQueryPerformanceMetricsCounterMETA") return fn(&query_metric);
  }
  if (name == "xrRequestBoundaryVisibilityMETA" && instance.emulates("XR_META_boundary_visibility"))
    return fn(&request_boundary_visibility);
  if (name == "xrSetAndroidApplicationThreadKHR" && instance.emulates("XR_KHR_android_thread_settings"))
    return fn(static_cast<PFN_setAndroidThread>(&set_android_thread));
  return nullptr;
}

XRAPI_ATTR XrResult XRAPI_CALL get_instance_proc_addr(XrInstance handle, const char* name, PFN_xrVoidFunction* function) {
  if (!name || !function) return XR_ERROR_VALIDATION_FAILURE;
  auto* instance = handle == XR_NULL_HANDLE ? nullptr : find_instance(handle);
  if (!instance) {
    if (handle != XR_NULL_HANDLE) return XR_ERROR_HANDLE_INVALID;
    // Global functions go to the next layer.
    const auto next = global_next.load(std::memory_order_acquire);
    if (!next) return XR_ERROR_FUNCTION_UNSUPPORTED;
    return next(handle, name, function);
  }
  // What the game gets records its error results (records.h).
  if (auto* own = intercept(*instance, name)) {
    *function = records::checked(name, own);
    return XR_SUCCESS;
  }
  const auto result = instance->next(handle, name, function);
  if (XR_SUCCEEDED(result)) *function = records::checked(name, *function);
  return result;
}

#ifdef __ANDROID__
// The application owns the input chain. Restrict the worker to a native
// game thread with a single, shareable Android activity. A UI thread may
// itself be needed by the runtime during startup.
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
#endif

XRAPI_ATTR XrResult XRAPI_CALL create_api_layer_instance(const XrInstanceCreateInfo* info,
                                                        const XrApiLayerCreateInfo* layer_info, XrInstance* handle) {
  if (!info || !layer_info || !layer_info->nextInfo || !handle) return XR_ERROR_INITIALIZATION_FAILED;
  records::start(*info);
  {
    const auto& app = info->applicationInfo;
    std::vector<std::string_view> asked(info->enabledExtensionNames,
                                        info->enabledExtensionNames + info->enabledExtensionCount);
    records::write(std::string("instance: ") + app.applicationName + " " + std::to_string(app.applicationVersion) +
                   ", engine " + app.engineName + " " + std::to_string(app.engineVersion) + ", OpenXR " +
                   version_text(app.apiVersion) + "; extensions: " + joined(asked));
  }
  const auto* link = layer_info->nextInfo;
  auto state = std::make_unique<Instance>();
  try {
    const auto [file, hz] = records::launch_context(*info);
    if (hz >= 30 && hz <= 240)
      state->display_period.store(std::llround(1e9 / hz), std::memory_order_relaxed);
    if (!file.empty() && std::filesystem::exists(file)) {
      const auto settings = parse_json(paths::read(file, 512 * 1024));
      state->mappings = controls::decode(str(settings, "controls"));
#ifdef __ANDROID__
      state->show_stats = str(settings, "overlay") == "on";
#endif
      const auto controller = str(settings, "controller");
      if (controller == "touch") state->preferred_profile = controls::kTouchProfilePath;
      if (controller == "touch_plus") state->preferred_profile = controls::kTouchPlusProfilePath;
      if (controller == "touch_pro") state->preferred_profile = controls::kTouchProProfilePath;
      if (const auto* selected = named_device_identity(str(settings, "headset"))) state->device = selected;
      records::write("Game settings loaded for " + std::string(state->device->manifest_name));
      state->display = xr::parse_display_override(str(settings, "resolution"), str(settings, "rate"));
    }
  } catch (...) {
    records::write("Could not read game settings, using runtime defaults");
  }
  state->next = link->nextGetInstanceProcAddr;
  global_next.store(state->next, std::memory_order_release);
  auto available = runtime_extensions(state->next);
#ifdef VENTURE_TEST_XR_FALLBACKS
  // Match the test runtime's configured period even for requests made
  // before xrWaitFrame supplies the first frame timestamp.
  state->display_period.store(0, std::memory_order_relaxed);
  if (const auto* value = std::getenv("VENTURE_MOCK_REFRESH_HZ")) {
    const auto hz = std::strtol(value, nullptr, 10);
    if (hz >= 30 && hz <= 240) state->display_period.store(1'000'000'000 / hz, std::memory_order_relaxed);
  }
  // Exercise Venture's implementation even when it is native here.
  for (const auto& extension : kEmulated) available.erase(extension.name);
  records::write("Test build: portable OpenXR with Venture extension fallbacks");
#endif

  // Some Unity clients request the function directly without listing the
  // extension at instance creation. Only answer on hosts without native
  // discovery. Advertise the capability bit only when enabled by the game.
  state->spatial.discovery = !available.contains("XR_META_spatial_entity_discovery");

  // Extensions the runtime has go down; the ones it lacks and this layer
  // answers stay here. Anything else goes down too, for the runtime to refuse.
  const auto requested_extension = [&](std::string_view extension) {
    for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i)
      if (info->enabledExtensionNames[i] == extension) return true;
    return false;
  };
  if (!available.contains("XR_FB_swapchain_update_state") ||
      (requested_extension("XR_FB_foveation_configuration") && !available.contains("XR_FB_foveation_configuration")))
    available.erase("XR_FB_foveation");
  if (!available.contains("XR_FB_foveation")) available.erase("XR_FB_foveation_configuration");
#ifndef VENTURE_TEST_XR_FALLBACKS
  const bool pico = pico_scene::supported([&](const char* name) { return available.contains(name); });
  const char* eye_env = std::getenv("VENTURE_PICO_EYE_TRACKING");
  const bool block_pico_eye_foveation = pico && eye_env && std::string_view(eye_env) == "0";
  bool needs_scene = false;
#endif
  std::vector<const char*> names;
  const auto has = [&](const char* ext) { return available.contains(ext); };
  const bool hand_joints = requested_extension(pico_hands::provider) && pico_hands::supported(has);
  for (std::uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
    const std::string_view name = info->enabledExtensionNames[i];
#ifndef VENTURE_TEST_XR_FALLBACKS
    if (block_pico_eye_foveation && name == "XR_META_foveation_eye_tracked") {
      state->emulated.emplace(name);
      continue;
    }
#endif
    if ((name == pico_surface::extension && requested_extension(pico_surface::provider) &&
         pico_surface::supported(has)) ||
        (hand_joints && !available.contains(name) &&
         std::ranges::any_of(pico_hands::extensions, [&](auto e) { return name == e.name; }))) {
      state->emulated.emplace(name);
      continue;
    }
#ifdef VENTURE_TEST_XR_FALLBACKS
    if (!name.starts_with("XR_KHR_") && name != "XR_EXT_local_floor" &&
        !(name == "XR_EXT_hand_tracking" && available.contains(name) && std::getenv("VENTURE_MOCK_TRACKED_HANDS")) &&
        !(name == "XR_BD_controller_interaction" && available.contains(name)) && !emulated_extension(name)) {
      records::write("Test build: refused vendor extension " + std::string(name));
      return XR_ERROR_EXTENSION_NOT_PRESENT;
    }
#else
    if (pico && (name != pico_scene::mesh || available.contains(pico_scene::mesh_provider)) &&
        std::ranges::any_of(pico_scene::extensions, [&](const auto& e) { return name == e.name; })) {
      needs_scene = true;
      state->emulated.emplace(name);
      continue;
    }
#endif
    if (!available.contains(name) && emulated_extension(name)) state->emulated.emplace(name);
    else names.push_back(info->enabledExtensionNames[i]);
  }
  state->runtime_space_warp = std::ranges::any_of(names, [](const char* name) {
    return std::string_view(name) == "XR_FB_space_warp";
  });
  state->runtime_foveation = std::ranges::any_of(names, [](const char* name) {
    return std::string_view(name) == "XR_FB_foveation";
  });
  state->runtime_refresh = available.contains("XR_FB_display_refresh_rate") &&
      std::ranges::any_of(names, [](const char* name) { return std::string_view(name) == "XR_FB_display_refresh_rate"; });
  bool use_hand_actions = false;
#if !defined(VENTURE_TEST_XR_FALLBACKS) || defined(VENTURE_TEST_FIXED_POSE)
  auto enable = [&](const char* extension) {
    if (!available.contains(extension)) return false;
    if (std::ranges::none_of(names, [&](const char* name) { return std::string_view(name) == extension; }))
      names.push_back(extension);
    return true;
  };
#ifndef VENTURE_TEST_XR_FALLBACKS
  // Merge our PICO hand interaction bindings into the game's profile
  // suggestions via Actions::suggest when both request EXT hand interaction.
  use_hand_actions = state->emulates(pico_hands::aim) && enable("XR_EXT_hand_interaction");
  if (needs_scene)
    for (const auto* extension : pico_scene::required) enable(extension);
  if (state->emulates(pico_scene::mesh)) enable(pico_scene::mesh_provider);
#endif
  for (const auto& profile : controls::kProfiles) {
    if (controls::is_touch(profile.path)) continue;
    if (profile.extension.empty() || enable(profile.extension.data()))
      state->host_profiles.push_back(&profile);
  }
  if (state->display.rate > 0) state->runtime_refresh = enable("XR_FB_display_refresh_rate");
#endif

  XrApiLayerCreateInfo next_info = *layer_info;
  next_info.nextInfo = link->next;
  XrInstanceCreateInfo forwarded = *info;
#ifdef __ANDROID__
  XrInstanceCreateInfoAndroidKHR synthesized_android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
  bool has_android_info = false;
  for (auto* item = static_cast<const XrBaseInStructure*>(info->next); item; item = item->next) {
    if (item->type == XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR) {
      has_android_info = true;
      const auto* android_info = reinterpret_cast<const XrInstanceCreateInfoAndroidKHR*>(item);
      if (auto* app_vm = static_cast<JavaVM*>(android_info->applicationVM)) {
        install_unity_pause_bridge(app_vm);
        if (static_cast<const XrBaseInStructure*>(info->next)->type == XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR) {
          if (jobject stub_ref = android_activity::find_stub(app_vm)) {
            state->android_vm = app_vm;
            state->android_activity_ref = stub_ref;
            synthesized_android = *android_info;
            synthesized_android.applicationActivity = stub_ref;
            forwarded.next = &synthesized_android;
            records::write("shim: bound XrInstanceCreateInfoAndroidKHR to host StubActivity");
          }
        }
      }
      break;
    }
  }
  const bool android_ext_listed = std::ranges::any_of(names, [](const char* name) {
    return std::string_view(name) == XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME;
  });
  if (!android_ext_listed && available.contains(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME)) {
    if (has_android_info) {
      names.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
      records::write("shim: enabled XR_KHR_android_create_instance for runtime validation");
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
        std::string activity_class;
        jobject activity_ref = android_activity::find_resumed(app_vm, activity_class);
        if (activity_ref) {
          state->android_vm = app_vm;
          state->android_activity_ref = activity_ref;
          synthesized_android.applicationActivity = activity_ref;
        } else {
          synthesized_android.applicationActivity = ctx_ptr;
          activity_class = "Application";
        }
        synthesized_android.next = forwarded.next;
        synthesized_android.applicationVM = app_vm;
        forwarded.next = &synthesized_android;
        names.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
        records::write("shim: supplied XrInstanceCreateInfoAndroidKHR (" + activity_class +
                       ") for runtime validation");
      } else {
        records::write(std::string("shim: could not supply XrInstanceCreateInfoAndroidKHR (fn=") +
                       (get_context ? "found" : "missing") + ")");
      }
    }
  }
  auto* vm = !link->next && available.contains("XR_BD_controller_interaction") &&
                     requested_extension("XR_KHR_android_create_instance")
                 ? game_looper_vm(*info) : nullptr;
#endif
  forwarded.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
  forwarded.enabledExtensionNames = names.data();
  const auto create = [&]() -> XrResult {
#ifdef __ANDROID__
    if (vm) {
      records::write("shim: protected the Android game looper at OpenXR startup");
      XrResult result = XR_ERROR_INITIALIZATION_FAILED;
      const bool completed = android::xr_startup::on_fresh_thread(vm, [&] {
        result = link->nextCreateApiLayerInstance(&forwarded, &next_info, handle);
      });
      return completed ? result : XR_ERROR_INITIALIZATION_FAILED;
    }
#endif
    return link->nextCreateApiLayerInstance(&forwarded, &next_info, handle);
  };
  auto result = create();

  const auto requested = info->applicationInfo.apiVersion;
  if (result == XR_ERROR_API_VERSION_UNSUPPORTED && XR_VERSION_MAJOR(requested) == 1 && XR_VERSION_MINOR(requested) == 1) {
    // A 1.0 runtime: create the instance at 1.0 and answer the 1.1 core here.
    // Its XR_EXT_local_floor serves LOCAL_FLOOR where it has one.
    state->lowered = true;
    forwarded.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    const bool floor_listed = std::ranges::any_of(names, [](const char* name) {
      return std::string_view(name) == XR_EXT_LOCAL_FLOOR_EXTENSION_NAME;
    });
    if (available.contains(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME)) {
      if (!floor_listed) names.push_back(XR_EXT_LOCAL_FLOOR_EXTENSION_NAME);
      state->runtime_local_floor = true;
    }
    forwarded.enabledExtensionCount = static_cast<std::uint32_t>(names.size());
    forwarded.enabledExtensionNames = names.data();
    result = create();
  }
  if (XR_FAILED(result)) {
    std::vector<std::string_view> lacking;
    for (const char* name : names)
      if (!available.contains(name)) lacking.push_back(name);
    records::write("instance creation failed: " + records::result_name(result) +
                   "; extensions the runtime lacks: " + joined(lacking));
    return result;
  }

  state->handle = *handle;
  const auto next = state->next;
  XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
  const auto get_properties = resolve<PFN_xrGetInstanceProperties>(next, *handle, "xrGetInstanceProperties");
  const bool have_properties = get_properties && XR_SUCCEEDED(get_properties(*handle, &properties));
  const std::string_view runtime_name = have_properties ? properties.runtimeName : "";
  state->pico_runtime = runtime_name.starts_with("Pico ") || runtime_name.starts_with("PICO ");
  if (state->pico_runtime && requested_extension("XR_FB_passthrough")) {
    state->create_passthrough_layer = resolve<PFN_xrCreatePassthroughLayerFB>(next, *handle, "xrCreatePassthroughLayerFB");
    state->destroy_passthrough_layer = resolve<PFN_xrDestroyPassthroughLayerFB>(next, *handle, "xrDestroyPassthroughLayerFB");
    state->set_style = resolve<PFN_xrPassthroughLayerSetStyleFB>(next, *handle, "xrPassthroughLayerSetStyleFB");
  }
  auto& hand = state->hand_tracking;
  hand.aim = state->emulates(pico_hands::aim);
  hand.mesh = state->emulates(pico_hands::mesh);
  hand.capsules = state->emulates(pico_hands::capsules);
  if (hand.active()) {
    hand.create = resolve<PFN_xrCreateHandTrackerEXT>(next, *handle, "xrCreateHandTrackerEXT");
    hand.destroy = resolve<PFN_xrDestroyHandTrackerEXT>(next, *handle, "xrDestroyHandTrackerEXT");
    hand.locate = resolve<PFN_xrLocateHandJointsEXT>(next, *handle, "xrLocateHandJointsEXT");
  }
  state->haptics.pcm = state->emulates("XR_FB_haptic_pcm");
  state->haptics.envelope = state->emulates("XR_FB_haptic_amplitude_envelope");
  if (state->haptics.pcm || state->haptics.envelope) {
    state->haptics.vibrate = resolve<PFN_xrApplyHapticFeedback>(next, *handle, "xrApplyHapticFeedback");
    state->haptics.cancel = resolve<PFN_xrStopHapticFeedback>(next, *handle, "xrStopHapticFeedback");
  }
  // Eye crops need the actual allocation size even when the game enables
  // no resolution or foveation extensions.
  state->destroy_chain = resolve<PFN_xrDestroySwapchain>(next, *handle, "xrDestroySwapchain");
  if (requested_extension(pico_surface::provider))
    state->create_surface = resolve<CreateSurface>(next, *handle, "xrCreateSwapchainAndroidSurfaceKHR");
  const bool pico_vulkan = state->pico_runtime && available.contains("XR_FB_swapchain_update_state_vulkan") &&
      (requested_extension("XR_KHR_vulkan_enable") || requested_extension("XR_KHR_vulkan_enable2"));
  if ((pico_vulkan || state->emulates("XR_FB_foveation")) && !state->emulates("XR_FB_swapchain_update_state") &&
      requested_extension("XR_FB_swapchain_update_state")) {
    state->update_chain = resolve<PFN_xrUpdateSwapchainFB>(next, *handle, "xrUpdateSwapchainFB");
    state->read_chain = resolve<PFN_xrGetSwapchainStateFB>(next, *handle, "xrGetSwapchainStateFB");
    state->pico_sampler = pico_vulkan && state->update_chain && state->read_chain;
  }
  state->destroy_space = resolve<PFN_xrDestroySpace>(next, *handle, "xrDestroySpace");
  state->destroy_instance = resolve<PFN_xrDestroyInstance>(next, *handle, "xrDestroyInstance");
  state->create_session = resolve<PFN_xrCreateSession>(next, *handle, "xrCreateSession");
  state->destroy_session = resolve<PFN_xrDestroySession>(next, *handle, "xrDestroySession");
  state->poll = resolve<PFN_xrPollEvent>(next, *handle, "xrPollEvent");
  state->wait_frame = resolve<PFN_xrWaitFrame>(next, *handle, "xrWaitFrame");
  state->end_frame = resolve<PFN_xrEndFrame>(next, *handle, "xrEndFrame");
  state->locate_views = resolve<PFN_xrLocateViews>(next, *handle, "xrLocateViews");
  state->locate_space = resolve<PFN_xrLocateSpace>(next, *handle, "xrLocateSpace");
  state->create_reference_space = resolve<PFN_xrCreateReferenceSpace>(next, *handle, "xrCreateReferenceSpace");
  state->spatial.instance = *handle;
  state->spatial.create = state->create_reference_space;
  state->spatial.locate = state->locate_space;
  state->spatial.destroy = state->destroy_space;
  state->spatial.entities = state->emulates("XR_FB_spatial_entity");
  if (state->spatial.entities) {
    state->batch_core = requested >= XR_MAKE_VERSION(1, 1, 0);
    state->batch_khr = requested_extension("XR_KHR_locate_spaces");
    if (state->batch_core && !state->lowered)
      state->locate_many = resolve<PFN_xrLocateSpaces>(next, *handle, "xrLocateSpaces");
    if (!state->locate_many && state->batch_khr && !state->emulates("XR_KHR_locate_spaces"))
      state->locate_many = resolve<PFN_xrLocateSpaces>(next, *handle, "xrLocateSpacesKHR");
  }
  state->spatial.query = state->emulates("XR_FB_spatial_entity_query");
  state->spatial.storage = state->emulates("XR_FB_spatial_entity_storage");
  state->spatial.next = next;
  state->spatial.scene = state->emulates("XR_FB_scene");
  state->spatial.container = state->emulates("XR_FB_spatial_entity_container");
  state->spatial.capture = state->emulates("XR_FB_scene_capture");
  state->spatial.mesh = state->emulates(pico_scene::mesh);
  state->enumerate_reference_spaces =
      resolve<PFN_xrEnumerateReferenceSpaces>(next, *handle, "xrEnumerateReferenceSpaces");
  if (!state->emulates("XR_EXT_performance_settings") && requested_extension("XR_EXT_performance_settings"))
    state->set_perf_level =
        resolve<PFN_xrPerfSettingsSetPerformanceLevelEXT>(next, *handle, "xrPerfSettingsSetPerformanceLevelEXT");
  if (state->runtime_refresh) {
    state->enumerate_refresh_rates =
        resolve<PFN_xrEnumerateDisplayRefreshRatesFB>(next, *handle, "xrEnumerateDisplayRefreshRatesFB");
    state->get_refresh_rate =
        resolve<PFN_xrGetDisplayRefreshRateFB>(next, *handle, "xrGetDisplayRefreshRateFB");
    state->request_refresh_rate =
        resolve<PFN_xrRequestDisplayRefreshRateFB>(next, *handle, "xrRequestDisplayRefreshRateFB");
    state->runtime_refresh = state->enumerate_refresh_rates && state->request_refresh_rate;
  }
  if (!state->destroy_instance || !state->create_session || !state->destroy_session || !state->wait_frame ||
      (hand.active() && (!hand.create || !hand.destroy || !hand.locate)) ||
      !state->end_frame || ((state->spatial.entities || state->spatial.reads_scene() ||
                             state->spatial.mesh) && !state->destroy_space) ||
      (!state->poll && (state->spatial.entities || state->spatial.query || state->spatial.storage ||
                        state->spatial.capture || state->spatial.reads_scene() || state->spatial.mesh ||
                        state->emulates("XR_META_spatial_entity_discovery"))) ||
      !state->locate_space || !state->create_reference_space || !state->enumerate_reference_spaces) {
    if (state->destroy_instance) state->destroy_instance(*handle);
    records::write("instance creation failed: the runtime lacks a core function the layer calls");
    return XR_ERROR_INITIALIZATION_FAILED;
  }
  if (use_hand_actions) hand.actions = hands::Actions::prepare(*handle, next);
  {
    std::string line = "created";
    if (have_properties)
      line += std::string(" on ") + properties.runtimeName + " " + version_text(properties.runtimeVersion);
    if (state->lowered)
      line += std::string("; at OpenXR 1.0, the runtime's version: the layer answers xrLocateSpaces and LOCAL_FLOOR") +
              (state->runtime_local_floor ? " (with the runtime's XR_EXT_local_floor)" : " (from STAGE)");
    line += "; answered here: " + joined(state->emulated);
    if (state->runtime_refresh) line += "; refresh rates the runtime lists but refuses are granted";
    records::write(line);
  }
  std::lock_guard lock(mutex);
  newest = state.get();
  next_locate.store(newest->locate_space, std::memory_order_release);
  instances[*handle] = std::move(state);
  return XR_SUCCESS;
}
}  // namespace

std::span<const Extension> emulated_extensions() { return kEmulated; }

XrResult negotiate(const XrNegotiateLoaderInfo* loader, const char*, XrNegotiateApiLayerRequest* request) {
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
  request->getInstanceProcAddr = &get_instance_proc_addr;
  request->createApiLayerInstance = &create_api_layer_instance;
  return XR_SUCCESS;
}

Report report() {
  std::lock_guard lock(mutex);
  if (!newest) return {};
  Report result{newest->lowered, {}, newest->refresh_fallbacks.load(std::memory_order_relaxed)};
  for (const auto& name : newest->emulated) {
    if (!result.emulated.empty()) result.emulated += ',';
    result.emulated += name;
  }
  return result;
}
}  // namespace venture::quest_layer
