// JNI entry layer of libnative.so (com.sanbuff.virtual.VApp).
// Reconstructed from the AArch64 disassembly / Ghidra decompilation of
// lib/arm64-v8a/libnative.so. Original virtual addresses are given per function.

#include "engine_internal.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desk {
std::string engine_init_status();
VAppState g_vapp{};

namespace {

// 0x14f474 - mkdir(dir, 0770) ignoring EEXIST.
int make_dir_0770(const char* dir) {
  if (mkdir(dir, 0770) == 0 || errno == EEXIST)
    return 0;
  return -1;
}

// 0x14f62c - remove every entry inside cap/ (unlink, then rmdir on failure).
int clear_capture_dir(const char* cap_dir) {
  DIR* d = opendir(cap_dir);
  if (!d)
    return 0;
  char path[512];
  for (dirent* e; (e = readdir(d)) != nullptr;) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
      continue;
    int n = snprintf(path, sizeof(path), "%s/%s", cap_dir, e->d_name);
    if (n > 0 && n < static_cast<int>(sizeof(path)) && unlink(path) != 0)
      rmdir(path);
  }
  return closedir(d);
}

// 0x14f78c - delete stale "cap_stream.bin.*" files under the private base dir.
int purge_capture_streams(const char* base_dir) {
  DIR* d = opendir(base_dir);
  if (!d)
    return 0;
  char path[512];
  for (dirent* e; (e = readdir(d)) != nullptr;) {
    if (strncmp(e->d_name, "cap_stream.bin.", 0xf) != 0)
      continue;
    int n = snprintf(path, sizeof(path), "%s/%s", base_dir, e->d_name);
    if (n > 0 && n < static_cast<int>(sizeof(path)))
      unlink(path);
  }
  return closedir(d);
}

}  // namespace

// 0x14f314 - called with the UTF-8 path passed to nativePrepareDirs().
// Creates <base>/cap and <base>/out, then (only in the trusted host main
// process) clears stale capture state left in the private directory.
bool prepare_private_dirs(const char* base) {
  if (!base || !*base)
    return false;
  char cap[512];
  char out[512];
  snprintf(cap, sizeof(cap), "%s/cap", base);
  snprintf(out, sizeof(out), "%s/out", base);
  make_dir_0770(cap);
  make_dir_0770(out);

  const bool is_main = is_host_process() != 0;
  if (is_main) {
    clear_capture_dir(cap);
    purge_capture_streams(base);
    engine_release_capture_mappings();  // 0xcc970: munmap shared capture buffers
  }
  return is_main;
}

void throw_engine_unavailable(JNIEnv* env) {
  if (!env || env->ExceptionCheck())
    return;
  std::string message = "Native engine unavailable: " + engine_init_status();
  if (jclass type = env->FindClass("java/lang/IllegalStateException"))
    env->ThrowNew(type, message.c_str());
}

}  // namespace desk

// --- exported JNI functions ---------------------------------------------------

extern "C" {

// 0x14f268 (172 bytes)
JNIEXPORT jboolean JNICALL
Java_com_sanbuff_virtual_VApp_nativePrepareDirs(JNIEnv* env, jclass, jstring dir) {
  if (!env || !dir)
    return JNI_FALSE;
  if (!desk::ensure_engine_initialized(env)) {
    desk::throw_engine_unavailable(env);
    return JNI_FALSE;
  }
  const char* utf = env->GetStringUTFChars(dir, nullptr);
  if (!utf)
    return JNI_FALSE;
  jboolean ok = desk::prepare_private_dirs(utf) ? JNI_TRUE : JNI_FALSE;
  env->ReleaseStringUTFChars(dir, utf);
  return ok;
}

// 0x1a4658 (680 bytes)
JNIEXPORT jint JNICALL
Java_com_sanbuff_virtual_VApp_nativeAllocateActIdx(JNIEnv* env, jclass,
                                                   jstring group,
                                                   jstring component) {
  if (!env || !group)
    return 0;
  const char* g = env->GetStringUTFChars(group, nullptr);
  if (!g) return 0;
  const char* c = component ? env->GetStringUTFChars(component, nullptr) : nullptr;
  jint idx = component && !c ? 0 : desk::allocate_activity_index(env, g, c);
  if (g)
    env->ReleaseStringUTFChars(group, g);
  if (c)
    env->ReleaseStringUTFChars(component, c);
  return idx;
}

// 0x198d9c (36 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeStubDisplay(JNIEnv*, jclass, jint display) {
  desk::g_vapp.stub_display = display;
}

// 0x198dcc (28 bytes)
JNIEXPORT jint JNICALL
Java_com_sanbuff_virtual_VApp_nativeFloatDialogMode(JNIEnv*, jclass) {
  return desk::g_vapp.float_dialog_mode;
}

// 0x198de8 (36 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeSetFloatDialogMode(JNIEnv*, jclass, jint mode) {
  desk::g_vapp.float_dialog_mode = mode;
}

// 0x198e18 (36 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeSetFloatTopOffset(JNIEnv*, jclass, jint top) {
  desk::g_vapp.float_top_offset = top;
}

// 0x198e54 (52 bytes)
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeSetFloatWindowMetrics(JNIEnv*, jclass,
                                                          jint width,
                                                          jint height) {
  desk::g_vapp.float_width = width;
  desk::g_vapp.float_height = height;
}

// 0x198d6c (36 bytes) -> 0x198d24
JNIEXPORT void JNICALL
Java_com_sanbuff_virtual_VApp_nativeStubReentry(JNIEnv* env, jclass) {
  if (!desk::ensure_engine_initialized(env)) {
    desk::throw_engine_unavailable(env);
    return;
  }
  // 0x197fa4 / 0x198838: reading the launch Intent arms the engine
  // (g_engine_armed = 1) when TARGET_PACKAGE / TARGET_APK are present.
  desk::g_vapp.reentry_active = 0;
  if (!desk::engine_prepare_stub_reentry(env))
    return;
  desk::g_vapp.reentry_flag = 0;    // 0x16ca994
  desk::g_vapp.reentry_active = 1;  // 0x16ca998
  desk::engine_stub_reentry();      // 0x17dadc
}

}  // extern "C"
