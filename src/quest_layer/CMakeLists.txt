# Lean PICO Space Pro OpenXR 1.1 compatibility API layer.
include(${PROJECT_SOURCE_DIR}/cmake/OpenXRSdk.cmake)
include(${PROJECT_SOURCE_DIR}/cmake/QuestLayerExtensions.cmake)

add_library(venture_quest_layer SHARED
  pico_layer.cpp
  pico_extensions.cpp
  pico_frame.cpp
  pico_input.cpp
  hands.cpp
  hand_actions.cpp
  unity_pause_bridge.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/xr/hands.cpp
  ${PROJECT_SOURCE_DIR}/src/runtime/core/device_identity.cpp)

if(ANDROID)
  # Our PC runtime has an android/looper.h, too. Use the NDK for angle includes.
  target_compile_options(venture_quest_layer PRIVATE -iquote ${PROJECT_SOURCE_DIR}/src/runtime)
else()
  target_include_directories(venture_quest_layer PRIVATE ${PROJECT_SOURCE_DIR}/src/runtime)
endif()
target_include_directories(venture_quest_layer PUBLIC ${PROJECT_SOURCE_DIR}/src
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(venture_quest_layer PUBLIC
  VENTURE_QUEST_LAYER_NAME="${venture_quest_layer_name}")
target_link_libraries(venture_quest_layer PUBLIC OpenXR::headers PRIVATE venture_common)
if(TARGET Vulkan::Headers)
  target_link_libraries(venture_quest_layer PRIVATE Vulkan::Headers)
endif()
set_target_properties(venture_quest_layer PROPERTIES PREFIX "lib" CXX_VISIBILITY_PRESET hidden)
if(ANDROID)
  enable_language(ASM)
  configure_file(hand_assets.S.in hand_assets.S @ONLY)
  set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/hand_assets.S" PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/hand_assets/left.bin;${CMAKE_CURRENT_SOURCE_DIR}/hand_assets/right.bin")
  target_sources(venture_quest_layer PRIVATE
    hand_mesh_profile.cpp
    ovr_hand_bridge.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/hand_assets.S")
  target_include_directories(venture_quest_layer PRIVATE "${PROJECT_SOURCE_DIR}/third_party/dobby")
  target_link_options(venture_quest_layer PRIVATE -Wl,--no-undefined)
  target_link_libraries(venture_quest_layer PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/dobby/${ANDROID_ABI}/libdobby.a"
    android log)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_compile_definitions(venture_quest_layer PRIVATE VENTURE_DEBUG_INPUT)
  endif()
endif()

if(ANDROID)
  set(venture_quest_layer_path "$<TARGET_FILE_NAME:venture_quest_layer>")
else()
  set(venture_quest_layer_path "./$<TARGET_FILE_NAME:venture_quest_layer>")
endif()
set(venture_quest_layer_manifest "{\n  \"file_format_version\": \"1.0.0\",\n  \"api_layer\": {\n    \"name\": \"${venture_quest_layer_name}\",\n    \"library_path\": \"@PATH@\",\n    \"api_version\": \"1.1\",\n    \"implementation_version\": \"1\",\n    \"description\": \"Venture PICO Space Pro OpenXR 1.1 compatibility layer\",\n    \"disable_environment\": \"DISABLE_VENTURE_QUEST_LAYER\",\n    \"instance_extensions\": [${venture_quest_layer_json}\n    ]\n  }\n}\n")
string(REPLACE "@PATH@" "${venture_quest_layer_path}" implicit "${venture_quest_layer_manifest}")
file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer.json" CONTENT "${implicit}")
file(GENERATE OUTPUT "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer_sandbox.json" CONTENT "${implicit}")
