# Venture guest process policy and a DEX fixture for the single-APK test.
add_library(xrdroid_seccomp SHARED
  seccomp.c
  seccomp_trap.c
  seccomp_exec.c
  sandbox_binder_core.c
  sandbox_binder_jni.c
  sandbox_binder_rewriter.c
  sandbox_pm.c
  sandbox_window_session.c
  sandbox_activity.c
  sandbox_broadcast.c
  sandbox_provider.c
  sandbox_service.c
  sandbox_pending_intent.c
  sandbox_compat.c
  sandbox_audio.c)
target_link_libraries(xrdroid_seccomp PRIVATE log binder_ndk)
target_compile_options(xrdroid_seccomp PRIVATE -Wall -Wextra -Werror)
target_link_options(xrdroid_seccomp PRIVATE -Wl,-z,nodelete)

add_library(xrdroid_ignored SHARED ignored_library.c)
target_compile_options(xrdroid_ignored PRIVATE -Wall -Wextra -Werror)
set(probe_dir ${PROJECT_SOURCE_DIR}/tests/android/sandbox_guest)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/probe-res)
function(venture_probe name manifest)
  set(probe_apk ${CMAKE_CURRENT_BINARY_DIR}/${name}.apk)
  add_custom_command(OUTPUT ${probe_apk}
    COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
      --build-tools ${VENTURE_ANDROID_BUILD_TOOLS} --android-jar ${VENTURE_ANDROID_JAR}
      --java-home ${VENTURE_ANDROID_JAVA_HOME} --manifest ${probe_dir}/${manifest}
      --res ${CMAKE_CURRENT_BINARY_DIR}/probe-res --java ${probe_dir}
      --asset probe.txt=${probe_dir}/probe.txt --min-sdk 30 --target-sdk ${VENTURE_ANDROID_TARGET_SDK}
      --version ${PROJECT_VERSION} --out ${probe_apk}
    DEPENDS ${probe_dir}/${manifest} ${probe_dir}/Probe.java ${probe_dir}/StorageProbe.java ${probe_dir}/probe.txt
      ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
    VERBATIM)
endfunction()
venture_probe(probe AndroidManifest.xml)
venture_probe(default-probe DefaultManifest.xml)
add_custom_target(venture_sandbox_fixture DEPENDS
  ${CMAKE_CURRENT_BINARY_DIR}/probe.apk ${CMAKE_CURRENT_BINARY_DIR}/default-probe.apk)
