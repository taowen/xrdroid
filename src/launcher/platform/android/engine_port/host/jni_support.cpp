#include "engine_internal.h"
#include "jni_support.h"
#include <android/log.h>
#include <cstring>

namespace desk::host {

void host_log(const char* fmt, ...) {
  char path[700] = {};
  if (!build_private_path("target_host.log", path, sizeof(path)))
    return;
  FILE* fp = fopen(path, "a");
  if (!fp)
    return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(fp, fmt, ap);
  va_end(ap);
  fputc('\n', fp);
  fclose(fp);
}

void clear_exception(JNIEnv* env, const char* where) {
  if (!env || !env->ExceptionCheck())
    return;
  jthrowable ex = env->ExceptionOccurred();
  env->ExceptionClear();
  char msg[512] = {};
  if (ex) {
    jclass ex_cls = env->GetObjectClass(ex);
    if (ex_cls) {
      jmethodID to_string =
          env->GetMethodID(ex_cls, "toString", "()Ljava/lang/String;");
      if (to_string) {
        jstring js = static_cast<jstring>(env->CallObjectMethod(ex, to_string));
        if (env->ExceptionCheck()) {
          env->ExceptionClear();
        } else if (js) {
          jni_copy_string(env, js, msg, sizeof(msg));
          env->DeleteLocalRef(js);
        }
      }
      env->DeleteLocalRef(ex_cls);
    }
    env->DeleteLocalRef(ex);
  }
  __android_log_print(ANDROID_LOG_WARN, "XrGame", "JNI exception at %s: %s", where, msg);
  host_log("JNI exception at %s: %s", where, msg[0] ? msg : "(none)");
}

jobject new_jstring(JNIEnv* env, const char* value) {
  return env->NewStringUTF(value ? value : "");
}

jobject get_obj_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                      const char* sig) {
  if (!env || !obj || !cls)
    return nullptr;
  jfieldID fid = env->GetFieldID(cls, name, sig);
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return nullptr;
  }
  jobject value = env->GetObjectField(obj, fid);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return nullptr;
  }
  return value;
}

bool set_obj_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   const char* sig, jobject value) {
  if (!env || !obj || !cls)
    return false;
  jfieldID fid = env->GetFieldID(cls, name, sig);
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return false;
  }
  env->SetObjectField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

bool set_int_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                   jint value) {
  if (!env || !obj || !cls)
    return false;
  jfieldID fid = env->GetFieldID(cls, name, "I");
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return false;
  }
  env->SetIntField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

bool set_boolean_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                       jboolean value) {
  if (!env || !obj || !cls)
    return false;
  jfieldID fid = env->GetFieldID(cls, name, "Z");
  if (env->ExceptionCheck() || !fid) {
    clear_exception(env, name);
    return false;
  }
  env->SetBooleanField(obj, fid, value);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

bool set_string_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                      const char* value) {
  if (!env || !obj || !cls || !value)
    return false;
  jobject js = new_jstring(env, value);
  if (!js)
    return false;
  bool ok = set_obj_field(env, obj, cls, name, "Ljava/lang/String;", js);
  env->DeleteLocalRef(js);
  return ok;
}

jobject call_obj(JNIEnv* env, jobject obj, jclass cls, const char* name,
                 const char* sig, jvalue* args) {
  if (!env || !obj || !cls)
    return nullptr;
  jmethodID mid = env->GetMethodID(cls, name, sig);
  if (env->ExceptionCheck() || !mid) {
    clear_exception(env, name);
    return nullptr;
  }
  jobject result = env->CallObjectMethodA(obj, mid, args);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return nullptr;
  }
  return result;
}

bool call_void(JNIEnv* env, jobject obj, jclass cls, const char* name,
               const char* sig, jvalue* args) {
  if (!env || !obj || !cls)
    return false;
  jmethodID mid = env->GetMethodID(cls, name, sig);
  if (env->ExceptionCheck() || !mid) {
    clear_exception(env, name);
    return false;
  }
  env->CallVoidMethodA(obj, mid, args);
  if (env->ExceptionCheck()) {
    clear_exception(env, name);
    return false;
  }
  return true;
}

jobject class_for_name(JNIEnv* env, const char* dotted, jobject loader) {
  jclass cls_cls = env->FindClass("java/lang/Class");
  if (!cls_cls)
    return nullptr;
  jmethodID for_name = env->GetStaticMethodID(
      cls_cls, "forName",
      "(Ljava/lang/String;ZLjava/lang/ClassLoader;)Ljava/lang/Class;");
  jobject result = nullptr;
  if (for_name) {
    jstring name = static_cast<jstring>(new_jstring(env, dotted));
    jvalue args[3];
    args[0].l = name;
    args[1].z = JNI_TRUE;
    args[2].l = loader;
    result = env->CallStaticObjectMethodA(cls_cls, for_name, args);
    if (env->ExceptionCheck()) {
      clear_exception(env, dotted);
      result = nullptr;
    }
    env->DeleteLocalRef(name);
  } else {
    clear_exception(env, "Class.forName lookup");
  }
  env->DeleteLocalRef(cls_cls);
  return result;
}

jobject new_instance(JNIEnv* env, jobject clazz) {
  if (!env || !clazz)
    return nullptr;
  jclass cls_cls = env->FindClass("java/lang/Class");
  jclass obj_cls = env->FindClass("java/lang/Object");
  jobject instance = nullptr;
  jobject ctor = nullptr;
  jobjectArray empty_types = nullptr;
  if (!cls_cls || !obj_cls) {
    clear_exception(env, "new_instance classes");
    goto done;
  }
  {
    jmethodID get_ctor = env->GetMethodID(
        cls_cls, "getDeclaredConstructor",
        "([Ljava/lang/Class;)Ljava/lang/reflect/Constructor;");
    if (!get_ctor) {
      clear_exception(env, "getDeclaredConstructor lookup");
      goto done;
    }
    empty_types = env->NewObjectArray(0, cls_cls, nullptr);
    ctor = env->CallObjectMethod(clazz, get_ctor, empty_types);
    if (env->ExceptionCheck()) {
      clear_exception(env, "getDeclaredConstructor");
      ctor = nullptr;
      goto done;
    }
  }
  if (ctor) {
    jclass ctor_cls = env->FindClass("java/lang/reflect/Constructor");
    jclass acc_cls = env->FindClass("java/lang/reflect/AccessibleObject");
    jmethodID set_acc =
        acc_cls ? env->GetMethodID(acc_cls, "setAccessible", "(Z)V") : nullptr;
    if (set_acc) {
      env->CallVoidMethod(ctor, set_acc, JNI_TRUE);
      if (env->ExceptionCheck())
        clear_exception(env, "Constructor.setAccessible");
    }
    jmethodID new_inst = ctor_cls ? env->GetMethodID(
                                       ctor_cls, "newInstance",
                                       "([Ljava/lang/Object;)Ljava/lang/Object;")
                                  : nullptr;
    if (new_inst) {
      jobjectArray empty_args = env->NewObjectArray(0, obj_cls, nullptr);
      instance = env->CallObjectMethod(ctor, new_inst, empty_args);
      if (env->ExceptionCheck()) {
        clear_exception(env, "Constructor.newInstance");
        instance = nullptr;
      }
      env->DeleteLocalRef(empty_args);
    } else {
      clear_exception(env, "Constructor.newInstance lookup");
    }
    if (ctor_cls)
      env->DeleteLocalRef(ctor_cls);
    if (acc_cls)
      env->DeleteLocalRef(acc_cls);
  }
done:
  if (ctor)
    env->DeleteLocalRef(ctor);
  if (empty_types)
    env->DeleteLocalRef(empty_types);
  if (cls_cls)
    env->DeleteLocalRef(cls_cls);
  if (obj_cls)
    env->DeleteLocalRef(obj_cls);
  return instance;
}

jobject box_int(JNIEnv* env, jint value) {
  jclass cls = env->FindClass("java/lang/Integer");
  if (!cls)
    return nullptr;
  jmethodID value_of =
      env->GetStaticMethodID(cls, "valueOf", "(I)Ljava/lang/Integer;");
  jobject result =
      value_of ? env->CallStaticObjectMethod(cls, value_of, value) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = nullptr;
  }
  env->DeleteLocalRef(cls);
  return result;
}

jobject box_bool(JNIEnv* env, jboolean value) {
  jclass cls = env->FindClass("java/lang/Boolean");
  if (!cls)
    return nullptr;
  jmethodID value_of =
      env->GetStaticMethodID(cls, "valueOf", "(Z)Ljava/lang/Boolean;");
  jobject result =
      value_of ? env->CallStaticObjectMethod(cls, value_of, value) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = nullptr;
  }
  env->DeleteLocalRef(cls);
  return result;
}

jobject box_long(JNIEnv* env, jlong value) {
  jclass cls = env->FindClass("java/lang/Long");
  if (!cls)
    return nullptr;
  jmethodID value_of =
      env->GetStaticMethodID(cls, "valueOf", "(J)Ljava/lang/Long;");
  jobject result =
      value_of ? env->CallStaticObjectMethod(cls, value_of, value) : nullptr;
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    result = nullptr;
  }
  env->DeleteLocalRef(cls);
  return result;
}

bool read_string_field(JNIEnv* env, jobject obj, jclass cls, const char* name,
                       char* out, size_t size) {
  jobject value = get_obj_field(env, obj, cls, name, "Ljava/lang/String;");
  if (!value)
    return false;
  bool ok = jni_copy_string(env, static_cast<jstring>(value), out, size);
  env->DeleteLocalRef(value);
  return ok && out[0];
}

}  // namespace desk::host
