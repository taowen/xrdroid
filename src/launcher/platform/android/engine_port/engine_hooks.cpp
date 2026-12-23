// JNI registration hooks and property bridge.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"
#include "vapp_native.h"
#include <android/log.h>
#include <string_view>

namespace desk {
JavaVM* g_vm = nullptr;
}

// Common JavaVM and process metadata phase of the two engine loaders.
// Keep guest-dependent work out of VApp class initialization, including
// the :dex helper which returns before nativePrepareDirs and NC1.
extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
  JNIEnv* env = nullptr;
  if (!vm || vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env)
    return JNI_ERR;
  desk::g_vm = vm;
  char name[256] = {};
  if (desk::read_cmdline_raw(name, sizeof(name)) != 0 || !name[0]) return JNI_ERR;
  const std::string_view role = desk::stub_role_from_cmdline();
  // bindIsolatedService may append :<service class>:<instance>.
  const std::string_view process(name);
  const auto colon = process.find(':');
  const auto suffix = colon == process.npos ? std::string_view{} : process.substr(colon);
  const bool inspector = suffix == ":xr_inspector" || suffix.starts_with(":xr_inspector:");
  const bool worker = role == "stub" || role == "act" || role == "svc" || role == "rcv";
  const char* label = inspector ? "inspector" : role.data();
  __android_log_print(ANDROID_LOG_INFO, "XrGame", "JNI_OnLoad engine role=%s slot=%d",
                      label, desk::parse_stub_pid_from_cmdline());
#ifdef XRDROID_VHOST
  // A misrouted worker must never continue with an unfiltered host engine.
  if (worker || inspector || role == "wvr") return JNI_ERR;
#else
  if (worker || inspector) {
    char diag[512] = {};
    const bool armed = desk::init_seccomp_arm_with_diag(diag, sizeof(diag));
    __android_log_print(armed ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, "XrGame",
                        "JNI_OnLoad seccomp role=%s %s", label, diag);
    if (!armed) return JNI_ERR;
  }
#endif
  desk::init_property_bridge(env);
  return JNI_VERSION_1_6;
}

namespace desk {

// 0x19d33c - registers com.sanbuff.virtual.AgentMain native methods.
int init_capture_decoder(JNIEnv* env) {
  if (!env)
    return -1;
  int rc = register_agent_main_jni(env);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  return rc;
}

// 0x1ae9e8 - registers the 21 NativeTransport native methods.
int init_capture_recorder(JNIEnv* env) {
  if (!env)
    return -1;
  int rc = register_native_transport_jni(env);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  return rc;
}

// 0x1af890 - registers AgentGateway native methods.
int init_host_hooks(JNIEnv* env) {
  if (!env)
    return -1;
  int rc = register_agent_gateway_jni(env);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  return rc;
}

// 0x19a038 - registers VApp.nativeAgentCapture(Intent).
int init_art_bridge(JNIEnv* env) {
  if (!env)
    return -1;
  int rc = register_vapp_agent_capture_jni(env);
  if (env->ExceptionCheck())
    env->ExceptionClear();
  return rc;
}

// 0x2951e8 / 0x295248 - publish the stub pid to the property bridge state.
void property_bridge_publish_pid(int pid) {
  g_property_bridge_connected = pid > 0 ? 1 : 0;
  g_property_bridge_pid = pid > 0 ? pid : 0;
}

// 0x2a6274 - property bridge: parse ":actstub<pid>" / ":rcvstub<pid>" /
// ":svcstub<pid>" from /proc/self/cmdline and publish the stub role.
void init_property_bridge(JNIEnv* env) {
  if (g_stub_pid == -2) {
    g_stub_pid = parse_stub_pid_from_cmdline();
    snprintf(g_stub_role, sizeof(g_stub_role), "%s",
             stub_role_from_cmdline());
    // Processes without a numbered slot use the OS pid only for bridge
    // bookkeeping. Service dispatch independently requires the svc role.
    if (g_stub_pid <= 0) g_stub_pid = static_cast<int>(getpid());
    if (g_stub_pid > 0 && env)
      property_bridge_publish_pid(g_stub_pid);
  }
  if (env && env->ExceptionCheck())
    env->ExceptionClear();
}


}  // namespace desk
