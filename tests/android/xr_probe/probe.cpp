// SPDX-License-Identifier: GPL-3.0-or-later
// Self-verifying Quest 3 OpenXR probe for tools/android/xr_probe_test.py.
// Exercises Venture's quest_layer end-to-end inside the pure-offline sandbox
// on real PICO hardware without relying on any third-party Quest 3 game APK.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr const char* kTag = "VentureXrProbe";
int g_passed = 0;
int g_failed = 0;

void logf(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  __android_log_print(ANDROID_LOG_INFO, kTag, "%s", buf);
}

bool check(const char* name, bool ok, const char* detail = "") {
  if (ok) {
    ++g_passed;
    logf("PASS %s%s%s", name, detail[0] ? " " : "", detail);
  } else {
    ++g_failed;
    logf("FAIL %s%s%s", name, detail[0] ? ": " : "", detail);
  }
  return ok;
}

template <typename F>
F load_fn(PFN_xrGetInstanceProcAddr gipa, XrInstance instance, const char* name) {
  PFN_xrVoidFunction fn = nullptr;
  if (!gipa || XR_FAILED(gipa(instance, name, &fn))) return nullptr;
  return reinterpret_cast<F>(fn);
}

std::string xr_code(XrResult r) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "XrResult=%d", int(r));
  return buf;
}

std::set<std::string> collect_extensions(PFN_xrEnumerateInstanceExtensionProperties enum_ext, const char* layer) {
  std::set<std::string> out;
  std::uint32_t count = 0;
  if (!enum_ext || XR_FAILED(enum_ext(layer, 0, &count, nullptr)) || !count) return out;
  std::vector<XrExtensionProperties> props(count, {XR_TYPE_EXTENSION_PROPERTIES});
  if (XR_FAILED(enum_ext(layer, count, &count, props.data()))) return out;
  for (std::uint32_t i = 0; i < count; ++i) out.emplace(props[i].extensionName);
  return out;
}

void run_probe() {
  g_passed = 0;
  g_failed = 0;
  logf("XR_PROBE_START");

  void* loader = dlopen("libopenxr_loader.so", RTLD_NOW);
  if (!check("dlopen_loader", loader != nullptr, loader ? "" : dlerror())) {
    logf("XR_PROBE_RESULT FAIL passed=%d failed=%d", g_passed, g_failed);
    return;
  }

  auto enum_layers = reinterpret_cast<PFN_xrEnumerateApiLayerProperties>(
      dlsym(loader, "xrEnumerateApiLayerProperties"));
  auto enum_exts = reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(
      dlsym(loader, "xrEnumerateInstanceExtensionProperties"));
  auto gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(
      dlsym(loader, "xrGetInstanceProcAddr"));
  if (!check("loader_exports", enum_layers && enum_exts && gipa)) {
    logf("XR_PROBE_RESULT FAIL passed=%d failed=%d", g_passed, g_failed);
    return;
  }

  // 1. loader_layer
  bool has_layer = false;
  std::uint32_t layer_count = 0;
  if (XR_SUCCEEDED(enum_layers(0, &layer_count, nullptr)) && layer_count) {
    std::vector<XrApiLayerProperties> layers(layer_count, {XR_TYPE_API_LAYER_PROPERTIES});
    if (XR_SUCCEEDED(enum_layers(layer_count, &layer_count, layers.data()))) {
      for (std::uint32_t i = 0; i < layer_count; ++i) {
        if (std::strcmp(layers[i].layerName, "XR_APILAYER_VENTURE_quest_compat") == 0) {
          has_layer = true;
          break;
        }
      }
    }
  }
  check("loader_layer", has_layer, has_layer ? "XR_APILAYER_VENTURE_quest_compat" : "missing");

  // 2. create_instance WITHOUT XrInstanceCreateInfoAndroidKHR (verifies synthesis + StubActivity bind)
  auto available = collect_extensions(enum_exts, nullptr);
  for (const auto& e : collect_extensions(enum_exts, "XR_APILAYER_VENTURE_quest_compat"))
    available.insert(e);

  constexpr const char* kWanted[] = {
      "XR_KHR_opengl_es_enable",
      "XR_EXT_local_floor",
      "XR_FB_display_refresh_rate",
      "XR_EXT_performance_settings",
      "XR_FB_color_space",
      "XR_FB_passthrough",
      "XR_FB_foveation",
      "XR_FB_foveation_configuration",
      "XR_META_headset_id",
      "XR_META_performance_metrics",
      "XR_META_recommended_layer_resolution",
      "XR_META_boundary_visibility",
      "XR_META_foveation_eye_tracked",
      "XR_EXT_hand_tracking",
      "XR_FB_hand_tracking_aim",
      "XR_FB_hand_tracking_mesh",
      "XR_FB_hand_tracking_capsules",
      "XR_FB_touch_controller_pro",
      "XR_META_touch_controller_plus",
      "XR_FB_haptic_pcm",
      "XR_FB_haptic_amplitude_envelope",
      "XR_KHR_android_thread_settings",
      "XR_KHR_composition_layer_depth",
      "XR_FB_composition_layer_depth_test",
  };
  constexpr const char* kRequired[] = {
      "XR_KHR_opengl_es_enable",
      "XR_META_headset_id",
      "XR_FB_passthrough",
      "XR_EXT_performance_settings",
      "XR_FB_display_refresh_rate",
  };
  std::string missing_req;
  for (const char* req : kRequired) {
    if (!available.contains(req)) {
      if (!missing_req.empty()) missing_req += ",";
      missing_req += req;
    }
  }
  check("required_extensions_advertised", missing_req.empty(), missing_req.c_str());

  std::vector<const char*> enabled;
  for (const char* ext : kWanted) {
    if (available.contains(ext)) enabled.push_back(ext);
  }
  const auto has_enabled = [&](std::string_view name) {
    return std::ranges::any_of(enabled, [&](const char* e) { return name == e; });
  };

  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strcpy(ci.applicationInfo.applicationName, "VentureXrProbe");
  ci.applicationInfo.applicationVersion = 1;
  std::strcpy(ci.applicationInfo.engineName, "Unity");
  ci.applicationInfo.engineVersion = 1;
  ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 53);
  ci.enabledExtensionCount = static_cast<std::uint32_t>(enabled.size());
  ci.enabledExtensionNames = enabled.data();

  auto xrCreateInstanceFn = load_fn<PFN_xrCreateInstance>(gipa, XR_NULL_HANDLE, "xrCreateInstance");
  XrInstance instance = XR_NULL_HANDLE;
  const XrResult ci_res = xrCreateInstanceFn ? xrCreateInstanceFn(&ci, &instance) : XR_ERROR_FUNCTION_UNSUPPORTED;
  std::string ci_detail = "exts=" + std::to_string(enabled.size()) + " " + xr_code(ci_res);
  if (!check("create_instance", XR_SUCCEEDED(ci_res) && instance != XR_NULL_HANDLE, ci_detail.c_str())) {
    logf("XR_PROBE_RESULT FAIL passed=%d failed=%d", g_passed, g_failed);
    return;
  }

  auto xrDestroyInstanceFn = load_fn<PFN_xrDestroyInstance>(gipa, instance, "xrDestroyInstance");
  auto xrGetInstancePropertiesFn = load_fn<PFN_xrGetInstanceProperties>(gipa, instance, "xrGetInstanceProperties");
  auto xrGetSystemFn = load_fn<PFN_xrGetSystem>(gipa, instance, "xrGetSystem");
  auto xrGetSystemPropertiesFn = load_fn<PFN_xrGetSystemProperties>(gipa, instance, "xrGetSystemProperties");
  auto xrStringToPathFn = load_fn<PFN_xrStringToPath>(gipa, instance, "xrStringToPath");

  // 3. instance_identity
  XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
  const XrResult ip_res = xrGetInstancePropertiesFn ? xrGetInstancePropertiesFn(instance, &ip) : XR_ERROR_FUNCTION_UNSUPPORTED;
  check("instance_identity", XR_SUCCEEDED(ip_res) && std::strcmp(ip.runtimeName, "Oculus") == 0,
        XR_SUCCEEDED(ip_res) ? ip.runtimeName : xr_code(ip_res).c_str());

  // 4. system_properties
  XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
  XrSystemId system = XR_NULL_SYSTEM_ID;
  const XrResult gs_res = xrGetSystemFn ? xrGetSystemFn(instance, &sgi, &system) : XR_ERROR_FUNCTION_UNSUPPORTED;
  if (!check("get_system", XR_SUCCEEDED(gs_res) && system != XR_NULL_SYSTEM_ID, xr_code(gs_res).c_str())) {
    if (xrDestroyInstanceFn) xrDestroyInstanceFn(instance);
    logf("XR_PROBE_RESULT FAIL passed=%d failed=%d", g_passed, g_failed);
    return;
  }

  XrSystemHeadsetIdPropertiesMETA headset_id{XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META};
  XrSystemBoundaryVisibilityPropertiesMETA boundary_props{XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META, &headset_id};
  XrSystemFoveationEyeTrackedPropertiesMETA eye_fov_props{XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META, &boundary_props};
  XrSystemColorSpacePropertiesFB color_props{XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB, &eye_fov_props};
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &color_props};
  const XrResult sp_res = xrGetSystemPropertiesFn ? xrGetSystemPropertiesFn(instance, system, &sp) : XR_ERROR_FUNCTION_UNSUPPORTED;
  const bool sp_ok = XR_SUCCEEDED(sp_res) && sp.vendorId == 0x2833 &&
                     std::string_view(sp.systemName).find("Quest") != std::string_view::npos &&
                     (!has_enabled("XR_META_boundary_visibility") || boundary_props.supportsBoundaryVisibility == XR_TRUE) &&
                     (!has_enabled("XR_META_foveation_eye_tracked") || eye_fov_props.supportsFoveationEyeTracked == XR_FALSE);
  char sp_detail[200];
  std::snprintf(sp_detail, sizeof(sp_detail), "vendor=0x%x name=%s boundary=%u eyeFov=%u %s",
                sp.vendorId, sp.systemName, boundary_props.supportsBoundaryVisibility,
                eye_fov_props.supportsFoveationEyeTracked, xr_code(sp_res).c_str());
  check("system_properties", sp_ok, sp_detail);

  // 5. profile_translation
  auto xrCreateActionSetFn = load_fn<PFN_xrCreateActionSet>(gipa, instance, "xrCreateActionSet");
  auto xrDestroyActionSetFn = load_fn<PFN_xrDestroyActionSet>(gipa, instance, "xrDestroyActionSet");
  auto xrCreateActionFn = load_fn<PFN_xrCreateAction>(gipa, instance, "xrCreateAction");
  auto xrSuggestFn = load_fn<PFN_xrSuggestInteractionProfileBindings>(gipa, instance, "xrSuggestInteractionProfileBindings");
  XrActionSet action_set = XR_NULL_HANDLE;
  XrAction aim_action = XR_NULL_HANDLE, trigger_action = XR_NULL_HANDLE, haptic_action = XR_NULL_HANDLE;
  bool prof_ok = false;
  std::string prof_detail;
  if (xrCreateActionSetFn && xrCreateActionFn && xrSuggestFn && xrStringToPathFn) {
    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(asci.actionSetName, "probe_actions");
    std::strcpy(asci.localizedActionSetName, "Probe Actions");
    if (XR_SUCCEEDED(xrCreateActionSetFn(instance, &asci, &action_set))) {
      XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
      aci.actionType = XR_ACTION_TYPE_POSE_INPUT;
      std::strcpy(aci.actionName, "aim_pose");
      std::strcpy(aci.localizedActionName, "Aim Pose");
      const XrResult r1 = xrCreateActionFn(action_set, &aci, &aim_action);
      aci.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
      std::strcpy(aci.actionName, "trigger");
      std::strcpy(aci.localizedActionName, "Trigger");
      const XrResult r2 = xrCreateActionFn(action_set, &aci, &trigger_action);
      aci.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
      std::strcpy(aci.actionName, "haptic");
      std::strcpy(aci.localizedActionName, "Haptic");
      const XrResult r3 = xrCreateActionFn(action_set, &aci, &haptic_action);
      if (XR_SUCCEEDED(r1) && XR_SUCCEEDED(r2) && XR_SUCCEEDED(r3)) {
        auto to_path = [&](const char* s) {
          XrPath p = XR_NULL_PATH;
          xrStringToPathFn(instance, s, &p);
          return p;
        };
        XrActionSuggestedBinding bindings[] = {
            {aim_action, to_path("/user/hand/right/input/aim/pose")},
            {trigger_action, to_path("/user/hand/right/input/trigger/value")},
            {haptic_action, to_path("/user/hand/right/output/haptic")},
            {aim_action, to_path("/user/hand/left/input/aim/pose")},
            {trigger_action, to_path("/user/hand/left/input/trigger/value")},
            {haptic_action, to_path("/user/hand/left/output/haptic")},
        };
        const char* profiles[] = {
            "/interaction_profiles/oculus/touch_controller",
            "/interaction_profiles/meta/touch_controller_plus",
            "/interaction_profiles/facebook/touch_controller_pro",
        };
        prof_ok = true;
        for (const char* pname : profiles) {
          XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr,
                                                  to_path(pname), 6, bindings};
          const XrResult sr = xrSuggestFn(instance, &sb);
          if (XR_FAILED(sr)) {
            prof_ok = false;
            prof_detail += std::string(pname) + "=" + xr_code(sr) + " ";
          }
        }
      } else {
        prof_detail = "createAction failed";
      }
    } else {
      prof_detail = "createActionSet failed";
    }
  } else {
    prof_detail = "missing action fns";
  }
  check("profile_translation", prof_ok, prof_detail.c_str());

  // 6. egl_session
  EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  EGLConfig config = nullptr;
  EGLContext context = EGL_NO_CONTEXT;
  EGLSurface surface = EGL_NO_SURFACE;
  EGLint num_cfg = 0;
  const EGLint cfg_attrs[] = {
      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT | EGL_WINDOW_BIT,
      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
      EGL_NONE,
  };
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  const EGLint pb_attrs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
  const bool egl_ok = display != EGL_NO_DISPLAY && eglInitialize(display, nullptr, nullptr) &&
                      eglChooseConfig(display, cfg_attrs, &config, 1, &num_cfg) && num_cfg > 0 &&
                      (context = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx_attrs)) != EGL_NO_CONTEXT &&
                      (surface = eglCreatePbufferSurface(display, config, pb_attrs)) != EGL_NO_SURFACE &&
                      eglMakeCurrent(display, surface, surface, context);

  auto xrGetGlesReqs = load_fn<PFN_xrGetOpenGLESGraphicsRequirementsKHR>(gipa, instance, "xrGetOpenGLESGraphicsRequirementsKHR");
  XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
  if (xrGetGlesReqs) xrGetGlesReqs(instance, system, &reqs);

  auto xrCreateSessionFn = load_fn<PFN_xrCreateSession>(gipa, instance, "xrCreateSession");
  auto xrDestroySessionFn = load_fn<PFN_xrDestroySession>(gipa, instance, "xrDestroySession");
  XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr,
                                              display, config, context};
  XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
  XrSession session = XR_NULL_HANDLE;
  const XrResult sess_res = (egl_ok && xrCreateSessionFn) ? xrCreateSessionFn(instance, &sci, &session) : XR_ERROR_INITIALIZATION_FAILED;
  if (!check("egl_session", egl_ok && XR_SUCCEEDED(sess_res) && session != XR_NULL_HANDLE, xr_code(sess_res).c_str())) {
    if (action_set && xrDestroyActionSetFn) xrDestroyActionSetFn(action_set);
    if (xrDestroyInstanceFn) xrDestroyInstanceFn(instance);
    if (display != EGL_NO_DISPLAY) {
      eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
      if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
      if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
      eglTerminate(display);
    }
    logf("XR_PROBE_RESULT FAIL passed=%d failed=%d", g_passed, g_failed);
    return;
  }

  // 7. refresh_and_perf
  auto get_rate = load_fn<PFN_xrGetDisplayRefreshRateFB>(gipa, instance, "xrGetDisplayRefreshRateFB");
  auto set_perf = load_fn<PFN_xrPerfSettingsSetPerformanceLevelEXT>(gipa, instance, "xrPerfSettingsSetPerformanceLevelEXT");
  bool rate_ok = get_rate != nullptr;
  float first_rate = 0.0f;
  for (int i = 0; rate_ok && i < 20; ++i) {
    float r = 0.0f;
    if (XR_FAILED(get_rate(session, &r)) || r <= 30.0f) rate_ok = false;
    else if (i == 0) first_rate = r;
    else if (std::fabs(r - first_rate) > 0.5f) rate_ok = false;
  }
  bool perf_ok = set_perf != nullptr;
  for (int i = 0; perf_ok && i < 20; ++i) {
    if (XR_FAILED(set_perf(session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT)) ||
        XR_FAILED(set_perf(session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT)))
      perf_ok = false;
  }
  char rp_detail[96];
  std::snprintf(rp_detail, sizeof(rp_detail), "rate=%.1fHz perfCalls=20x2", first_rate);
  check("refresh_and_perf", rate_ok && perf_ok, rp_detail);

  // 8. color_metrics_boundary_foveation_thread_haptics
  bool ext_ok = true;
  std::string ext_fail;
  auto note_fail = [&](const char* what, XrResult r) {
    ext_ok = false;
    ext_fail += std::string(what) + "=" + xr_code(r) + " ";
  };

  auto enum_colors = load_fn<PFN_xrEnumerateColorSpacesFB>(gipa, instance, "xrEnumerateColorSpacesFB");
  auto set_color = load_fn<PFN_xrSetColorSpaceFB>(gipa, instance, "xrSetColorSpaceFB");
  if (enum_colors && set_color) {
    std::uint32_t cc = 0;
    const XrResult r1 = enum_colors(session, 0, &cc, nullptr);
    const XrResult r2 = set_color(session, XR_COLOR_SPACE_REC709_FB);
    if (XR_FAILED(r1) || !cc) note_fail("enumColors", r1);
    if (XR_FAILED(r2)) note_fail("setColor", r2);
  } else {
    note_fail("colorFns", XR_ERROR_FUNCTION_UNSUPPORTED);
  }

  auto set_metrics = load_fn<PFN_xrSetPerformanceMetricsStateMETA>(gipa, instance, "xrSetPerformanceMetricsStateMETA");
  auto get_metrics = load_fn<PFN_xrGetPerformanceMetricsStateMETA>(gipa, instance, "xrGetPerformanceMetricsStateMETA");
  auto list_metrics = load_fn<PFN_xrEnumeratePerformanceMetricsCounterPathsMETA>(gipa, instance, "xrEnumeratePerformanceMetricsCounterPathsMETA");
  auto query_metric = load_fn<PFN_xrQueryPerformanceMetricsCounterMETA>(gipa, instance, "xrQueryPerformanceMetricsCounterMETA");
  if (set_metrics && get_metrics && list_metrics && query_metric) {
    XrPerformanceMetricsStateMETA ms{XR_TYPE_PERFORMANCE_METRICS_STATE_META, nullptr, XR_TRUE};
    XrPerformanceMetricsStateMETA mg{XR_TYPE_PERFORMANCE_METRICS_STATE_META};
    std::uint32_t mc = 0;
    if (XR_FAILED(set_metrics(session, &ms))) note_fail("setMetrics", XR_ERROR_RUNTIME_FAILURE);
    if (XR_FAILED(get_metrics(session, &mg)) || mg.enabled != XR_TRUE) note_fail("getMetrics", XR_ERROR_RUNTIME_FAILURE);
    if (XR_SUCCEEDED(list_metrics(instance, 0, &mc, nullptr)) && mc > 0) {
      std::vector<XrPath> paths(mc);
      if (XR_SUCCEEDED(list_metrics(instance, mc, &mc, paths.data()))) {
        XrPerformanceMetricsCounterMETA counter{XR_TYPE_PERFORMANCE_METRICS_COUNTER_META};
        const XrResult qr = query_metric(session, paths[0], &counter);
        if (XR_FAILED(qr)) note_fail("queryMetric", qr);
      } else {
        note_fail("listMetricsData", XR_ERROR_RUNTIME_FAILURE);
      }
    } else {
      note_fail("listMetricsCount", XR_ERROR_RUNTIME_FAILURE);
    }
  } else {
    note_fail("metricFns", XR_ERROR_FUNCTION_UNSUPPORTED);
  }

  auto req_boundary = load_fn<PFN_xrRequestBoundaryVisibilityMETA>(gipa, instance, "xrRequestBoundaryVisibilityMETA");
  if (req_boundary) {
    const XrResult b1 = req_boundary(session, XR_BOUNDARY_VISIBILITY_NOT_SUPPRESSED_META);
    const XrResult b2 = req_boundary(session, XR_BOUNDARY_VISIBILITY_SUPPRESSED_META);
    if (b1 != XR_SUCCESS) note_fail("boundaryAllow", b1);
    if (b2 != XR_BOUNDARY_VISIBILITY_SUPPRESSION_NOT_ALLOWED_META) note_fail("boundaryDeny", b2);
  } else {
    note_fail("boundaryFn", XR_ERROR_FUNCTION_UNSUPPORTED);
  }

  if (has_enabled("XR_META_foveation_eye_tracked")) {
    auto get_eye_fov = load_fn<PFN_xrGetFoveationEyeTrackedStateMETA>(gipa, instance, "xrGetFoveationEyeTrackedStateMETA");
    if (get_eye_fov) {
      XrFoveationEyeTrackedStateMETA efs{XR_TYPE_FOVEATION_EYE_TRACKED_STATE_META};
      const XrResult er = get_eye_fov(session, &efs);
      if (XR_FAILED(er) || efs.flags != 0) note_fail("eyeFoveation", er);
    } else {
      note_fail("eyeFovFn", XR_ERROR_FUNCTION_UNSUPPORTED);
    }
  }

  if (has_enabled("XR_KHR_android_thread_settings")) {
    auto set_thread = load_fn<PFN_xrSetAndroidApplicationThreadKHR>(gipa, instance, "xrSetAndroidApplicationThreadKHR");
    if (set_thread) {
      const XrResult tr = set_thread(session, XR_ANDROID_THREAD_TYPE_RENDERER_MAIN_KHR, 0);
      if (XR_FAILED(tr)) note_fail("androidThread", tr);
    } else {
      note_fail("androidThreadFn", XR_ERROR_FUNCTION_UNSUPPORTED);
    }
  }

  if (has_enabled("XR_FB_haptic_pcm") && haptic_action) {
    auto get_sr = load_fn<PFN_xrGetDeviceSampleRateFB>(gipa, instance, "xrGetDeviceSampleRateFB");
    if (get_sr) {
      XrHapticActionInfo hai{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, haptic_action, XR_NULL_PATH};
      XrDevicePcmSampleRateStateFB sr{XR_TYPE_DEVICE_PCM_SAMPLE_RATE_STATE_FB};
      const XrResult srr = get_sr(session, &hai, &sr);
      if (XR_FAILED(srr) || std::fabs(sr.sampleRate - 250.0f) > 0.1f) note_fail("hapticSampleRate", srr);
    } else {
      note_fail("hapticSampleRateFn", XR_ERROR_FUNCTION_UNSUPPORTED);
    }
  }
  check("color_metrics_boundary_foveation_thread_haptics", ext_ok, ext_fail.c_str());

  // 9. spaces_and_hands
  auto create_space = load_fn<PFN_xrCreateReferenceSpace>(gipa, instance, "xrCreateReferenceSpace");
  auto destroy_space = load_fn<PFN_xrDestroySpace>(gipa, instance, "xrDestroySpace");
  XrSpace local_space = XR_NULL_HANDLE, stage_space = XR_NULL_HANDLE;
  XrSpace floor_space = XR_NULL_HANDLE, raw_space = XR_NULL_HANDLE, legacy_floor_space = XR_NULL_HANDLE;
  const XrPosef identity{{0, 0, 0, 1}, {0, 0, 0}};
  auto make_space = [&](XrReferenceSpaceType t, XrSpace* out) {
    XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, t, identity};
    return create_space ? create_space(session, &rsci, out) : XR_ERROR_FUNCTION_UNSUPPORTED;
  };
  bool spaces_ok = XR_SUCCEEDED(make_space(XR_REFERENCE_SPACE_TYPE_LOCAL, &local_space)) &&
                   XR_SUCCEEDED(make_space(XR_REFERENCE_SPACE_TYPE_STAGE, &stage_space)) &&
                   XR_SUCCEEDED(make_space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR, &floor_space)) &&
                   XR_SUCCEEDED(make_space(static_cast<XrReferenceSpaceType>(1000043000), &raw_space)) &&
                   XR_SUCCEEDED(make_space(static_cast<XrReferenceSpaceType>(1000043001), &legacy_floor_space));
  bool hands_ok = true;
  if (has_enabled("XR_EXT_hand_tracking")) {
    auto create_ht = load_fn<PFN_xrCreateHandTrackerEXT>(gipa, instance, "xrCreateHandTrackerEXT");
    auto destroy_ht = load_fn<PFN_xrDestroyHandTrackerEXT>(gipa, instance, "xrDestroyHandTrackerEXT");
    auto locate_ht = load_fn<PFN_xrLocateHandJointsEXT>(gipa, instance, "xrLocateHandJointsEXT");
    if (create_ht && destroy_ht && locate_ht && local_space) {
      for (XrHandEXT h : {XR_HAND_LEFT_EXT, XR_HAND_RIGHT_EXT}) {
        XrHandTrackerCreateInfoEXT htci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr, h, XR_HAND_JOINT_SET_DEFAULT_EXT};
        XrHandTrackerEXT tracker = XR_NULL_HANDLE;
        if (XR_FAILED(create_ht(session, &htci, &tracker))) {
          hands_ok = false;
          continue;
        }
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT]{};
        XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
        XrHandTrackingScaleFB scale{XR_TYPE_HAND_TRACKING_SCALE_FB, &aim};
        XrHandTrackingCapsulesStateFB caps{XR_TYPE_HAND_TRACKING_CAPSULES_STATE_FB, &scale};
        XrHandJointLocationsEXT locs{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, &caps, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, joints};
        XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, local_space, 1000000000LL};
        if (XR_FAILED(locate_ht(tracker, &li, &locs))) hands_ok = false;
        destroy_ht(tracker);
      }
    } else {
      hands_ok = false;
    }
  }
  check("spaces_and_hands", spaces_ok && hands_ok,
        spaces_ok ? (hands_ok ? "" : "hand tracking failed") : "reference spaces failed");

  // 10. swapchain_passthrough_resolution + frame loop
  auto enum_formats = load_fn<PFN_xrEnumerateSwapchainFormats>(gipa, instance, "xrEnumerateSwapchainFormats");
  auto create_sc = load_fn<PFN_xrCreateSwapchain>(gipa, instance, "xrCreateSwapchain");
  auto destroy_sc = load_fn<PFN_xrDestroySwapchain>(gipa, instance, "xrDestroySwapchain");
  auto enum_sc_imgs = load_fn<PFN_xrEnumerateSwapchainImages>(gipa, instance, "xrEnumerateSwapchainImages");
  auto acquire_img = load_fn<PFN_xrAcquireSwapchainImage>(gipa, instance, "xrAcquireSwapchainImage");
  auto wait_img = load_fn<PFN_xrWaitSwapchainImage>(gipa, instance, "xrWaitSwapchainImage");
  auto release_img = load_fn<PFN_xrReleaseSwapchainImage>(gipa, instance, "xrReleaseSwapchainImage");
  auto create_pt = load_fn<PFN_xrCreatePassthroughFB>(gipa, instance, "xrCreatePassthroughFB");
  auto destroy_pt = load_fn<PFN_xrDestroyPassthroughFB>(gipa, instance, "xrDestroyPassthroughFB");
  auto create_pt_layer = load_fn<PFN_xrCreatePassthroughLayerFB>(gipa, instance, "xrCreatePassthroughLayerFB");
  auto destroy_pt_layer = load_fn<PFN_xrDestroyPassthroughLayerFB>(gipa, instance, "xrDestroyPassthroughLayerFB");
  auto set_pt_style = load_fn<PFN_xrPassthroughLayerSetStyleFB>(gipa, instance, "xrPassthroughLayerSetStyleFB");
  auto poll_event = load_fn<PFN_xrPollEvent>(gipa, instance, "xrPollEvent");
  auto begin_session = load_fn<PFN_xrBeginSession>(gipa, instance, "xrBeginSession");
  auto end_session = load_fn<PFN_xrEndSession>(gipa, instance, "xrEndSession");
  auto wait_frame = load_fn<PFN_xrWaitFrame>(gipa, instance, "xrWaitFrame");
  auto begin_frame = load_fn<PFN_xrBeginFrame>(gipa, instance, "xrBeginFrame");
  auto end_frame = load_fn<PFN_xrEndFrame>(gipa, instance, "xrEndFrame");
  auto locate_views = load_fn<PFN_xrLocateViews>(gipa, instance, "xrLocateViews");
  auto rec_res = load_fn<PFN_xrGetRecommendedLayerResolutionMETA>(gipa, instance, "xrGetRecommendedLayerResolutionMETA");

  int64_t chosen_format = GL_RGBA8;
  std::uint32_t fmt_count = 0;
  if (enum_formats && XR_SUCCEEDED(enum_formats(session, 0, &fmt_count, nullptr)) && fmt_count) {
    std::vector<int64_t> fmts(fmt_count);
    if (XR_SUCCEEDED(enum_formats(session, fmt_count, &fmt_count, fmts.data()))) {
      if (std::ranges::find(fmts, int64_t(GL_RGBA8)) != fmts.end()) chosen_format = GL_RGBA8;
      else if (std::ranges::find(fmts, int64_t(GL_SRGB8_ALPHA8)) != fmts.end()) chosen_format = GL_SRGB8_ALPHA8;
      else chosen_format = fmts[0];
    }
  }

  constexpr std::uint32_t kSide = 512;
  XrSwapchainCreateInfo scci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
  scci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
  scci.format = chosen_format;
  scci.sampleCount = 1;
  scci.width = kSide;
  scci.height = kSide;
  scci.faceCount = 1;
  scci.arraySize = 2;
  scci.mipCount = 1;

  XrSwapchain swapchain = XR_NULL_HANDLE;
  const XrResult sc_res = create_sc ? create_sc(session, &scci, &swapchain) : XR_ERROR_FUNCTION_UNSUPPORTED;
  check("create_swapchain", XR_SUCCEEDED(sc_res) && swapchain != XR_NULL_HANDLE, xr_code(sc_res).c_str());

  std::vector<XrSwapchainImageOpenGLESKHR> images;
  if (swapchain && enum_sc_imgs) {
    std::uint32_t ic = 0;
    if (XR_SUCCEEDED(enum_sc_imgs(swapchain, 0, &ic, nullptr)) && ic) {
      images.resize(ic, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
      enum_sc_imgs(swapchain, ic, &ic, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));
    }
  }

  XrPassthroughFB pt = XR_NULL_HANDLE;
  XrPassthroughLayerFB pt_layer = XR_NULL_HANDLE;
  bool pt_ok = false;
  std::string pt_detail;
  if (create_pt && create_pt_layer && set_pt_style) {
    XrPassthroughCreateInfoFB pci{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB, nullptr, XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB};
    const XrResult r1 = create_pt(session, &pci, &pt);
    if (XR_SUCCEEDED(r1) && pt) {
      XrPassthroughLayerCreateInfoFB plci{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB, nullptr, pt,
                                          XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB,
                                          XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB};
      const XrResult r2 = create_pt_layer(session, &plci, &pt_layer);
      if (XR_SUCCEEDED(r2) && pt_layer) {
        XrPassthroughStyleFB style{XR_TYPE_PASSTHROUGH_STYLE_FB, nullptr, 1.0f, {0, 0, 0, 0}};
        const XrResult r3 = set_pt_style(pt_layer, &style);
        pt_ok = XR_SUCCEEDED(r3);
        if (!pt_ok) pt_detail = "setStyle " + xr_code(r3);
      } else {
        pt_detail = "createLayer " + xr_code(r2);
      }
    } else {
      pt_detail = "createPT " + xr_code(r1);
    }
  }
  check("passthrough_setup", pt_ok, pt_detail.c_str());

  // Wait for XR_SESSION_STATE_READY
  bool began = false;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (!began && std::chrono::steady_clock::now() < deadline) {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (poll_event && poll_event(instance, &ev) == XR_SUCCESS) {
      if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
        const auto* st = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
        if (st->state == XR_SESSION_STATE_READY && begin_session) {
          XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
          began = XR_SUCCEEDED(begin_session(session, &sbi));
        }
      }
      ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    if (!began) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  check("session_begin", began);

  bool rec_ok = false, frames_ok = began && swapchain && !images.empty() && local_space;
  bool parallel_ok = true;
  float max_cant_deg = -1.0f;
  int rendered_frames = 0;
  XrSpace temp_space = XR_NULL_HANDLE;
  bool temp_retired = false;

  GLuint fbo = 0;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);

  for (int iter = 0; frames_ok && iter < 35 && rendered_frames < 10; ++iter) {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (poll_event && poll_event(instance, &ev) == XR_SUCCESS) ev = {XR_TYPE_EVENT_DATA_BUFFER};

    XrFrameState fs{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(wait_frame(session, nullptr, &fs))) {
      frames_ok = false;
      break;
    }
    if (XR_FAILED(begin_frame(session, nullptr))) {
      frames_ok = false;
      break;
    }

    std::vector<const XrCompositionLayerBaseHeader*> layers;
    XrCompositionLayerPassthroughFB pt_comp{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB, nullptr,
                                            0, XR_NULL_HANDLE, pt_layer};
    XrCompositionLayerProjectionView proj_views[2]{
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
        {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
    };
    XrCompositionLayerDepthTestFB depth_test{XR_TYPE_COMPOSITION_LAYER_DEPTH_TEST_FB};
    depth_test.depthMask = XR_TRUE;
    depth_test.compareOp = XR_COMPARE_OP_LESS_OR_EQUAL_FB;
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};

    if (fs.shouldRender) {
      ++rendered_frames;
      XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                           fs.predictedDisplayTime, local_space};
      XrViewState vs{XR_TYPE_VIEW_STATE};
      XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
      std::uint32_t vc = 0;
      if (XR_SUCCEEDED(locate_views(session, &vli, &vs, 2, &vc, views)) && vc == 2 &&
          (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        const auto& l = views[0].pose.orientation;
        const auto& r = views[1].pose.orientation;
        const float dot = std::min(1.0f, std::fabs(l.x * r.x + l.y * r.y + l.z * r.z + l.w * r.w));
        const float cant_deg = 2.0f * std::acos(dot) * (180.0f / 3.14159265f);
        if (cant_deg > max_cant_deg) max_cant_deg = cant_deg;
        if (cant_deg >= 0.1f) parallel_ok = false;
      }

      std::uint32_t idx = 0;
      XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
      if (XR_FAILED(acquire_img(swapchain, nullptr, &idx)) || XR_FAILED(wait_img(swapchain, &wi))) {
        frames_ok = false;
        break;
      }
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, images[idx].image, 0, 0);
      glClearColor(0.05f, 0.25f, 0.45f, 0.85f);
      glClear(GL_COLOR_BUFFER_BIT);
      glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, images[idx].image, 0, 1);
      glClearColor(0.45f, 0.20f, 0.05f, 0.85f);
      glClear(GL_COLOR_BUFFER_BIT);
      glFlush();
      if (XR_FAILED(release_img(swapchain, nullptr))) {
        frames_ok = false;
        break;
      }

      XrSpace frame_space = local_space;
      if (rendered_frames == 3 && create_space) {
        if (XR_SUCCEEDED(make_space(XR_REFERENCE_SPACE_TYPE_LOCAL, &temp_space)))
          frame_space = temp_space;
      } else if (rendered_frames == 4 && temp_space) {
        frame_space = temp_space;
      }

      for (std::uint32_t e = 0; e < 2; ++e) {
        proj_views[e].pose = views[e].pose;
        if (proj_views[e].pose.orientation.w == 0.0f && proj_views[e].pose.orientation.x == 0.0f &&
            proj_views[e].pose.orientation.y == 0.0f && proj_views[e].pose.orientation.z == 0.0f) {
          proj_views[e].pose.orientation.w = 1.0f;
        }
        proj_views[e].fov = views[e].fov;
        if (proj_views[e].fov.angleRight == proj_views[e].fov.angleLeft) {
          proj_views[e].fov = {-0.7f, 0.7f, 0.7f, -0.7f};
        }
        proj_views[e].subImage = {swapchain, {{0, 0}, {int32_t(kSide), int32_t(kSide)}}, e};
      }
      if (rendered_frames == 2) {
        // Trigger FrameCrops clipping + ProjectionDepth stripping.
        proj_views[0].subImage.imageRect.extent.width = int32_t(kSide + 8);
        proj.next = &depth_test;
      }
      proj.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
      proj.space = frame_space;
      proj.viewCount = 2;
      proj.views = proj_views;

      if (rendered_frames == 1 && rec_res) {
        XrRecommendedLayerResolutionGetInfoMETA rgi{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META, nullptr,
                                                    reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj),
                                                    fs.predictedDisplayTime};
        XrRecommendedLayerResolutionMETA rro{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
        rec_ok = XR_SUCCEEDED(rec_res(session, &rgi, &rro)) && rro.isValid == XR_TRUE &&
                 rro.recommendedImageDimensions.width > 0 && rro.recommendedImageDimensions.height > 0;
      }

      if (pt_layer) layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&pt_comp));
      layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj));
    }

    XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO, nullptr, fs.predictedDisplayTime,
                       XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND,
                       static_cast<std::uint32_t>(layers.size()), layers.empty() ? nullptr : layers.data()};
    const XrResult ef_res = end_frame(session, &fei);
    if (XR_FAILED(ef_res)) {
      logf("endFrame failed at iter=%d rendered=%d %s", iter, rendered_frames, xr_code(ef_res).c_str());
      frames_ok = false;
      break;
    }
    if (rendered_frames == 3 && temp_space && !temp_retired && destroy_space) {
      // Retire temp_space while frame 4 will still reference it (exercises deferred collect_spaces).
      destroy_space(temp_space);
      temp_retired = true;
    }
  }
  glDeleteFramebuffers(1, &fbo);

  check("recommended_resolution", rec_ok);
  char cant_buf[64];
  std::snprintf(cant_buf, sizeof(cant_buf), "maxCant=%.3fdeg", max_cant_deg);
  check("parallel_stereo_views", parallel_ok && max_cant_deg >= 0.0f, cant_buf);
  char frm_buf[64];
  std::snprintf(frm_buf, sizeof(frm_buf), "rendered=%d", rendered_frames);
  check("frame_loop_passthrough_and_crops", frames_ok && rendered_frames >= 5, frm_buf);

  // 11. teardown
  auto request_exit = load_fn<PFN_xrRequestExitSession>(gipa, instance, "xrRequestExitSession");
  if (began && request_exit && end_session) {
    request_exit(session);
    auto exit_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool stopping = false;
    while (!stopping && std::chrono::steady_clock::now() < exit_deadline) {
      XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
      while (poll_event && poll_event(instance, &ev) == XR_SUCCESS) {
        if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
          const auto* st = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
          if (st->state == XR_SESSION_STATE_STOPPING) {
            stopping = true;
            break;
          }
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
      }
      if (!stopping) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (stopping) end_session(session);
  }
  if (pt_layer && destroy_pt_layer) destroy_pt_layer(pt_layer);
  if (pt && destroy_pt) destroy_pt(pt);
  if (swapchain && destroy_sc) destroy_sc(swapchain);
  if (destroy_space) {
    if (local_space) destroy_space(local_space);
    if (stage_space) destroy_space(stage_space);
    if (floor_space) destroy_space(floor_space);
    if (raw_space) destroy_space(raw_space);
    if (legacy_floor_space) destroy_space(legacy_floor_space);
  }
  if (action_set && xrDestroyActionSetFn) xrDestroyActionSetFn(action_set);
  if (xrDestroySessionFn) xrDestroySessionFn(session);
  if (xrDestroyInstanceFn) xrDestroyInstanceFn(instance);
  eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglDestroySurface(display, surface);
  eglDestroyContext(display, context);
  eglTerminate(display);
  check("teardown", true);

  logf("XR_PROBE_RESULT %s passed=%d failed=%d", g_failed == 0 ? "PASS" : "FAIL", g_passed, g_failed);
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_org_venture_1emu_xrprobe_ProbeActivity_nativeRun(JNIEnv*, jclass) {
  run_probe();
}
