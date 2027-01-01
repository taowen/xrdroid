// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifdef __ANDROID__
#include <jni.h>
#include <string>

namespace venture::quest_layer::android_activity {

inline void delete_global_ref(JavaVM* vm, jobject ref) {
  if (!vm || !ref) return;
  JNIEnv* env = nullptr;
  const auto status = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (status == JNI_EDETACHED) {
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
  } else if (status != JNI_OK) {
    return;
  }
  env->DeleteGlobalRef(ref);
  if (status == JNI_EDETACHED) vm->DetachCurrentThread();
}

// Finds the best live Activity in ActivityThread.mActivities, preferring the
// real AMS-registered host com.xrdroid.sandbox.StubActivity (whose packageName
// matches Binder.getCallingUid() and declares pvr.app.type=vr) so PICO's
// MRService verifies the client and keeps passthrough (VST) enabled.
inline jobject find_activity(JavaVM* vm, std::string& out_class_name, bool stub_only) {
  out_class_name.clear();
  if (!vm) return nullptr;
  JNIEnv* env = nullptr;
  const auto status = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (status == JNI_EDETACHED) {
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
  } else if (status != JNI_OK) {
    return nullptr;
  }
  jobject best_global = nullptr;
  auto clear_exc = [&] {
    if (env->ExceptionCheck()) env->ExceptionClear();
  };
  if (env->PushLocalFrame(32) == JNI_OK) {
    jclass at_cls = env->FindClass("android/app/ActivityThread");
    clear_exc();
    jmethodID cur_mid = at_cls ? env->GetStaticMethodID(at_cls, "currentActivityThread",
                                                        "()Landroid/app/ActivityThread;") : nullptr;
    clear_exc();
    jobject at = cur_mid ? env->CallStaticObjectMethod(at_cls, cur_mid) : nullptr;
    clear_exc();
    jfieldID map_fid = at_cls ? env->GetFieldID(at_cls, "mActivities", "Landroid/util/ArrayMap;") : nullptr;
    clear_exc();
    jobject map = (at && map_fid) ? env->GetObjectField(at, map_fid) : nullptr;
    clear_exc();
    jclass map_cls = map ? env->GetObjectClass(map) : nullptr;
    jmethodID values_mid = map_cls ? env->GetMethodID(map_cls, "values", "()Ljava/util/Collection;") : nullptr;
    clear_exc();
    jobject values = values_mid ? env->CallObjectMethod(map, values_mid) : nullptr;
    clear_exc();
    jclass col_cls = values ? env->GetObjectClass(values) : nullptr;
    jmethodID iter_mid = col_cls ? env->GetMethodID(col_cls, "iterator", "()Ljava/util/Iterator;") : nullptr;
    clear_exc();
    jobject iter = iter_mid ? env->CallObjectMethod(values, iter_mid) : nullptr;
    clear_exc();
    jclass iter_cls = iter ? env->GetObjectClass(iter) : nullptr;
    jmethodID has_next = iter_cls ? env->GetMethodID(iter_cls, "hasNext", "()Z") : nullptr;
    jmethodID next_mid = iter_cls ? env->GetMethodID(iter_cls, "next", "()Ljava/lang/Object;") : nullptr;
    clear_exc();

    jclass obj_cls = env->FindClass("java/lang/Object");
    jmethodID get_class = obj_cls ? env->GetMethodID(obj_cls, "getClass", "()Ljava/lang/Class;") : nullptr;
    jclass cls_cls = env->FindClass("java/lang/Class");
    jmethodID get_name = cls_cls ? env->GetMethodID(cls_cls, "getName", "()Ljava/lang/String;") : nullptr;
    clear_exc();

    int best_score = 0;
    jobject best_local = nullptr;
    std::string best_name;
    jfieldID rec_act_fid = nullptr;
    jfieldID rec_paused_fid = nullptr;

    while (iter && has_next && next_mid && env->CallBooleanMethod(iter, has_next)) {
      clear_exc();
      jobject rec = env->CallObjectMethod(iter, next_mid);
      clear_exc();
      if (!rec) continue;
      if (!rec_act_fid) {
        jclass rec_cls = env->GetObjectClass(rec);
        rec_act_fid = rec_cls ? env->GetFieldID(rec_cls, "activity", "Landroid/app/Activity;") : nullptr;
        clear_exc();
        rec_paused_fid = rec_cls ? env->GetFieldID(rec_cls, "paused", "Z") : nullptr;
        clear_exc();
        if (rec_cls) env->DeleteLocalRef(rec_cls);
      }
      jobject act = rec_act_fid ? env->GetObjectField(rec, rec_act_fid) : nullptr;
      clear_exc();
      const bool paused = rec_paused_fid ? env->GetBooleanField(rec, rec_paused_fid) == JNI_TRUE : true;
      clear_exc();
      if (act) {
        std::string name;
        if (get_class && get_name) {
          jobject cls = env->CallObjectMethod(act, get_class);
          clear_exc();
          auto jname = cls ? static_cast<jstring>(env->CallObjectMethod(cls, get_name)) : nullptr;
          clear_exc();
          if (jname) {
            if (const char* utf = env->GetStringUTFChars(jname, nullptr)) {
              name = utf;
              env->ReleaseStringUTFChars(jname, utf);
            }
            env->DeleteLocalRef(jname);
          }
          if (cls) env->DeleteLocalRef(cls);
        }
        // A resumed panel and VR host may coexist on different displays.
        // Only the VR host declares pvr.app.type=vr to the PICO runtime.
        const bool is_stub = name == "com.xrdroid.sandbox.StubActivity";
        const int score = stub_only
                              ? (is_stub ? (!paused ? 2 : 1) : 0)
                              : ((!paused && is_stub) ? 4 : (!paused ? 3 : (is_stub ? 2 : 1)));
        if (score > best_score) {
          best_score = score;
          if (best_local) env->DeleteLocalRef(best_local);
          best_local = act;
          best_name = std::move(name);
          act = nullptr;
        }
      }
      if (act) env->DeleteLocalRef(act);
      env->DeleteLocalRef(rec);
    }
    if (best_local) {
      best_global = env->NewGlobalRef(best_local);
      clear_exc();
      if (best_global) out_class_name = std::move(best_name);
      env->DeleteLocalRef(best_local);
    }
    env->PopLocalFrame(nullptr);
  }
  clear_exc();
  if (status == JNI_EDETACHED) vm->DetachCurrentThread();
  return best_global;
}

inline jobject find_resumed(JavaVM* vm, std::string& out_class_name) {
  return find_activity(vm, out_class_name, false);
}

inline jobject find_stub(JavaVM* vm) {
  std::string ignored;
  return find_activity(vm, ignored, true);
}

}  // namespace venture::quest_layer::android_activity
#endif
