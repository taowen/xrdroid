// JNI registration tables and VApp agent capture attach.
//
// Part of the native platform JNI layer; module layout documented in
// platform_internal.h.

#include "platform_internal.h"

#include <cstdarg>

namespace desk {

// 0x19a20c - extract the IHub controller binder from the Intent extras and
// attach the local executor through IHub.transact(10):
//   writeString(package name), writeString(profile), writeStrongBinder(local).
void JNICALL vapp_nativeAgentCapture(JNIEnv* env, jclass, jobject intent) {
  if (!env || !intent)
    return;
  jclass intent_cls = env->GetObjectClass(intent);
  if (!intent_cls) {
    env->ExceptionClear();
    return;
  }
  jmethodID get_bundle = env->GetMethodID(
      intent_cls, "getBundleExtra",
      "(Ljava/lang/String;)Landroid/os/Bundle;");
  jstring key_bundle = env->NewStringUTF("AGENT_BUNDLE");
  jobject bundle = nullptr;
  if (get_bundle && key_bundle)
    bundle = env->CallObjectMethod(intent, get_bundle, key_bundle);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    bundle = nullptr;
  }
  if (key_bundle)
    env->DeleteLocalRef(key_bundle);
  jobject controller = nullptr;
  if (bundle) {
    jclass bundle_cls = env->GetObjectClass(bundle);
    if (bundle_cls) {
      jmethodID get_binder = env->GetMethodID(
          bundle_cls, "getBinder", "(Ljava/lang/String;)Landroid/os/IBinder;");
      jstring key_controller = env->NewStringUTF("AGENT_CONTROLLER");
      if (get_binder && key_controller)
        controller = env->CallObjectMethod(bundle, get_binder, key_controller);
      if (env->ExceptionCheck()) {
        env->ExceptionClear();
        controller = nullptr;
      }
      if (key_controller)
        env->DeleteLocalRef(key_controller);
      env->DeleteLocalRef(bundle_cls);
    }
  }
  if (bundle)
    env->DeleteLocalRef(bundle);
  if (controller) {
    AIBinder* hub = AIBinder_fromJavaBinder(env, controller);
    env->DeleteLocalRef(controller);
    if (hub) {
      static AIBinder_Class* ihub_class = nullptr;
      if (!ihub_class)
        ihub_class = AIBinder_Class_define(
            "com.vdesk.agent.IHub", binder_class_on_create,
            binder_class_on_destroy, binder_class_on_transact);
      if (ihub_class && AIBinder_associateClass(hub, ihub_class)) {
        AIBinder* local = local_executor_binder();
        if (local) {
          char package_name[160] = {};
          const char* dir = g_data_dir;
          if (strncmp(dir, "/data/data/", 11) == 0) {
            snprintf(package_name, sizeof(package_name), "%s", dir + 11);
          } else if (strncmp(dir, "/data/user/0/", 13) == 0) {
            snprintf(package_name, sizeof(package_name), "%s", dir + 13);
          } else if (strncmp(dir, "/data/user/", 11) == 0) {
            const char* slash = strchr(dir + 11, '/');
            if (slash)
              snprintf(package_name, sizeof(package_name), "%s", slash + 1);
          }
          const char* profile = g_target_profile;
          AParcel* in = nullptr;
          binder_status_t st = AIBinder_prepareTransaction(hub, &in);
          if (st == STATUS_OK && in) {
            AParcel_writeString(in, package_name,
                                static_cast<int32_t>(strlen(package_name)));
            AParcel_writeString(in, profile,
                                static_cast<int32_t>(strlen(profile)));
            AParcel_writeStrongBinder(in, local);
            AParcel* out = nullptr;
            st = AIBinder_transact(hub, 10, &in, &out,
                                   static_cast<binder_flags_t>(0));
            if (st == STATUS_OK && out) {
              int32_t reply_value = 0;
              AParcel_readInt32(out, &reply_value);
              AParcel_delete(out);
            }
          }
        }
      }
      AIBinder_decStrong(hub);
    }
  }
  env->DeleteLocalRef(intent_cls);
}

char g_jni_register_error[256] = {};

void set_jni_register_error(const char* format, ...) {
  va_list ap;
  va_start(ap, format);
  vsnprintf(g_jni_register_error, sizeof(g_jni_register_error), format, ap);
  va_end(ap);
}

const char* jni_registration_error() {
  return g_jni_register_error;
}

int register_native_methods(JNIEnv* env, const char* class_name,
                            const JNINativeMethod* methods, int count) {
  if (!env || !class_name || !methods || count < 1) {
    set_jni_register_error("invalid registration arguments");
    return -1;
  }
  jclass cls = env->FindClass(class_name);
  if (!cls) {
    set_jni_register_error("FindClass %s failed", class_name);
    env->ExceptionClear();
    return -1;
  }
  int rc = env->RegisterNatives(cls, methods, count);
  if (env->ExceptionCheck()) {
    set_jni_register_error("RegisterNatives %s threw (rc=%d)", class_name, rc);
    env->ExceptionClear();
    rc = rc == 0 ? -1 : rc;
  } else if (rc != 0) {
    set_jni_register_error("RegisterNatives %s failed rc=%d", class_name, rc);
  }
  env->DeleteLocalRef(cls);
  return rc;
}


int register_agent_main_jni(JNIEnv* env) {
  static const JNINativeMethod kMethods[] = {
      {const_cast<char*>("nativeRun"), const_cast<char*>("(J)V"),
       reinterpret_cast<void*>(agent_main_nativeRun)},
      {const_cast<char*>("nativeJsResult"),
       const_cast<char*>("(JLjava/lang/String;)V"),
       reinterpret_cast<void*>(agent_main_nativeJsResult)},
      {const_cast<char*>("nativeShotResult"),
       const_cast<char*>("(JILjava/lang/String;)V"),
       reinterpret_cast<void*>(agent_main_nativeShotResult)},
  };
  int rc = register_native_methods(env, "com/sanbuff/virtual/AgentMain", kMethods, 3);
  if (!g_agent_main_class) {
    jclass local = env->FindClass("com/sanbuff/virtual/AgentMain");
    if (local) {
      g_agent_main_class = static_cast<jclass>(env->NewGlobalRef(local));
      if (g_agent_main_class)
        g_agent_main_post =
            env->GetStaticMethodID(g_agent_main_class, "post", "(J)V");
      env->DeleteLocalRef(local);
      if (env->ExceptionCheck())
        env->ExceptionClear();
    } else {
      env->ExceptionClear();
    }
  }
  return rc;
}

int register_native_transport_jni(JNIEnv* env) {
  static const JNINativeMethod kMethods[] = {
      {const_cast<char*>("nativeSetExecutor"),
       const_cast<char*>("(Ljava/lang/String;Landroid/os/IBinder;)V"),
       reinterpret_cast<void*>(transport_nativeSetExecutor)},
      {const_cast<char*>("nativeExec"),
       const_cast<char*>(
           "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeExec)},
      {const_cast<char*>("nativeExecAs"),
       const_cast<char*>(
           "(Ljava/lang/String;Ljava/lang/String;I)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeExecAs)},
      {const_cast<char*>("nativeSetTargetPid"),
       const_cast<char*>("(Ljava/lang/String;I)V"),
       reinterpret_cast<void*>(transport_nativeSetTargetPid)},
      {const_cast<char*>("nativeRealMaps"),
       const_cast<char*>(
           "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeRealMaps)},
      {const_cast<char*>("nativeListTargets"),
       const_cast<char*>("()Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeListTargets)},
      {const_cast<char*>("nativeProfileMetrics"),
       const_cast<char*>("(Ljava/lang/String;)[I"),
       reinterpret_cast<void*>(transport_nativeProfileMetrics)},
      {const_cast<char*>("nativeCatalogJson"),
       const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeCatalogJson)},
      {const_cast<char*>("nativeCatalogToolsJson"),
       const_cast<char*>("()Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeCatalogToolsJson)},
      {const_cast<char*>("nativeCatalogGroup"),
       const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeCatalogGroup)},
      {const_cast<char*>("nativeCapabilityLevel"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(transport_nativeCapabilityLevel)},
      {const_cast<char*>("nativeIsDeveloperOnly"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(transport_nativeIsDeveloperOnly)},
      {const_cast<char*>("nativeSessionRecord"),
       const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;"
                         "Ljava/lang/String;ZIJI)V"),
       reinterpret_cast<void*>(transport_nativeSessionRecord)},
      {const_cast<char*>("nativeSessionJson"),
       const_cast<char*>("(Ljava/lang/String;I)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeSessionJson)},
      {const_cast<char*>("nativeSessionClear"),
       const_cast<char*>("(Ljava/lang/String;)V"),
       reinterpret_cast<void*>(transport_nativeSessionClear)},
      {const_cast<char*>("nativeAuthCheck"),
       const_cast<char*>("(Ljava/lang/String;IZZZZ)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeAuthCheck)},
      {const_cast<char*>("nativeDispatch"),
       const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;IZZZZ"
                         "Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeDispatch)},
      {const_cast<char*>("nativeAgentPrompt"),
       const_cast<char*>("(Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeAgentPrompt)},
      {const_cast<char*>("nativeActionCommand"),
       const_cast<char*>(
           "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"),
       reinterpret_cast<void*>(transport_nativeActionCommand)},
      {const_cast<char*>("nativeCommandRole"),
       const_cast<char*>("(Ljava/lang/String;)I"),
       reinterpret_cast<void*>(transport_nativeCommandRole)},
      {const_cast<char*>("nativeMemorySkipped"),
       const_cast<char*>("(Ljava/lang/String;)Z"),
       reinterpret_cast<void*>(transport_nativeMemorySkipped)},
  };
  return register_native_methods(env, "com/sanbuff/ai/platform/NativeTransport",
                                 kMethods, 21);
}

int register_agent_gateway_jni(JNIEnv* env) {
  static const JNINativeMethod kMethods[] = {
      {const_cast<char*>("nativeStart"),
       const_cast<char*>("(Ljava/lang/String;Ljava/lang/Object;)I"),
       reinterpret_cast<void*>(gateway_nativeStart)},
      {const_cast<char*>("nativeStop"), const_cast<char*>("()V"),
       reinterpret_cast<void*>(gateway_nativeStop)},
      {const_cast<char*>("nativeRunning"), const_cast<char*>("()I"),
       reinterpret_cast<void*>(gateway_nativeRunning)},
  };
  return register_native_methods(env, "com/sanbuff/ai/platform/AgentGateway",
                                 kMethods, 3);
}


// ---------------------------------------------------------------------------
// Hidden-API exemption used before reflective framework calls (target
// activity hosting, service dispatch).  Returns 0 on success and a negative
// stage code when the platform denied it.
// ---------------------------------------------------------------------------
int engine_exempt_hidden_api(JNIEnv* e) {
  static bool attempted = false;
  if (attempted)
    return 0;
  attempted = true;
  if (!e)
    return -10;
  jclass vmcls = e->FindClass("dalvik/system/VMRuntime");
  if (!vmcls) {
    e->ExceptionClear();
    return -1;
  }
  jmethodID get_runtime = e->GetStaticMethodID(
      vmcls, "getRuntime", "()Ldalvik/system/VMRuntime;");
  if (!get_runtime) {
    e->ExceptionClear();
    e->DeleteLocalRef(vmcls);
    return -2;
  }
  jobject runtime = e->CallStaticObjectMethod(vmcls, get_runtime);
  if (e->ExceptionCheck() || !runtime) {
    e->ExceptionClear();
    e->DeleteLocalRef(vmcls);
    return -3;
  }
  jmethodID set_exemptions = e->GetMethodID(
      vmcls, "setHiddenApiExemptions", "([Ljava/lang/String;)V");
  if (!set_exemptions) {
    e->ExceptionClear();
    e->DeleteLocalRef(runtime);
    e->DeleteLocalRef(vmcls);
    return -4;
  }
  jclass str_cls = e->FindClass("java/lang/String");
  jobjectArray arr = nullptr;
  jstring all = nullptr;
  if (str_cls) {
    arr = e->NewObjectArray(1, str_cls, nullptr);
    all = e->NewStringUTF("L");
    if (arr && all)
      e->SetObjectArrayElement(arr, 0, all);
  }
  int rc = 0;
  if (!arr || !all) {
    rc = -5;
  } else {
    e->CallVoidMethod(runtime, set_exemptions, arr);
    if (e->ExceptionCheck()) {
      e->ExceptionClear();
      rc = -6;
    }
  }
  if (all)
    e->DeleteLocalRef(all);
  if (arr)
    e->DeleteLocalRef(arr);
  if (str_cls)
    e->DeleteLocalRef(str_cls);
  e->DeleteLocalRef(runtime);
  e->DeleteLocalRef(vmcls);
  return rc;
}

int register_vapp_agent_capture_jni(JNIEnv* env) {
  static const JNINativeMethod kMethods[] = {
      {const_cast<char*>("nativeAgentCapture"),
       const_cast<char*>("(Landroid/content/Intent;)V"),
       reinterpret_cast<void*>(vapp_nativeAgentCapture)},
  };
  return register_native_methods(env, "com/sanbuff/virtual/VApp", kMethods, 1);
}

}  // namespace desk
