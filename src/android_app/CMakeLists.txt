# The one Venture APK for every Android headset (docs/design/native-headsets.md,
# section 5): the launcher (libventure.so, SDL3's Android activity), the app's
# Java side (HTTPS, Keystore, sign-in) and the Quest compatibility layer that
# adapted games receive. Built with Google's command-line build tools only
# (cmake/AndroidSdk.cmake, tools/android/build_apk.py); no Gradle.
include(${PROJECT_SOURCE_DIR}/cmake/AndroidSdk.cmake)

file(GLOB_RECURSE venture_app_java CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/java/*.java
  ${CMAKE_CURRENT_SOURCE_DIR}/sandbox/java/*.java
  ${CMAKE_CURRENT_SOURCE_DIR}/shared/*.java)
# Classes the APK adds to the games it installs (assets/game/classes.dex):
# Venture's Platform glue, the shared HTTPS helper and the Meta OS classes a
# Quest supplies that other headsets lack (the plain ones of the PC framework).
file(GLOB_RECURSE venture_game_java CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/game/*.java)
set(venture_framework ${PROJECT_SOURCE_DIR}/src/runtime/java/framework)
set(venture_game_meta_java
  ${venture_framework}/com/oculus/os/AnalyticsEvent.java
  ${venture_framework}/com/oculus/os/UnifiedTelemetryLogger.java
  ${venture_framework}/horizonos/app/ActivityExt.java
  ${venture_framework}/horizonos/app/ControlBar.java
  ${venture_framework}/horizonos/app/ControlBarExtension.java
  ${venture_framework}/horizonos/app/ControlBarMenu.java
  ${venture_framework}/horizonos/app/ControlBarMenuItem.java
  ${venture_framework}/horizonos/app/volumetricwindow/VolumetricWindowManager.java
  ${venture_framework}/horizonos/os/Build.java
  ${venture_framework}/horizonos/os/telemetry/TelemetryManager.java
  ${venture_framework}/horizonos/rdk/R.java
  ${venture_framework}/horizonos/supplement/hzplatformclientcore/AndroidHorizonPlatformConfig.java
  ${venture_framework}/horizonos/supplement/hzplatformclientcore/HorizonPlatformConfig.java
  ${venture_framework}/horizonos/supplement/hzplatformclientcore/HorizonPlatformCore.java
  ${venture_framework}/horizonos/supplement/hzplatformclientcore/HzPlatformCoreRuntimeException.java
  ${venture_framework}/horizonos/supplement/hzplatformclientcore/Message.java
  ${venture_framework}/horizonos/view/VolumetricWindowToken.java
  ${venture_framework}/metavr/os/Build.java
  ${venture_framework}/vros/os/VrosBuild.java
  ${venture_framework}/vros/spatial/input/SpatialInputManager.java)
# One dex per Java package of Meta classes: the adapter adds each only to
# games that define none of its classes themselves (common/android/game_adapter.cpp).
set(venture_game_meta_packages)
foreach(source ${venture_game_meta_java})
  get_filename_component(folder ${source} DIRECTORY)
  list(APPEND venture_game_meta_packages ${folder})
endforeach()
list(REMOVE_DUPLICATES venture_game_meta_packages)
set(venture_game_meta_dex)
# Each package compiles against the others (horizonos.os.Build uses metavr.os.Build).
set(venture_game_meta_sourcepath)
foreach(source ${venture_game_meta_java})
  list(APPEND venture_game_meta_sourcepath --asset-dex-sourcepath ${source})
endforeach()
foreach(folder ${venture_game_meta_packages})
  set(members)
  foreach(source ${venture_game_meta_java})
    get_filename_component(source_folder ${source} DIRECTORY)
    if(source_folder STREQUAL folder)
      list(APPEND members ${source})
    endif()
  endforeach()
  file(RELATIVE_PATH relative ${venture_framework} ${folder})
  string(REPLACE "/" "." name ${relative})
  list(JOIN members "," member_list)
  list(APPEND venture_game_meta_dex --asset-dex game/meta/${name}.dex=${member_list})
endforeach()
file(GLOB_RECURSE venture_app_res CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/res/*)
set(venture_sdl_java ${SDL3_SOURCE_DIR}/android-project/app/src/main/java)
file(GLOB_RECURSE venture_sdl_java_files CONFIGURE_DEPENDS ${venture_sdl_java}/*.java)

# arm64-v8a only: no 32-bit (armeabi-v7a) sub-build.
if(VENTURE_TEST_FIXED_POSE)
  set(venture_audit_target venture_xr_audit)
  set(venture_audit_java ${PROJECT_SOURCE_DIR}/tests/android/audit/RuntimeAudit.java)
  set(venture_audit_assets
    --asset game/lib/arm64-v8a/libventure_xr_audit.so=$<TARGET_FILE:venture_xr_audit>
    --asset-dex game/test/audit.dex=${venture_audit_java})
endif()

set(venture_apk ${CMAKE_BINARY_DIR}/apk/xrdroid-${XRDROID_ANDROID_VERSION}-android-arm64.apk)
add_custom_command(OUTPUT ${venture_apk}
  COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
    --build-tools ${VENTURE_ANDROID_BUILD_TOOLS}
    --android-jar ${VENTURE_ANDROID_JAR}
    --java-home ${VENTURE_ANDROID_JAVA_HOME}
    --manifest ${CMAKE_CURRENT_SOURCE_DIR}/AndroidManifest.xml
    --res ${CMAKE_CURRENT_SOURCE_DIR}/res
    --icon-svg ${PROJECT_SOURCE_DIR}/src/launcher/assets/venture.svg
    --java ${CMAKE_CURRENT_SOURCE_DIR}/java
    --java ${CMAKE_CURRENT_SOURCE_DIR}/sandbox/java
    --java ${CMAKE_CURRENT_SOURCE_DIR}/game
    --java ${CMAKE_CURRENT_SOURCE_DIR}/shared
    --java ${venture_sdl_java}
    --jar-classes ${VENTURE_ANDROID_BUILD_TOOLS}/lib/apksigner.jar=com/android/apksig/
    --asset-dex game/classes.dex=${CMAKE_CURRENT_SOURCE_DIR}/game,${CMAKE_CURRENT_SOURCE_DIR}/shared
    ${venture_game_meta_sourcepath}
    ${venture_game_meta_dex} ${venture_audit_assets}
    --asset game/lib/arm64-v8a/$<TARGET_FILE_NAME:venture_platform_loader>=$<TARGET_FILE:venture_platform_loader>
    --asset game/lib/arm64-v8a/$<TARGET_FILE_NAME:venture_vrapi>=$<TARGET_FILE:venture_vrapi>
    --asset game/lib/arm64-v8a/$<TARGET_FILE_NAME:venture_vrintegration>=$<TARGET_FILE:venture_vrintegration>
    --asset game/lib/arm64-v8a/$<TARGET_FILE_NAME:venture_gles>=$<TARGET_FILE:venture_gles>
    --asset game/lib/arm64-v8a/$<TARGET_FILE_NAME:venture_horizon_audio>=$<TARGET_FILE:venture_horizon_audio>
    --asset game/platform_alias.so=$<TARGET_FILE:venture_platform_alias>
    --strip ${CMAKE_STRIP}
    --lib $<TARGET_FILE:venture>
    --lib $<TARGET_FILE:xrdroid_seccomp>
    --lib $<TARGET_FILE:xrdroid_ignored>
    --lib $<TARGET_FILE:venture_vrapi> --lib $<TARGET_FILE:venture_openxr_loader>
    --lib $<TARGET_FILE:venture_platform_loader> --lib $<TARGET_FILE:venture_gles>
    --lib $<TARGET_FILE:venture_quest_layer> --lib $<TARGET_FILE:venture_vrintegration>
    --asset openxr/1/api_layers/implicit.d/venture_quest_layer.json=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer_sandbox.json
    --stored-asset game/lib/arm64-v8a/libopenxr_loader.so=$<TARGET_FILE:venture_openxr_loader>
    --asset quest_layer/$<TARGET_FILE_NAME:venture_quest_layer>=$<TARGET_FILE:venture_quest_layer>
    --asset quest_layer/venture_quest_layer.json=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/venture_quest_layer.json
    --min-sdk ${VENTURE_ANDROID_API}
    --target-sdk ${VENTURE_ANDROID_TARGET_SDK}
    --version ${XRDROID_ANDROID_VERSION}
    --work ${CMAKE_CURRENT_BINARY_DIR}/apk-work
    --out ${venture_apk}
  DEPENDS venture xrdroid_seccomp xrdroid_ignored venture_quest_layer venture_platform_loader venture_vrapi venture_vrintegration venture_openxr_loader
    venture_gles venture_horizon_audio
    ${venture_audit_target} ${venture_audit_java}
    venture_platform_alias ${CMAKE_CURRENT_SOURCE_DIR}/AndroidManifest.xml
    ${venture_app_java} ${venture_app_res} ${venture_sdl_java_files} ${venture_game_java} ${venture_game_meta_java}
    ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py ${PROJECT_SOURCE_DIR}/src/launcher/assets/venture.svg
  COMMENT "Packaging the XRdroid APK"
  VERBATIM)
add_custom_target(venture_apk ALL DEPENDS ${venture_apk})

# The test game of tools/android/headset_play_test.py: a Quest-style
# arm64-v8a NativeActivity which Venture imports, adapts and installs on
# the emulator. Not part of the default build.
set(venture_test_game_dir ${CMAKE_BINARY_DIR}/test_game)
file(MAKE_DIRECTORY ${venture_test_game_dir}/res)
set(abi arm64-v8a)
set(SUFFIX a64)
# Exercise a legacy manifest on the emulator. The adapted game's
# signature must verify from its minimum SDK through the current SDK.
set(TEST_GAME_MIN_SDK 23)
configure_file(${PROJECT_SOURCE_DIR}/tests/android/test_game/AndroidManifest.xml
  ${venture_test_game_dir}/${abi}/AndroidManifest.xml @ONLY)
set(venture_test_game_apk ${venture_test_game_dir}/testgame-${abi}.apk)
add_custom_command(OUTPUT ${venture_test_game_apk}
  COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
    --build-tools ${VENTURE_ANDROID_BUILD_TOOLS}
    --android-jar ${VENTURE_ANDROID_JAR}
    --java-home ${VENTURE_ANDROID_JAVA_HOME}
    --manifest ${venture_test_game_dir}/${abi}/AndroidManifest.xml
    --res ${venture_test_game_dir}/res
    --abi ${abi}
    --lib $<TARGET_FILE:venture_test_game>
    --lib $<TARGET_FILE:venture_test_game_vrapi>
    --lib $<TARGET_FILE:venture_test_game_ovrplatformloader>
    --lib $<TARGET_FILE:venture_test_game_openxr_loader>
    --strip ${CMAKE_STRIP}
    --min-sdk ${TEST_GAME_MIN_SDK} --target-sdk 32 --version 1.0
    --work ${venture_test_game_dir}/${abi}/work
    --out ${venture_test_game_apk}
  DEPENDS venture_test_game venture_test_game_vrapi venture_test_game_ovrplatformloader venture_test_game_openxr_loader
    ${PROJECT_SOURCE_DIR}/tests/android/test_game/AndroidManifest.xml
    ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
  COMMENT "Packaging the ${abi} test game"
  VERBATIM)
add_custom_target(venture_test_game_apks DEPENDS ${venture_test_game_apk})

# Self-verifying Quest 3 OpenXR probe APK (arm64-v8a) for tools/android/xr_probe_test.py.
set(venture_xr_probe_dir ${CMAKE_BINARY_DIR}/xr_probe)
file(MAKE_DIRECTORY ${venture_xr_probe_dir}/res)
set(venture_xr_probe_apk ${venture_xr_probe_dir}/xrprobe-arm64-v8a.apk)
add_custom_command(OUTPUT ${venture_xr_probe_apk}
  COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
    --build-tools ${VENTURE_ANDROID_BUILD_TOOLS}
    --android-jar ${VENTURE_ANDROID_JAR}
    --java-home ${VENTURE_ANDROID_JAVA_HOME}
    --manifest ${PROJECT_SOURCE_DIR}/tests/android/xr_probe/AndroidManifest.xml
    --res ${venture_xr_probe_dir}/res
    --java ${PROJECT_SOURCE_DIR}/tests/android/xr_probe/ProbeActivity.java
    --abi arm64-v8a
    --lib $<TARGET_FILE:venture_xr_probe>
    --lib $<TARGET_FILE:venture_test_game_openxr_loader>
    --strip ${CMAKE_STRIP}
    --min-sdk 29 --target-sdk 32 --version 1.0
    --work ${venture_xr_probe_dir}/work
    --out ${venture_xr_probe_apk}
  DEPENDS venture_xr_probe venture_test_game_openxr_loader
    ${PROJECT_SOURCE_DIR}/tests/android/xr_probe/AndroidManifest.xml
    ${PROJECT_SOURCE_DIR}/tests/android/xr_probe/ProbeActivity.java
    ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
  COMMENT "Packaging the Quest OpenXR probe APK"
  VERBATIM)
add_custom_target(venture_xr_probe_apk DEPENDS ${venture_xr_probe_apk})

# Standalone PICO Space Pro OpenXR hand-tracking diagnostic APK (arm64-v8a).
set(venture_hand_diag_dir ${CMAKE_BINARY_DIR}/hand_diag)
file(MAKE_DIRECTORY ${venture_hand_diag_dir}/res)
set(venture_hand_diag_apk ${venture_hand_diag_dir}/handdiag-arm64-v8a.apk)
add_custom_command(OUTPUT ${venture_hand_diag_apk}
  COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
    --build-tools ${VENTURE_ANDROID_BUILD_TOOLS}
    --android-jar ${VENTURE_ANDROID_JAR}
    --java-home ${VENTURE_ANDROID_JAVA_HOME}
    --manifest ${PROJECT_SOURCE_DIR}/tests/android/hand_diag/AndroidManifest.xml
    --res ${venture_hand_diag_dir}/res
    --java ${PROJECT_SOURCE_DIR}/tests/android/hand_diag/DiagActivity.java
    --abi arm64-v8a
    --lib $<TARGET_FILE:venture_hand_diag>
    --lib $<TARGET_FILE:venture_openxr_loader>
    --strip ${CMAKE_STRIP}
    --min-sdk 29 --target-sdk 32 --version 1.0
    --work ${venture_hand_diag_dir}/work
    --out ${venture_hand_diag_apk}
  DEPENDS venture_hand_diag venture_openxr_loader
    ${PROJECT_SOURCE_DIR}/tests/android/hand_diag/AndroidManifest.xml
    ${PROJECT_SOURCE_DIR}/tests/android/hand_diag/DiagActivity.java
    ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
  COMMENT "Packaging the XRdroid hand diagnostic APK"
  VERBATIM)
add_custom_target(venture_hand_diag_apk DEPENDS ${venture_hand_diag_apk})

add_subdirectory(sandbox)
# The tools that sign them, for headset_play_test.py --direct, which signs a
# game adapted on the PC.
file(GENERATE OUTPUT ${venture_test_game_dir}/tools.json CONTENT
  "{\"build_tools\": \"${VENTURE_ANDROID_BUILD_TOOLS}\", \"java_home\": \"${VENTURE_ANDROID_JAVA_HOME}\"}\n")
