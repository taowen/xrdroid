# Venture guest process policy and a DEX fixture for the single-APK test.
add_library(xrdroid_seccomp SHARED seccomp.c)
target_link_libraries(xrdroid_seccomp PRIVATE log)
target_compile_options(xrdroid_seccomp PRIVATE -Wall -Wextra -Werror)
set(probe_dir ${PROJECT_SOURCE_DIR}/tests/android/sandbox_guest)
set(probe_apk ${CMAKE_CURRENT_BINARY_DIR}/probe.apk)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/probe-res)
add_custom_command(OUTPUT ${probe_apk}
  COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
    --build-tools ${VENTURE_ANDROID_BUILD_TOOLS} --android-jar ${VENTURE_ANDROID_JAR}
    --java-home ${VENTURE_ANDROID_JAVA_HOME} --manifest ${probe_dir}/AndroidManifest.xml
    --res ${CMAKE_CURRENT_BINARY_DIR}/probe-res --java ${probe_dir}
    --asset probe.txt=${probe_dir}/probe.txt --min-sdk 30 --target-sdk ${VENTURE_ANDROID_TARGET_SDK}
    --version ${PROJECT_VERSION} --out ${probe_apk}
  DEPENDS ${probe_dir}/AndroidManifest.xml ${probe_dir}/Probe.java ${probe_dir}/probe.txt
    ${PROJECT_SOURCE_DIR}/tools/android/build_apk.py
  VERBATIM)
add_custom_target(venture_sandbox_fixture DEPENDS ${probe_apk})
