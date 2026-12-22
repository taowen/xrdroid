#include "attach.h"
#include "context.h"
#include "engine_internal.h"
#include "instrumentation.h"
#include "jni_support.h"

namespace desk::host {

// Reflectively invoke Activity.attach(...) because its parameter list varies
// across framework releases.
bool invoke_activity_attach(JNIEnv* env, jobject activity, jobject context,
                            jobject at, jobject instrumentation, jobject token,
                            jint ident, jobject app, jobject intent,
                            jobject activity_info, jobject label) {
  jclass class_cls = env->FindClass("java/lang/Class");
  jclass method_cls = env->FindClass("java/lang/reflect/Method");
  jclass acc_cls = env->FindClass("java/lang/reflect/AccessibleObject");
  jclass obj_cls = env->FindClass("java/lang/Object");
  jobject activity_cls = nullptr;
  jobjectArray methods = nullptr;
  jobject chosen = nullptr;
  jobjectArray types = nullptr;
  jobjectArray args = nullptr;
  jobject cfg = nullptr;
  bool invoked = false;
  int chosen_count = 0;
  if (!class_cls || !method_cls || !acc_cls || !obj_cls) {
    clear_exception(env, "attach reflection classes");
    goto done;
  }
  activity_cls = class_for_name(env, "android.app.Activity", nullptr);
  if (!activity_cls) {
    clear_exception(env, "Activity class");
    goto done;
  }
  {
    jmethodID get_declared = env->GetMethodID(
        class_cls, "getDeclaredMethods", "()[Ljava/lang/reflect/Method;");
    if (!get_declared) {
      clear_exception(env, "getDeclaredMethods lookup");
      goto done;
    }
    methods = static_cast<jobjectArray>(
        env->CallObjectMethod(activity_cls, get_declared));
    if (env->ExceptionCheck()) {
      clear_exception(env, "getDeclaredMethods");
      methods = nullptr;
      goto done;
    }
  }
  {
    jmethodID m_get_name =
        env->GetMethodID(method_cls, "getName", "()Ljava/lang/String;");
    jmethodID m_get_types = env->GetMethodID(
        method_cls, "getParameterTypes", "()[Ljava/lang/Class;");
    if (!m_get_name || !m_get_types) {
      clear_exception(env, "Method metadata lookup");
      goto done;
    }
    jsize n = env->GetArrayLength(methods);
    for (jsize i = 0; i < n; i++) {
      jobject m = env->GetObjectArrayElement(methods, i);
      if (!m)
        continue;
      jstring name = static_cast<jstring>(env->CallObjectMethod(m, m_get_name));
      if (env->ExceptionCheck()) {
        clear_exception(env, "Method.getName");
        env->DeleteLocalRef(m);
        continue;
      }
      char buf[64] = {};
      jni_copy_string(env, name, buf, sizeof(buf));
      env->DeleteLocalRef(name);
      if (strcmp(buf, "attach") == 0) {
        types = static_cast<jobjectArray>(
            env->CallObjectMethod(m, m_get_types));
        if (env->ExceptionCheck()) {
          clear_exception(env, "getParameterTypes");
          types = nullptr;
          env->DeleteLocalRef(m);
          continue;
        }
        if (types && env->GetArrayLength(types) >= 10) {
          chosen = m;
          chosen_count = env->GetArrayLength(types);
          break;
        }
        if (types) {
          env->DeleteLocalRef(types);
          types = nullptr;
        }
      }
      env->DeleteLocalRef(m);
    }
  }
  if (!chosen || !types) {
    host_log("attach: no attach method found");
    goto done;
  }
  {
    jmethodID set_acc = env->GetMethodID(acc_cls, "setAccessible", "(Z)V");
    if (set_acc) {
      env->CallVoidMethod(chosen, set_acc, JNI_TRUE);
      if (env->ExceptionCheck())
        clear_exception(env, "Method.setAccessible");
    }
  }
  {
    jmethodID invoke = env->GetMethodID(
        method_cls, "invoke",
        "(Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;");
    jmethodID get_name =
        env->GetMethodID(class_cls, "getName", "()Ljava/lang/String;");
    if (!invoke || !get_name) {
      clear_exception(env, "Method.invoke/getName lookup");
      goto done;
    }
    args = env->NewObjectArray(chosen_count, obj_cls, nullptr);
    if (!args) {
      clear_exception(env, "args array");
      goto done;
    }
    // Configuration snapshot from target resources.
    {
      jobject resources = jni_call_object(env, app, "getResources",
                                          "()Landroid/content/res/Resources;");
      if (resources) {
        jclass res_cls = env->FindClass("android/content/res/Resources");
        jobject cfg_local = nullptr;
        if (res_cls) {
          jmethodID get_cfg = env->GetMethodID(
              res_cls, "getConfiguration", "()Landroid/content/res/Configuration;");
          if (get_cfg) {
            cfg_local = env->CallObjectMethod(resources, get_cfg);
            if (env->ExceptionCheck()) {
              clear_exception(env, "Resources.getConfiguration");
              cfg_local = nullptr;
            }
          }
          env->DeleteLocalRef(res_cls);
        }
        if (cfg_local) {
          jclass cfg_cls = env->FindClass("android/content/res/Configuration");
          if (cfg_cls) {
            jmethodID cfg_ctor = env->GetMethodID(
                cfg_cls, "<init>",
                "(Landroid/content/res/Configuration;)V");
            if (cfg_ctor) {
              cfg = env->NewObject(cfg_cls, cfg_ctor, cfg_local);
              if (env->ExceptionCheck()) {
                clear_exception(env, "new Configuration");
                cfg = nullptr;
              }
            }
            env->DeleteLocalRef(cfg_cls);
          }
          env->DeleteLocalRef(cfg_local);
        }
        env->DeleteLocalRef(resources);
      }
    }
    int ibinder_index = 0;
    for (jsize i = 0; i < chosen_count; i++) {
      jobject ptype = env->GetObjectArrayElement(types, i);
      char pname[128] = {};
      if (ptype) {
        jstring pn = static_cast<jstring>(env->CallObjectMethod(ptype, get_name));
        if (env->ExceptionCheck()) {
          clear_exception(env, "Class.getName");
        } else if (pn) {
          jni_copy_string(env, pn, pname, sizeof(pname));
          env->DeleteLocalRef(pn);
        }
        env->DeleteLocalRef(ptype);
      }
      jobject arg = nullptr;
      bool temp_arg = false;
      if (strcmp(pname, "android.content.Context") == 0) {
        arg = context;
      } else if (strcmp(pname, "android.app.ActivityThread") == 0) {
        arg = at;
      } else if (strcmp(pname, "android.app.Instrumentation") == 0) {
        arg = instrumentation;
      } else if (strcmp(pname, "android.os.IBinder") == 0) {
        arg = ibinder_index++ == 0 ? token : nullptr;
      } else if (strcmp(pname, "int") == 0) {
        arg = box_int(env, ident);
        temp_arg = true;
      } else if (strcmp(pname, "android.app.Application") == 0) {
        arg = app;
      } else if (strcmp(pname, "android.content.Intent") == 0) {
        arg = intent;
      } else if (strcmp(pname, "android.content.pm.ActivityInfo") == 0) {
        arg = activity_info;
      } else if (strcmp(pname, "java.lang.CharSequence") == 0) {
        arg = label;
      } else if (strcmp(pname, "android.content.res.Configuration") == 0) {
        arg = cfg;
      } else if (strcmp(pname, "boolean") == 0) {
        arg = box_bool(env, JNI_FALSE);
        temp_arg = true;
      } else if (strcmp(pname, "long") == 0) {
        arg = box_long(env, 0);
        temp_arg = true;
      } else if (pname[0] && strchr(pname, '.') == nullptr) {
        arg = box_int(env, 0);
        temp_arg = true;
      }
      if (arg) {
        env->SetObjectArrayElement(args, i, arg);
        if (temp_arg)
          env->DeleteLocalRef(arg);
      }
    }
    env->CallObjectMethod(chosen, invoke, activity, args);
    if (env->ExceptionCheck()) {
      clear_exception(env, "Activity.attach invoke");
    } else {
      invoked = true;
    }
  }
done:
  if (cfg)
    env->DeleteLocalRef(cfg);
  if (args)
    env->DeleteLocalRef(args);
  if (types)
    env->DeleteLocalRef(types);
  if (chosen)
    env->DeleteLocalRef(chosen);
  if (methods)
    env->DeleteLocalRef(methods);
  if (activity_cls)
    env->DeleteLocalRef(activity_cls);
  if (class_cls)
    env->DeleteLocalRef(class_cls);
  if (method_cls)
    env->DeleteLocalRef(method_cls);
  if (acc_cls)
    env->DeleteLocalRef(acc_cls);
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
  return invoked;
}

void JNICALL host_instr_note_request(JNIEnv*, jclass, jint activity_index,
                                     jint request_code) {
  engine_stub_permission_record(static_cast<int>(activity_index),
                                static_cast<int>(request_code));
}

jobject create_host_instrumentation(JNIEnv* env, jobject host,
                                    jobject delegate, jint activity_index) {
  if (!env || !host || !delegate)
    return nullptr;
  jclass cls = helper_load_class(env, host,
                                 "com.sanbuff.stub.HostInstrumentation");
  if (!cls)
    return nullptr;
  JNINativeMethod methods[] = {
      {const_cast<char*>("nativeNoteRequest"), const_cast<char*>("(II)V"),
       reinterpret_cast<void*>(host_instr_note_request)},
      {const_cast<char*>("nativeStartActivity"),
       const_cast<char*>("(ILandroid/content/Intent;I)Z"),
       reinterpret_cast<void*>(host_instr_start_activity)},
      {const_cast<char*>("nativeFinishActivity"),
       const_cast<char*>("(IILandroid/content/Intent;)Z"),
       reinterpret_cast<void*>(host_instr_finish_activity)}};
  if (env->RegisterNatives(cls, methods, 3) != JNI_OK)
    clear_exception(env, "HostInstrumentation.RegisterNatives");
  jmethodID ctor = env->GetMethodID(
      cls, "<init>", "(ILandroid/app/Instrumentation;)V");
  jobject facade = nullptr;
  if (ctor) {
    facade = env->NewObject(cls, ctor, activity_index, delegate);
    if (env->ExceptionCheck()) {
      clear_exception(env, "HostInstrumentation.<init>");
      facade = nullptr;
    }
  } else {
    clear_exception(env, "HostInstrumentation.<init> lookup");
  }
  env->DeleteLocalRef(cls);
  return facade;
}

}  // namespace desk::host
