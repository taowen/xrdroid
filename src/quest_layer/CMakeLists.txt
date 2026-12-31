# The Quest compatibility layer: an implicit OpenXR API layer, shipped in the
# Android APK (assets/openxr/1/api_layers/implicit.d) and tested on x64
# against the mock runtime's headset profiles. It answers the Quest
# extensions a runtime lacks and runs OpenXR 1.1 games on 1.0 runtimes
# (docs/design/native-headsets.md, section 5.4).
include(${PROJECT_SOURCE_DIR}/cmake/OpenXRSdk.cmake)

include(${PROJECT_SOURCE_DIR}/cmake/QuestLayerExtensions.cmake)

add_library(venture_quest_layer_core STATIC layer.cpp layer_frame.cpp layer_swapchain.cpp
  layer_profiles.cpp layer_extensions.cpp anchors.cpp scene.cpp records.cpp frame_timing.cpp
  hands.cpp hand_actions.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/xr/hands.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/core/device_identity.cpp)
if(ANDROID)
  # Our PC runtime has an android/looper.h, too. Use the NDK for angle includes.
  target_compile_options(venture_quest_layer_core PRIVATE -iquote ${PROJECT_SOURCE_DIR}/src/runtime)
else()
  target_include_directories(venture_quest_layer_core PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime)
endif()
target_include_directories(venture_quest_layer_core PUBLIC ${PROJECT_SOURCE_DIR}/src
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(venture_quest_layer_core PUBLIC
  VENTURE_QUEST_LAYER_NAME="${venture_quest_layer_name}")
target_link_libraries(venture_quest_layer_core PUBLIC OpenXR::headers PRIVATE venture_common)
# The records (records.cpp) name the Vulkan functions' types where the headers
# are there; on Android the NDK has them, with EGL's.
if(TARGET Vulkan::Headers)
  target_link_libraries(venture_quest_layer_core PRIVATE Vulkan::Headers)
endif()
if(ANDROID)
  target_sources(venture_quest_layer_core PRIVATE android_overlay.cpp unity_pause_bridge.cpp
    ${PROJECT_SOURCE_DIR}/src/runtime/xr/stats_panel.cpp)
  target_link_libraries(venture_quest_layer_core PUBLIC android log EGL GLESv3 vulkan)
  option(VENTURE_TEST_XR_FALLBACKS "Exercise Android OpenXR fallbacks on capable hardware (test builds only)" OFF)
  if(VENTURE_TEST_XR_FALLBACKS)
    target_compile_definitions(venture_quest_layer_core PRIVATE VENTURE_TEST_XR_FALLBACKS)
    if(VENTURE_TEST_FIXED_POSE)
      target_compile_definitions(venture_quest_layer_core PRIVATE VENTURE_TEST_FIXED_POSE)
    endif()
  endif()
endif()

add_library(venture_quest_layer SHARED export.cpp)
target_link_libraries(venture_quest_layer PRIVATE venture_quest_layer_core)
set_target_properties(venture_quest_layer PROPERTIES PREFIX "lib" CXX_VISIBILITY_PRESET hidden)
if(ANDROID)
  target_link_options(venture_quest_layer PRIVATE -Wl,--no-undefined)
  target_link_libraries(venture_quest_layer PRIVATE log)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set_source_files_properties(records.cpp PROPERTIES COMPILE_DEFINITIONS VENTURE_DEBUG_INPUT)
  endif()
endif()

# The implicit manifest as the APK ships it, next to the library. Android's
# loader finds the library by name; the desktop loader relative to the file.
if(ANDROID)
  set(venture_quest_layer_path "$<TARGET_FILE_NAME:venture_quest_layer>")
else()
  set(venture_quest_layer_path "./$<TARGET_FILE_NAME:venture_quest_layer>")
endif()
set(venture_quest_layer_manifest "{\n  \"file_format_version\": \"1.0.0\",\n  \"api_layer\": {\n    \"name\": \"${venture_quest_layer_name}\",\n    \"library_path\": \"@PATH@\",\n    \"api_version\": \"1.1\",\n    \"implementation_version\": \"1\",\n    \"description\": \"Venture: Quest extensions and OpenXR 1.1 on any runtime\",\n    @EXTRA@\"instance_extensions\": [${venture_quest_layer_json}\n    ]\n  }\n}\n")
string(REPLACE "@PATH@" "${venture_quest_layer_path}" implicit "${venture_quest_layer_manifest}")
string(REPLACE "@EXTRA@" "\"disable_environment\": \"DISABLE_VENTURE_QUEST_LAYER\",\n    " implicit "${implicit}")
file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer.json" CONTENT "${implicit}")
# The in-app sandbox serves Venture's own implicit manifest to guests directly,
# without running adapt_game(). Include the PICO conditional extensions that
# layer.cpp dynamically gates at xrCreateInstance time via pico_hands, pico_surface
# and pico_scene. Keep venture_quest_layer.json unchanged for adapt_game() and tests.
set(venture_quest_layer_sandbox_extra
  ",\n      {\"name\": \"XR_FB_hand_tracking_aim\", \"extension_version\": \"2\"}"
  ",\n      {\"name\": \"XR_FB_hand_tracking_mesh\", \"extension_version\": \"3\"}"
  ",\n      {\"name\": \"XR_FB_hand_tracking_capsules\", \"extension_version\": \"3\"}"
  ",\n      {\"name\": \"XR_FB_android_surface_swapchain_create\", \"extension_version\": \"1\"}"
  ",\n      {\"name\": \"XR_FB_scene\", \"extension_version\": \"1\"}"
  ",\n      {\"name\": \"XR_FB_scene_capture\", \"extension_version\": \"1\"}"
  ",\n      {\"name\": \"XR_FB_spatial_entity_container\", \"extension_version\": \"2\"}"
  ",\n      {\"name\": \"XR_META_spatial_entity_mesh\", \"extension_version\": \"2\"}")
string(REPLACE ";" "" venture_quest_layer_sandbox_extra "${venture_quest_layer_sandbox_extra}")
set(venture_quest_layer_sandbox_manifest "{\n  \"file_format_version\": \"1.0.0\",\n  \"api_layer\": {\n    \"name\": \"${venture_quest_layer_name}\",\n    \"library_path\": \"@PATH@\",\n    \"api_version\": \"1.1\",\n    \"implementation_version\": \"1\",\n    \"description\": \"Venture: Quest extensions and OpenXR 1.1 on any runtime\",\n    @EXTRA@\"instance_extensions\": [${venture_quest_layer_json}${venture_quest_layer_sandbox_extra}\n    ]\n  }\n}\n")
string(REPLACE "@PATH@" "${venture_quest_layer_path}" implicit_sandbox "${venture_quest_layer_sandbox_manifest}")
string(REPLACE "@EXTRA@" "\"disable_environment\": \"DISABLE_VENTURE_QUEST_LAYER\",\n    " implicit_sandbox "${implicit_sandbox}")
file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer_sandbox.json" CONTENT "${implicit_sandbox}")
# The same layer as an explicit one, for tests that enable it by name.
string(REPLACE "@PATH@" "../$<TARGET_FILE_NAME:venture_quest_layer>" explicit "${venture_quest_layer_manifest}")
string(REPLACE "@EXTRA@" "" explicit "${explicit}")
file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/quest-layer-explicit/venture_quest_layer.json" CONTENT "${explicit}")
