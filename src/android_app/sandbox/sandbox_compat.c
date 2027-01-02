// SPDX-License-Identifier: GPL-3.0-or-later
// Android 13-16 / PICO OS compatibility shims ported from sanbuff-cpp:
//   - vdesk_compat_jni.c      (narrow hidden-API exemptions + W^X lib chmod)
//   - vdesk_compat_appinfo.c  (PICO OS IExtApplicationInfo / AppSpatialConfig)
//   - vdesk_compat_settings.c (Settings NameValueCache + ActivityThread provider cache clear)

#include "sandbox_binder_internal.h"

#include <dirent.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>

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
        "Landroid/app/IRequestFinishCallback",
        "Landroid/app/IApplicationThread",
        "Landroid/app/servertransaction/",
        "Landroid/window/ActivityWindowInfo",
        "Landroid/view/WindowManagerGlobal",
        "Landroid/view/WindowManager$LayoutParams",
        "Landroid/view/IWindowSession",
        "Landroid/view/IWindowManager",
        "Landroid/hardware/display/DisplayManagerGlobal",
        "Landroid/hardware/display/IDisplayManager",
        "Landroid/hardware/display/VirtualDisplayConfig",
        "Lcom/spatial/app/SpatialContainerInfo",
        "Landroid/content/pm/PackageInfo",
        "Landroid/content/pm/ApplicationInfo",
        "Landroid/content/pm/PackageManager",
        "Landroid/content/pm/IPackageManager",
        "Landroid/app/ApplicationPackageManager",
        "Landroid/app/PropertyInvalidatedCache",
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
        "Landroid/media/ToneGenerator;->native_setup(",
        "Landroid/media/MediaRecorder;->native_setup(",
        "Landroid/media/audiofx/AudioEffect;->native_setup(",
        "Landroid/media/audiofx/Visualizer;->native_setup(",
        "Landroid/media/MediaDrm;->native_setup(",
        "Ljava/lang/reflect/Executable;->artMethod:J",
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

    jmethodID get_sysex = (*env)->GetMethodID(
        env, ai_cls, "getSysEx", "()Landroid/content/pm/ApplicationInfoSysEx;");
    if (get_sysex) {
        jobject host_sx = (*env)->CallObjectMethod(env, host_ai, get_sysex);
        clear_exc(env);
        jobject guest_sx = (*env)->CallObjectMethod(env, guest_ai, get_sysex);
        clear_exc(env);
        if (host_sx && guest_sx) {
            jclass sx_cls = (*env)->GetObjectClass(env, guest_sx);
            if (sx_cls) {
                jmethodID sx_copy = (*env)->GetMethodID(
                    env, sx_cls, "copyFrom",
                    "(Landroid/content/pm/ApplicationInfoSysEx;)V");
                if (sx_copy) {
                    (*env)->CallVoidMethod(env, guest_sx, sx_copy, host_sx);
                }
                clear_exc(env);
                (*env)->DeleteLocalRef(env, sx_cls);
            }
        }
        if (host_sx) (*env)->DeleteLocalRef(env, host_sx);
        if (guest_sx) (*env)->DeleteLocalRef(env, guest_sx);
    } else {
        clear_exc(env);
    }

    (*env)->DeleteLocalRef(env, ai_cls);
}

static void clear_holder_provider(JNIEnv *env, jobject holder) {
    if (!holder) return;
    jclass cls = (*env)->GetObjectClass(env, holder);
    if (!cls) { clear_exc(env); return; }
    jfieldID fid = (*env)->GetFieldID(env, cls, "mContentProvider",
                                      "Landroid/content/IContentProvider;");
    if (fid) {
        (*env)->SetObjectField(env, holder, fid, NULL);
    }
    clear_exc(env);
    (*env)->DeleteLocalRef(env, cls);
}

static void clear_any_map_field(JNIEnv *env, jclass cls, jobject obj, const char *field) {
    static const char *const k_sigs[2] = {
        "Landroid/util/ArrayMap;",
        "Ljava/util/HashMap;",
    };
    for (int i = 0; i < 2; ++i) {
        jfieldID fid = obj ? (*env)->GetFieldID(env, cls, field, k_sigs[i])
                           : (*env)->GetStaticFieldID(env, cls, field, k_sigs[i]);
        if (!fid) { clear_exc(env); continue; }
        jobject map = obj ? (*env)->GetObjectField(env, obj, fid)
                          : (*env)->GetStaticObjectField(env, cls, fid);
        clear_exc(env);
        if (map) {
            jclass map_cls = (*env)->GetObjectClass(env, map);
            jmethodID clear_m = map_cls ? (*env)->GetMethodID(env, map_cls, "clear", "()V") : NULL;
            if (clear_m) {
                (*env)->CallVoidMethod(env, map, clear_m);
            }
            clear_exc(env);
            if (map_cls) (*env)->DeleteLocalRef(env, map_cls);
            (*env)->DeleteLocalRef(env, map);
        }
        return;
    }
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
            clear_holder_provider(env, ph);
            (*env)->DeleteLocalRef(env, ph);
        }
        clear_any_map_field(env, nvc_cls, nvc, "mValues");
        clear_any_map_field(env, nvc_cls, nvc, "mGenerationTrackers");
        clear_any_map_field(env, nvc_cls, nvc, "mPrefixToValues");
        jfieldID dyn_gt = nvc_cls ? (*env)->GetFieldID(
            env, nvc_cls, "mDynamicGenerationTracker",
            "Landroid/provider/Settings$GenerationTracker;") : NULL;
        if (dyn_gt) {
            (*env)->SetObjectField(env, nvc, dyn_gt, NULL);
        }
        clear_exc(env);
        if (nvc_cls) (*env)->DeleteLocalRef(env, nvc_cls);
        (*env)->DeleteLocalRef(env, nvc);
    }
    jfieldID sph_f = (*env)->GetStaticFieldID(env, tbl, "sProviderHolder",
                                              "Landroid/provider/Settings$ContentProviderHolder;");
    if (sph_f) {
        jobject sph = (*env)->GetStaticObjectField(env, tbl, sph_f);
        clear_exc(env);
        if (sph) {
            clear_holder_provider(env, sph);
            (*env)->DeleteLocalRef(env, sph);
        }
    } else {
        clear_exc(env);
    }
    (*env)->DeleteLocalRef(env, tbl);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeClearSettingsCaches(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    clear_settings_table(env, "android/provider/Settings$System");
    clear_settings_table(env, "android/provider/Settings$Secure");
    clear_settings_table(env, "android/provider/Settings$Global");
    clear_settings_table(env, "android/provider/Settings$Config");

    jclass at_cls = (*env)->FindClass(env, "android/app/ActivityThread");
    if (at_cls) {
        jmethodID cur = (*env)->GetStaticMethodID(env, at_cls, "currentActivityThread",
                                                  "()Landroid/app/ActivityThread;");
        jobject at = cur ? (*env)->CallStaticObjectMethod(env, at_cls, cur) : NULL;
        clear_exc(env);
        if (at) {
            clear_any_map_field(env, at_cls, at, "mProviderMap");
            clear_any_map_field(env, at_cls, at, "mProviderRefCountMap");
            (*env)->DeleteLocalRef(env, at);
        }
        (*env)->DeleteLocalRef(env, at_cls);
    }

    // Flush ApplicationPackageManager's PropertyInvalidatedCache so
    // hasSystemFeature queries hit our native IPackageManager pre-hook.
    jclass apm_cls = (*env)->FindClass(env, "android/app/ApplicationPackageManager");
    clear_exc(env);
    if (apm_cls) {
        jfieldID cache_fid = (*env)->GetStaticFieldID(
            env, apm_cls, "mHasSystemFeatureCache",
            "Landroid/app/PropertyInvalidatedCache;");
        clear_exc(env);
        if (cache_fid) {
            jobject cache = (*env)->GetStaticObjectField(env, apm_cls, cache_fid);
            clear_exc(env);
            if (cache) {
                jclass ccls = (*env)->GetObjectClass(env, cache);
                jmethodID inv = ccls
                    ? (*env)->GetMethodID(env, ccls, "invalidateCache", "()V")
                    : NULL;
                clear_exc(env);
                if (inv) {
                    (*env)->CallVoidMethod(env, cache, inv);
                    clear_exc(env);
                }
                if (ccls) (*env)->DeleteLocalRef(env, ccls);
                (*env)->DeleteLocalRef(env, cache);
            }
        }
        (*env)->DeleteLocalRef(env, apm_cls);
    }
}

// Align kernel thread comm and drop host Application from mAllApplications
// (sanbuff-cpp vdesk_compat_settings.c).
JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeFinalizeGuestProcess(
        JNIEnv *env, jclass clazz, jstring guest_pkg) {
    (void)clazz;
    if (guest_pkg) {
        const char *utf = (*env)->GetStringUTFChars(env, guest_pkg, NULL);
        if (utf) {
            const char *comm = utf;
            size_t len = strlen(utf);
            if (len > 15U) comm += (len - 15U);
            (void)prctl(PR_SET_NAME, comm, 0, 0, 0);
            (*env)->ReleaseStringUTFChars(env, guest_pkg, utf);
        }
    }
    jclass at_cls = (*env)->FindClass(env, "android/app/ActivityThread");
    if (!at_cls) { clear_exc(env); return; }
    jmethodID cur = (*env)->GetStaticMethodID(env, at_cls, "currentActivityThread",
                                              "()Landroid/app/ActivityThread;");
    jobject at = cur ? (*env)->CallStaticObjectMethod(env, at_cls, cur) : NULL;
    clear_exc(env);
    if (at) {
        jfieldID all_apps_f = (*env)->GetFieldID(env, at_cls, "mAllApplications",
                                                 "Ljava/util/ArrayList;");
        jobject apps = all_apps_f ? (*env)->GetObjectField(env, at, all_apps_f) : NULL;
        clear_exc(env);
        if (apps) {
            jclass lcls = (*env)->GetObjectClass(env, apps);
            jclass ccls = (*env)->FindClass(env, "android/content/Context");
            jmethodID sz = lcls ? (*env)->GetMethodID(env, lcls, "size", "()I") : NULL;
            jmethodID get = lcls ? (*env)->GetMethodID(env, lcls, "get", "(I)Ljava/lang/Object;") : NULL;
            jmethodID rem = lcls ? (*env)->GetMethodID(env, lcls, "remove", "(I)Ljava/lang/Object;") : NULL;
            jmethodID gpkg = ccls ? (*env)->GetMethodID(env, ccls, "getPackageName", "()Ljava/lang/String;") : NULL;
            clear_exc(env);
            if (sz && get && rem && gpkg) {
                const char *host = sb_host_pkg();
                jint n = (*env)->CallIntMethod(env, apps, sz);
                clear_exc(env);
                for (jint i = n - 1; i >= 0; --i) {
                    jobject a = (*env)->CallObjectMethod(env, apps, get, i);
                    clear_exc(env);
                    if (!a) continue;
                    jstring p = (jstring)(*env)->CallObjectMethod(env, a, gpkg);
                    clear_exc(env);
                    int is_host = 0;
                    if (p) {
                        const char *u = (*env)->GetStringUTFChars(env, p, NULL);
                        if (u) {
                            is_host = (strcmp(u, host) == 0);
                            (*env)->ReleaseStringUTFChars(env, p, u);
                        }
                        (*env)->DeleteLocalRef(env, p);
                    }
                    if (is_host) {
                        jobject removed = (*env)->CallObjectMethod(env, apps, rem, i);
                        clear_exc(env);
                        if (removed) (*env)->DeleteLocalRef(env, removed);
                    }
                    (*env)->DeleteLocalRef(env, a);
                }
            }
            if (ccls) (*env)->DeleteLocalRef(env, ccls);
            if (lcls) (*env)->DeleteLocalRef(env, lcls);
            (*env)->DeleteLocalRef(env, apps);
        }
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
