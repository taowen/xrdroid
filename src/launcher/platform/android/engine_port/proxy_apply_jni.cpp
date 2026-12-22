// JNI entry of com.vdesk.ProxyApplyTask (libnative.so).
// Reconstructed from lib/arm64-v8a/libnative.so:
//   0x196908 Java_com_vdesk_ProxyApplyTask_nativeZygotePreload (40 bytes)
//   0x196094 zygote_preload_impl (2164 bytes) - runs in the preload helper process.

#include "vapp_native.h"

#include <cstdio>
#include <cstring>

namespace desk {

int g_zygote_preloaded = 0;  // 0x17ca990

// --- engine helpers (addresses are original .so vaddrs) ----------------------
bool zygote_preload_allowed();                     // 0x13a740
// Parses the target APK manifest (0x19a7e8) and returns its
// android:zygotePreloadName value (0x19ca40).
bool zygote_preload_class_name(char* out, size_t size);
// Resolves the current ActivityThread/LoadedApk and its ClassLoader
// (0x195b34 chain + getClassLoader call).
jobject zygote_class_loader(JNIEnv* env);
// Resolves the target ApplicationInfo through the ActivityThread refs,
// falling back to the cached global ref (0x17fbb0).
jobject zygote_application_info(JNIEnv* env);
void set_virtual_uid(int uid);                      // 0x13bc20
void set_virtual_gid(int gid);                      // 0x1a8f2c
void restore_zygote_state();                        // 0x1ee2b4
void write_selinux_context(const char* context);    // 0x13a9f8

}  // namespace desk

extern "C" JNIEXPORT void JNICALL
Java_com_vdesk_ProxyApplyTask_nativeZygotePreload(JNIEnv* env, jclass) {
  if (env == nullptr || desk::g_zygote_preloaded != 0)
    return;
  if (!desk::zygote_preload_allowed())
    return;

  // 1. Read android:zygotePreloadName from the target APK manifest.
  char preload_name[256] = {};
  if (!desk::zygote_preload_class_name(preload_name, sizeof(preload_name)))
    return;
  if (preload_name[0] == '\0')
    return;

  // 2. Obtain the target ApplicationInfo object.
  jobject app_info = desk::zygote_application_info(env);
  if (!app_info)
    return;

  // 3. Resolve the class loader and load the preload class by name.
  jobject class_loader = desk::zygote_class_loader(env);
  if (!class_loader) {
    env->DeleteLocalRef(app_info);
    return;
  }
  jclass loader_class = env->GetObjectClass(class_loader);
  jmethodID load_class =
      loader_class ? env->GetMethodID(loader_class, "loadClass",
                                      "(Ljava/lang/String;)Ljava/lang/Class;")
                   : nullptr;
  if (env->ExceptionCheck())
    env->ExceptionClear();
  if (loader_class)
    env->DeleteLocalRef(loader_class);
  if (!load_class) {
    env->DeleteLocalRef(class_loader);
    env->DeleteLocalRef(app_info);
    return;
  }

  desk::g_zygote_preloaded = 1;
  jstring task_label = env->NewStringUTF(preload_name);
  jobject preload_class =
      env->CallObjectMethod(class_loader, load_class, task_label);
  env->ExceptionClear();

  if (preload_class) {
    jclass cls = static_cast<jclass>(preload_class);
    // The preload class has a no-argument constructor; doPreload receives the
    // ApplicationInfo object.
    jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
    jmethodID do_preload =
        env->GetMethodID(cls, "doPreload",
                         "(Landroid/content/pm/ApplicationInfo;)V");
    env->ExceptionClear();
    jobject instance = nullptr;
    if (ctor)
      instance = env->NewObject(cls, ctor);
    env->ExceptionClear();

    if (instance && do_preload) {
      // The virtual uid is read from ApplicationInfo.uid at runtime.
      jint uid = -1;
      jclass app_info_class = env->GetObjectClass(app_info);
      if (app_info_class) {
        jfieldID uid_field = env->GetFieldID(app_info_class, "uid", "I");
        if (uid_field)
          uid = env->GetIntField(app_info, uid_field);
        env->ExceptionClear();
        env->DeleteLocalRef(app_info_class);
      }

      desk::set_virtual_uid(uid);
      desk::set_virtual_gid(uid);
      desk::restore_zygote_state();
      desk::write_selinux_context("u:r:app_zygote:s0:c512,c768");
      env->CallVoidMethod(instance, do_preload, app_info);
      desk::write_selinux_context("u:r:isolated_app:s0:c512,c768");
      desk::set_virtual_uid(-1);
      desk::set_virtual_gid(-1);
      if (env->ExceptionCheck())
        env->ExceptionClear();
    }

    if (instance)
      env->DeleteLocalRef(instance);
    env->DeleteLocalRef(preload_class);
  }
  if (task_label)
    env->DeleteLocalRef(task_label);
  env->DeleteLocalRef(class_loader);
  env->DeleteLocalRef(app_info);
}
