#pragma once

#include <jni.h>
#include <cstdint>
#include <cstddef>

// JNI layer of libnative.so / libvhost.so. Addresses in comments are virtual
// addresses in the original shared objects; Ghidra decompilation files use
// address + 0x100000 (see native/decompiled/<lib>/INDEX.tsv).

namespace desk {

// --- VApp state (.bss 0x16ca994 .. 0x16ca9ac) ---------------------------------
struct VAppState {
  int32_t reentry_flag;      // 0x16ca994, cleared when stub re-entry runs
  int32_t reentry_active;    // 0x16ca998, set to 1 when stub re-entry runs
  int32_t stub_display;      // 0x16ca99c, nativeStubDisplay()
  int32_t float_dialog_mode; // 0x16ca9a0, nativeSetFloatDialogMode()
  int32_t float_top_offset;  // 0x16ca9a4, nativeSetFloatTopOffset()
  int32_t float_width;       // 0x16ca9a8, nativeSetFloatWindowMetrics()
  int32_t float_height;      // 0x16ca9ac, nativeSetFloatWindowMetrics()
};
extern VAppState g_vapp;

// Shared process state written by the JNI entry layer.
extern JavaVM* g_vm;             // 0x356ee8
extern int g_role;               // 0x35768c (0 = virtual-app process)
extern int g_zygote_preloaded;   // 0x17ca990
extern int32_t g_engine_armed;   // 0x16c7478

// --- vapp_jni.cpp --------------------------------------------------------------
bool prepare_private_dirs(const char* base_dir);
int allocate_activity_index(const char* group, const char* component, int pid);

// --- platform_jni.cpp ----------------------------------------------------------
extern jobject g_agent_controller;
extern char g_data_dir[512];       // application data directory (0x1a6728)
extern char g_host_package[256];   // XRDroid host package (replaces com.vdesk)
extern char g_host_data_dir[512];  // host app data dir (XRDroid Session host)
extern char g_target_profile[128]; // virtual user/profile segment
char* engine_target_dispatch(const char* target, const char* command, int level);
int engine_profile_metrics(const char* name, int* width, int* height,
                           int* density);
int engine_profile_user_agent(const char* name, char* out, size_t size);
int engine_profile_webjs(const char* name, char* out, size_t size);
int engine_select();
int engine_stub_lifecycle_index();
void engine_release_capture_mappings();
uint32_t engine_capture_record_count();
void engine_capture_reset_records();
int register_native_methods(JNIEnv* env, const char* class_name,
                            const JNINativeMethod* methods, int count);
int register_agent_main_jni(JNIEnv* env);
int register_native_transport_jni(JNIEnv* env);
int register_agent_gateway_jni(JNIEnv* env);
int register_vapp_agent_capture_jni(JNIEnv* env);
const char* jni_registration_error();
void set_jni_register_error(const char* format, ...);

// --- capture_jni.cpp -----------------------------------------------------------
struct CaptureDecoder;
struct DecoderSlot;
struct CaptureSharedState;
extern CaptureSharedState* g_capture_state; // 0x9c4110

}  // namespace desk
