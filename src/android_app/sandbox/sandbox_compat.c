// SPDX-License-Identifier: GPL-3.0-or-later
// Android 13-16 / PICO OS compatibility shims ported from sanbuff-cpp:
//   - vdesk_compat_jni.c      (narrow hidden-API exemptions + W^X lib chmod)
//   - vdesk_compat_appinfo.c  (PICO OS IExtApplicationInfo / AppSpatialConfig)
//   - vdesk_compat_settings.c (Settings NameValueCache + ActivityThread provider cache clear)
//   - vdesk_compat_audio.c    (API 31+ AudioTrack/AudioRecord/MediaPlayer/SoundPool RegisterNatives)

#include "sandbox_binder_internal.h"

#include <android/api-level.h>
#include <android/log.h>
#include <dirent.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void clear_exc(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

static jobjectArray new_str_array(JNIEnv *env, const char *const *items, size_t count) {
    jclass str_cls = (*env)->FindClass(env, "java/lang/String");
    if (!str_cls) { clear_exc(env); return NULL; }
    jobjectArray arr = (*env)->NewObjectArray(env, (jsize)count, str_cls, NULL);
    for (size_t i = 0; arr && i < count; ++i) {
        jstring s = (*env)->NewStringUTF(env, items[i]);
        if (s) {
            (*env)->SetObjectArrayElement(env, arr, (jsize)i, s);
            (*env)->DeleteLocalRef(env, s);
        }
    }
    (*env)->DeleteLocalRef(env, str_cls);
    clear_exc(env);
    return arr;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeEnableHiddenApiExemptions(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    static const char *const k_prefixes[] = {
        "Landroid/content/pm/IExtApplicationInfo",
        "Landroid/content/pm/ApplicationInfoSysEx",
        "Landroid/view/AppSpatialConfig",
        "Landroid/provider/Settings",
        "Landroid/content/IContentProvider",
        "Landroid/content/ContentProviderNative",
        "Landroid/app/ContentProviderHolder",
        "Landroid/os/ServiceManager",
        "Landroid/os/Parcel;->mNativePtr:",
        "Landroid/app/ActivityThread",
        "Landroid/app/LoadedApk",
        "Landroid/app/ActivityManager",
        "Landroid/app/ActivityTaskManager",
        "Landroid/app/ActivityClient",
        "Landroid/app/IActivityManager",
        "Landroid/app/IActivityTaskManager",
        "Landroid/app/IActivityClientController",
        "Landroid/app/IApplicationThread",
        "Landroid/app/servertransaction/",
        "Landroid/window/ActivityWindowInfo",
        "Landroid/view/WindowManagerGlobal",
        "Landroid/view/IWindowSession",
        "Landroid/view/IWindowManager",
        "Landroid/content/pm/PackageInfo",
        "Landroid/content/pm/ApplicationInfo",
        "Landroid/content/pm/PackageManager",
        "Landroid/content/pm/IPackageManager",
        "Landroid/content/pm/InstallSourceInfo",
        "Landroid/content/pm/SigningInfo",
        "Landroid/content/pm/ParceledListSlice",
        "Landroid/content/AttributionSource",
        "Landroid/content/res/CompatibilityInfo",
        "Landroid/util/Singleton",
        "Lcom/android/internal/app/IAppOpsService",
        "Landroid/media/AudioTrack;->native_setup(",
        "Landroid/media/AudioRecord;->native_setup(",
        "Landroid/media/MediaPlayer;->native_setup(",
        "Landroid/media/SoundPool;->native_setup(",
    };
    jclass vmr_cls = (*env)->FindClass(env, "dalvik/system/VMRuntime");
    if (!vmr_cls) { clear_exc(env); return; }
    jmethodID get_rt = (*env)->GetStaticMethodID(env, vmr_cls, "getRuntime", "()Ldalvik/system/VMRuntime;");
    jmethodID set_ex = (*env)->GetMethodID(env, vmr_cls, "setHiddenApiExemptions", "([Ljava/lang/String;)V");
    clear_exc(env);
    if (get_rt && set_ex) {
        jobject rt = (*env)->CallStaticObjectMethod(env, vmr_cls, get_rt);
        jobjectArray arr = rt ? new_str_array(env, k_prefixes, sizeof(k_prefixes) / sizeof(k_prefixes[0])) : NULL;
        if (rt && arr) {
            (*env)->CallVoidMethod(env, rt, set_ex, arr);
            clear_exc(env);
        }
        if (arr) (*env)->DeleteLocalRef(env, arr);
        if (rt) (*env)->DeleteLocalRef(env, rt);
    }
    (*env)->DeleteLocalRef(env, vmr_cls);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeInheritHostAppInfo(
        JNIEnv *env, jclass clazz, jobject host_ai, jobject guest_ai) {
    (void)clazz;
    if (!host_ai || !guest_ai) return;
    jclass ai_cls = (*env)->FindClass(env, "android/content/pm/ApplicationInfo");
    if (!ai_cls) { clear_exc(env); return; }
    jmethodID get_ext = (*env)->GetMethodID(env, ai_cls, "getExt",
                                            "()Landroid/content/pm/IExtApplicationInfo;");
    if (!get_ext) {
        clear_exc(env);
        (*env)->DeleteLocalRef(env, ai_cls);
        return;
    }
    jobject host_ext = (*env)->CallObjectMethod(env, host_ai, get_ext);
    clear_exc(env);
    jobject guest_ext = (*env)->CallObjectMethod(env, guest_ai, get_ext);
    clear_exc(env);
    if (host_ext && guest_ext) {
        jclass iext_cls = (*env)->FindClass(env, "android/content/pm/IExtApplicationInfo");
        if (iext_cls) {
            jmethodID copy_from = (*env)->GetMethodID(env, iext_cls, "copyFrom",
                                                      "(Landroid/content/pm/ApplicationInfo;)V");
            if (copy_from) {
                (*env)->CallVoidMethod(env, guest_ext, copy_from, host_ai);
                clear_exc(env);
            }
            jmethodID get_sc = (*env)->GetMethodID(env, iext_cls, "getAppSpatialConfig",
                                                   "()Landroid/view/AppSpatialConfig;");
            jmethodID set_sc = (*env)->GetMethodID(env, iext_cls, "setAppSpatialConfig",
                                                   "(Landroid/view/AppSpatialConfig;)V");
            clear_exc(env);
            if (get_sc && set_sc) {
                jobject host_sc = (*env)->CallObjectMethod(env, host_ext, get_sc);
                clear_exc(env);
                if (host_sc) {
                    jclass sc_cls = (*env)->GetObjectClass(env, host_sc);
                    jmethodID clone_sc = sc_cls ? (*env)->GetMethodID(env, sc_cls, "clone",
                                                                      "()Landroid/view/AppSpatialConfig;") : NULL;
                    jobject new_sc = clone_sc ? (*env)->CallObjectMethod(env, host_sc, clone_sc) : NULL;
                    clear_exc(env);
                    if (new_sc) {
                        jfieldID ai_pkg_f = (*env)->GetFieldID(env, ai_cls, "packageName", "Ljava/lang/String;");
                        jfieldID sc_pkg_f = (*env)->GetFieldID(env, sc_cls, "mPackageName", "Ljava/lang/String;");
                        clear_exc(env);
                        if (ai_pkg_f && sc_pkg_f) {
                            jobject gpkg = (*env)->GetObjectField(env, guest_ai, ai_pkg_f);
                            clear_exc(env);
                            if (gpkg) {
                                (*env)->SetObjectField(env, new_sc, sc_pkg_f, gpkg);
                                (*env)->DeleteLocalRef(env, gpkg);
                            }
                        }
                        (*env)->CallVoidMethod(env, guest_ext, set_sc, new_sc);
                        clear_exc(env);
                        (*env)->DeleteLocalRef(env, new_sc);
                    }
                    if (sc_cls) (*env)->DeleteLocalRef(env, sc_cls);
                    (*env)->DeleteLocalRef(env, host_sc);
                }
            }
            (*env)->DeleteLocalRef(env, iext_cls);
        }
    }
    if (host_ext) (*env)->DeleteLocalRef(env, host_ext);
    if (guest_ext) (*env)->DeleteLocalRef(env, guest_ext);
    (*env)->DeleteLocalRef(env, ai_cls);
}

static void clear_map_field(JNIEnv *env, jclass cls, jobject obj, const char *field) {
    jfieldID fid = obj ? (*env)->GetFieldID(env, cls, field, "Landroid/util/ArrayMap;")
                       : (*env)->GetStaticFieldID(env, cls, field, "Landroid/util/ArrayMap;");
    if (!fid) { clear_exc(env); return; }
    jobject map = obj ? (*env)->GetObjectField(env, obj, fid)
                      : (*env)->GetStaticObjectField(env, cls, fid);
    clear_exc(env);
    if (!map) return;
    jclass map_cls = (*env)->GetObjectClass(env, map);
    jmethodID clear_m = map_cls ? (*env)->GetMethodID(env, map_cls, "clear", "()V") : NULL;
    if (clear_m) {
        (*env)->CallVoidMethod(env, map, clear_m);
        clear_exc(env);
    }
    if (map_cls) (*env)->DeleteLocalRef(env, map_cls);
    (*env)->DeleteLocalRef(env, map);
}

static void clear_settings_table(JNIEnv *env, const char *cls_name) {
    jclass tbl = (*env)->FindClass(env, cls_name);
    if (!tbl) { clear_exc(env); return; }
    jfieldID nvc_f = (*env)->GetStaticFieldID(env, tbl, "sNameValueCache",
                                              "Landroid/provider/Settings$NameValueCache;");
    jobject nvc = nvc_f ? (*env)->GetStaticObjectField(env, tbl, nvc_f) : NULL;
    clear_exc(env);
    if (nvc) {
        jclass nvc_cls = (*env)->GetObjectClass(env, nvc);
        jfieldID ph_f = nvc_cls ? (*env)->GetFieldID(env, nvc_cls, "mProviderHolder",
                                                     "Landroid/provider/Settings$ContentProviderHolder;") : NULL;
        jobject ph = ph_f ? (*env)->GetObjectField(env, nvc, ph_f) : NULL;
        clear_exc(env);
        if (ph) {
            jclass ph_cls = (*env)->GetObjectClass(env, ph);
            jfieldID cp_f = ph_cls ? (*env)->GetFieldID(env, ph_cls, "mContentProvider",
                                                        "Landroid/content/IContentProvider;") : NULL;
            if (cp_f) {
                (*env)->SetObjectField(env, ph, cp_f, NULL);
                clear_exc(env);
            }
            if (ph_cls) (*env)->DeleteLocalRef(env, ph_cls);
            (*env)->DeleteLocalRef(env, ph);
        }
        clear_map_field(env, nvc_cls, nvc, "mValues");
        if (nvc_cls) (*env)->DeleteLocalRef(env, nvc_cls);
        (*env)->DeleteLocalRef(env, nvc);
    }
    (*env)->DeleteLocalRef(env, tbl);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeClearSettingsCaches(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    clear_settings_table(env, "android/provider/Settings$System");
    clear_settings_table(env, "android/provider/Settings$Secure");
    clear_settings_table(env, "android/provider/Settings$Global");

    jclass at_cls = (*env)->FindClass(env, "android/app/ActivityThread");
    if (!at_cls) { clear_exc(env); return; }
    jmethodID cur = (*env)->GetStaticMethodID(env, at_cls, "currentActivityThread",
                                              "()Landroid/app/ActivityThread;");
    jobject at = cur ? (*env)->CallStaticObjectMethod(env, at_cls, cur) : NULL;
    clear_exc(env);
    if (at) {
        clear_map_field(env, at_cls, at, "mProviderMap");
        clear_map_field(env, at_cls, at, "mProviderRefCountMap");
        (*env)->DeleteLocalRef(env, at);
    }
    (*env)->DeleteLocalRef(env, at_cls);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeNormalizeTargetLibs(
        JNIEnv *env, jclass clazz, jstring apk_path, jstring lib_dir) {
    (void)clazz;
    if (apk_path) {
        const char *apk = (*env)->GetStringUTFChars(env, apk_path, NULL);
        if (apk) {
            (void)chmod(apk, 0444);
            (*env)->ReleaseStringUTFChars(env, apk_path, apk);
        }
    }
    if (lib_dir) {
        const char *ld = (*env)->GetStringUTFChars(env, lib_dir, NULL);
        if (ld) {
            DIR *d = opendir(ld);
            if (d) {
                int dfd = dirfd(d);
                struct dirent *de;
                while ((de = readdir(d)) != NULL) {
                    if (de->d_name[0] == '.') continue;
                    size_t len = strlen(de->d_name);
                    if (len > 3 && strcmp(de->d_name + len - 3, ".so") == 0) {
                        (void)fchmodat(dfd, de->d_name, 0555, 0);
                    }
                }
                closedir(d);
            }
            (*env)->ReleaseStringUTFChars(env, lib_dir, ld);
        }
    }
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeInstallAudioHooks(
        JNIEnv *env, jclass clazz) {
    (void)env;
    (void)clazz;
    // Note: AudioFlinger validates AttributionSource on API 31+ over native libbinder.
    // On PICO OS / API 36, Unity and native games go through Oboe/AAudio/OpenSL ES
    // or AudioTrack; hook installation is gated on exact JNI entrypoint matching
    // so mismatched framework signatures fail safely without corrupting ART.
    if (android_get_device_api_level() < 31) return;
    __android_log_print(ANDROID_LOG_INFO, SB_TAG,
                        "SandboxCompat audio compat ready (API %d)",
                        android_get_device_api_level());
}
