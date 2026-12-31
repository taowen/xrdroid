# The Quest extensions that PICO Space Pro lacks and our thin PICO OpenXR 1.1
# layer (src/quest_layer/) answers directly. Native PICO extensions
# (XR_EXT_performance_settings, XR_FB_display_refresh_rate, XR_FB_color_space,
# XR_FB_foveation*, XR_FB_swapchain_update_state, XR_KHR_android_thread_settings)
# pass straight through to PICO's runtime.
set(VENTURE_QUEST_LAYER_EXTENSIONS
  XR_META_headset_id:2
  XR_META_performance_metrics:2
  XR_META_recommended_layer_resolution:1
  XR_META_boundary_visibility:1
  XR_FB_touch_controller_pro:1
  XR_META_touch_controller_plus:1
  XR_FB_haptic_pcm:1
  XR_FB_haptic_amplitude_envelope:1
  XR_FB_hand_tracking_aim:2
  XR_FB_hand_tracking_mesh:3
  XR_FB_hand_tracking_capsules:3
  XR_FB_android_surface_swapchain_create:1)
set(venture_quest_layer_name XR_APILAYER_VENTURE_quest_compat)

set(venture_quest_layer_code "")
set(venture_quest_layer_json "")
foreach(entry IN LISTS VENTURE_QUEST_LAYER_EXTENSIONS)
  string(REPLACE ":" ";" parts "${entry}")
  list(GET parts 0 name)
  list(GET parts 1 version)
  string(APPEND venture_quest_layer_code "{\"${name}\", ${version}},\n")
  if(venture_quest_layer_json)
    string(APPEND venture_quest_layer_json ",")
  endif()
  string(APPEND venture_quest_layer_json "\n      {\"name\": \"${name}\", \"extension_version\": \"${version}\"}")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/quest_layer/extensions.inc"
  CONTENT "// Generated from VENTURE_QUEST_LAYER_EXTENSIONS (cmake/QuestLayerExtensions.cmake).\n${venture_quest_layer_code}")
