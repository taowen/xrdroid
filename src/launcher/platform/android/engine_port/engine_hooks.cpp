// JNI registration hooks and property bridge.
//
// Part of the engine runtime; module layout documented in engine_internal.h.

#include "engine_internal.h"

namespace desk {

// 0x2884ec - original is a bare `ret` (4 bytes).
void init_engine_tables() {}

// 0x2e175c - original is a bare `return 0` (20 bytes).
void bind_env(JavaVM*) {}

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
    // XRDroid hosts original stub roles inside its own app/worker processes,
    // whose cmdline has no :svcstub/:rcvstub/:actstub marker.  Mark the
    // property bridge connected with the process pid so original native
    // service dispatch (engine_stub_svc_args) runs in this process.
    if (g_stub_pid <= 0) g_stub_pid = static_cast<int>(getpid());
    if (g_stub_pid > 0 && env)
      property_bridge_publish_pid(g_stub_pid);
  }
  if (env && env->ExceptionCheck())
    env->ExceptionClear();
}


}  // namespace desk
