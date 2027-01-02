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
#ifdef __ANDROID__
#include "quest_layer/hand_mesh_profile.h"
#include <EGL/egl.h>
#endif
#ifdef VENTURE_DEBUG_INPUT
#include "quest_layer/pico_debug_hooks.h"
#endif

#include <dlfcn.h>
#include <unistd.h>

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

void load_game_settings(Instance& state, const XrInstanceCreateInfo& info) {
  const char* obb = std::getenv("VENTURE_GAME_OBB_DIR");
  if (!obb || !*obb) return;
  const auto file = std::filesystem::path(obb) / "venture-settings.json";
  std::error_code ec;
  if (!std::filesystem::exists(file, ec)) return;
  try {
    const auto settings = parse_json(paths::read(file, 256 * 1024));
    if (field(settings, "alignLocalAndFloor") == true)
      state.launch_alignment = LaunchAlignment::LocalAndFloor;
    if (field(settings, "alignStage") == true)
      state.launch_alignment = LaunchAlignment::LocalAndStage;
    if (const auto* selected = named_device_identity(str(settings, "headset")))
      state.device = selected;
    pico_log::write("Game settings loaded for " + std::string(state.device->manifest_name));
    // Venture VrApi already applies xr::apply_display_override() on the views
    // returned by xrEnumerateViewConfigurationViews; skip here to avoid double-scaling.
    const bool vrapi_host = std::string_view(info.applicationInfo.engineName) == "Venture VrApi";
    if (!vrapi_host) {
      const auto resolution = str(settings, "resolution");
      state.display = xr::parse_display_override(resolution, str(settings, "rate"));
      if (state.display.resizes())
        pico_log::write("Display resolution override: " + resolution);
    }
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
    const auto size = instance.display.resizes()
                          ? xr::override_view_size(instance.display, v)
                          : XrExtent2Di{int(v.recommendedImageRectWidth), int(v.recommendedImageRectHeight)};
    if (size.width <= 0 || size.height <= 0) return {};
    budget.width = std::max(budget.width, std::uint32_t(size.width));
    budget.height = std::max(budget.height, std::uint32_t(size.height));
  }
  budget.max_width = props.graphicsProperties.maxSwapchainImageWidth;
  budget.max_height = props.graphicsProperties.maxSwapchainImageHeight;
  return budget;
}

void forget_session_state(XrSession session, const Instance&) {
  hands::forget(session);
  input_forget_session(session);
  frame_forget_session(session);
}

// --- Instance & session lifecycle -----------------------------------------

#ifdef __ANDROID__
struct GlesAndroidBinding {
  XrStructureType type;
  const void* next;
  EGLDisplay display;
  EGLConfig config;
  EGLContext context;
};

struct EglFns {
  decltype(&::eglGetCurrentContext) get_current_context = nullptr;
  decltype(&::eglQueryContext) query_context = nullptr;
  decltype(&::eglChooseConfig) choose_config = nullptr;
  decltype(&::eglCreateContext) create_context = nullptr;
  decltype(&::eglDestroyContext) destroy_context = nullptr;
  decltype(&::eglGetError) get_error = nullptr;
  bool valid() const {
    return get_current_context && query_context && choose_config && create_context && destroy_context;
  }
};

const EglFns& load_egl_fns() {
  static const EglFns fns = [] {
    EglFns f;
    void* lib = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return f;
    f.get_current_context = reinterpret_cast<decltype(&::eglGetCurrentContext)>(dlsym(lib, "eglGetCurrentContext"));
    f.query_context = reinterpret_cast<decltype(&::eglQueryContext)>(dlsym(lib, "eglQueryContext"));
    f.choose_config = reinterpret_cast<decltype(&::eglChooseConfig)>(dlsym(lib, "eglChooseConfig"));
    f.create_context = reinterpret_cast<decltype(&::eglCreateContext)>(dlsym(lib, "eglCreateContext"));
    f.destroy_context = reinterpret_cast<decltype(&::eglDestroyContext)>(dlsym(lib, "eglDestroyContext"));
    f.get_error = reinterpret_cast<decltype(&::eglGetError)>(dlsym(lib, "eglGetError"));
    return f;
  }();
  return fns;
}

EGLContext create_shared_egl_context(const EglFns& egl, const GlesAndroidBinding& binding) {
  EGLint client_version = 3;
  if (!egl.query_context(binding.display, binding.context, EGL_CONTEXT_CLIENT_VERSION, &client_version) ||
      client_version < 2) {
    client_version = 3;
  }
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, client_version, EGL_NONE};

  auto try_create = [&](EGLConfig cfg) -> EGLContext {
    if (!cfg) return EGL_NO_CONTEXT;
    EGLContext ctx = egl.create_context(binding.display, cfg, binding.context, ctx_attrs);
    return ctx;
  };

  if (EGLContext ctx = try_create(binding.config); ctx != EGL_NO_CONTEXT) return ctx;

  EGLint config_id = 0;
  if (egl.query_context(binding.display, binding.context, EGL_CONFIG_ID, &config_id) && config_id > 0) {
    const EGLint id_attrs[] = {EGL_CONFIG_ID, config_id, EGL_NONE};
    EGLConfig cfg = nullptr;
    EGLint num = 0;
    if (egl.choose_config(binding.display, id_attrs, &cfg, 1, &num) && num > 0) {
      if (EGLContext ctx = try_create(cfg); ctx != EGL_NO_CONTEXT) return ctx;
    }
  }

  const EGLint pbuf_attrs[] = {
      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
      EGL_RENDERABLE_TYPE, client_version >= 3 ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_ES2_BIT,
      EGL_NONE};
  EGLConfig cfg = nullptr;
  EGLint num = 0;
  if (egl.choose_config(binding.display, pbuf_attrs, &cfg, 1, &num) && num > 0) {
    return try_create(cfg);
  }
  return EGL_NO_CONTEXT;
}
#endif

XRAPI_ATTR XrResult XRAPI_CALL create_session(XrInstance handle, const XrSessionCreateInfo* info, XrSession* session) {
  auto instance = find_instance(handle);
  if (!instance) return XR_ERROR_HANDLE_INVALID;
  auto result = instance->create_session(handle, info, session);
#ifdef __ANDROID__
  void* shared_egl_display = nullptr;
  void* shared_egl_context = nullptr;
  if (XR_FAILED(result) && info && info->next && session) {
    const auto* header = static_cast<const XrBaseInStructure*>(info->next);
    if (header->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR) {
      const auto* binding = reinterpret_cast<const GlesAndroidBinding*>(header);
      const auto& egl = load_egl_fns();
      if (egl.valid() && binding->display != EGL_NO_DISPLAY && binding->context != EGL_NO_CONTEXT &&
          egl.get_current_context() != binding->context) {
        EGLContext shared = create_shared_egl_context(egl, *binding);
        if (shared != EGL_NO_CONTEXT) {
          GlesAndroidBinding retry_binding = *binding;
          retry_binding.context = shared;
          XrSessionCreateInfo retry_info = *info;
          retry_info.next = &retry_binding;
          result = instance->create_session(handle, &retry_info, session);
          pico_log::write("shim: retried xrCreateSession with shared EGLContext -> " + std::to_string(result));
          if (XR_SUCCEEDED(result)) {
            shared_egl_display = binding->display;
            shared_egl_context = shared;
          } else {
            egl.destroy_context(binding->display, shared);
          }
        } else {
          const EGLint err = egl.get_error ? egl.get_error() : 0;
          pico_log::write("shim: failed to create shared EGLContext (eglError=" + std::to_string(err) + ")");
        }
      }
    }
  }
#endif
  if (XR_SUCCEEDED(result) && session) {
    static std::atomic<std::uint32_t> next_id{0};
    pico_log::write("session created");
    const auto views = info ? query_pico_views(instance->next, handle, *info) : PicoViews{};
    instance->stereo_target_created.store(false, std::memory_order_relaxed);
    if (info && instance->emulates("XR_META_recommended_layer_resolution")) {
      instance->budget = query_layer_budget(*instance, info->systemId);
      instance->predicted_time.store(0, std::memory_order_relaxed);
    }
    auto state = std::make_shared<Session>();
    state->instance = instance;
    state->views = views;
    state->id = next_id.fetch_add(1, std::memory_order_relaxed) + 1;
#ifdef __ANDROID__
    state->shared_egl_display = shared_egl_display;
    state->shared_egl_context = shared_egl_context;
#endif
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
#ifdef __ANDROID__
    if (state->shared_egl_display && state->shared_egl_context) {
      const auto& egl = load_egl_fns();
      if (egl.valid()) {
        egl.destroy_context(static_cast<EGLDisplay>(state->shared_egl_display),
                            static_cast<EGLContext>(state->shared_egl_context));
      }
      state->shared_egl_display = nullptr;
      state->shared_egl_context = nullptr;
    }
#endif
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
  if (last) input_forget_instance();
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

  if (instance.display.resizes() && name == "xrEnumerateViewConfigurationViews")
    return fn(&enumerate_views);
  if (instance.locate_views && name == "xrLocateViews") return fn(&locate_views);
  if (instance.locate_space && name == "xrLocateSpace") return fn(&locate_space);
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
  if (instance.poll && name == "xrPollEvent") return fn(&poll_event);
  if (instance.hand_tracking.active()) {
    if (instance.get_current_profile && instance.hand_interaction_profile != XR_NULL_PATH) {
      if (instance.create_action && name == "xrCreateAction") return fn(&create_action);
      if (instance.destroy_action && name == "xrDestroyAction") return fn(&destroy_action);
      if (instance.destroy_action_set && name == "xrDestroyActionSet") return fn(&destroy_action_set);
      if (instance.create_action_space && name == "xrCreateActionSpace") return fn(&create_action_space);
      if (instance.get_action_state_pose && name == "xrGetActionStatePose") return fn(&get_action_state_pose);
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
        } else {
          pico_log::write("shim: WARN find_stub returned null for XrInstanceCreateInfoAndroidKHR");
        }
      } else {
        pico_log::write("shim: WARN XrInstanceCreateInfoAndroidKHR is not head of info.next (head=" +
                        std::to_string(static_cast<int>(static_cast<const XrBaseInStructure*>(info.next)->type)) + ")");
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
  const std::string_view app_name(info->applicationInfo.applicationName);
  if ((app_name == "com.google.android.apps.youtube.vr.oculus" &&
       std::string_view(info->applicationInfo.engineName) == "Impress") ||
      app_name == "VirtualDesktop.Android")
    state->launch_alignment = LaunchAlignment::Local;
  load_game_settings(*state, *info);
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
  const bool has_hand_interaction = hand_joints && enable_if_present("XR_EXT_hand_interaction");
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
  const bool gles = available.contains("XR_FB_swapchain_update_state_opengl_es") &&
                    has_ext(*info, "XR_KHR_opengl_es_enable");
  if ((vulkan || gles) && has_ext(*info, "XR_FB_swapchain_update_state")) {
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
    resolve(next, *handle, "xrLocateSpace", hand.locate_space);
  }
  if (hand.active() && has_hand_interaction) {
    PFN_xrStringToPath to_path = nullptr;
    if (resolve(next, *handle, "xrGetCurrentInteractionProfile", state->get_current_profile) &&
        resolve(next, *handle, "xrStringToPath", to_path) &&
        XR_SUCCEEDED(to_path(*handle, "/interaction_profiles/ext/hand_interaction_ext",
                             &state->hand_interaction_profile))) {
      resolve(next, *handle, "xrCreateAction", state->create_action);
      resolve(next, *handle, "xrDestroyAction", state->destroy_action);
      resolve(next, *handle, "xrDestroyActionSet", state->destroy_action_set);
      resolve(next, *handle, "xrCreateActionSpace", state->create_action_space);
      resolve(next, *handle, "xrGetActionStatePose", state->get_action_state_pose);
    } else {
      state->get_current_profile = nullptr;
      state->hand_interaction_profile = XR_NULL_PATH;
    }
  }
#ifdef __ANDROID__
  if (hand.mesh) {
    std::string profile_dir;
    if (const char* dir = std::getenv("VENTURE_HAND_PROFILE_DIR"); dir && *dir) {
      profile_dir = dir;
    } else if (const char* obb = std::getenv("VENTURE_GAME_OBB_DIR"); obb && *obb) {
      profile_dir = (std::filesystem::path(obb) / "venture").string();
    }
    hand.mesh_profile = std::make_shared<xrdroid::HandMeshProfile>(std::move(profile_dir));
  }
#endif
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

std::shared_ptr<Instance> current_instance() {
  std::shared_lock lock(registry_mutex);
  return newest;
}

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
