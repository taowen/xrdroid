// SPDX-License-Identifier: GPL-3.0-or-later
// Android 12-16 AudioFlinger / MediaServer validate AttributionSourceState
// (uid, pid, packageName) directly over native libbinder in libaudioclient.so,
// bypassing Java ServiceManager proxies. Rewrite the transient parcel and
// opPackageName passed to AudioTrack / AudioRecord / MediaPlayer / SoundPool
// native_setup via standard JNI RegisterNatives (zero PLT/GOT/inline hooks,
// zero mprotect) so native media daemons see the host uid-matching package.

#include "sandbox_binder_internal.h"

#include <android/api-level.h>
#include <android/log.h>
#include <unistd.h>

extern JNIEXPORT void JNICALL
Java_com_xrdroid_sandbox_SandboxCompat_nativeClearSettingsCaches(JNIEnv *env, jclass clazz);

static void clear_exc(JNIEnv *env) {
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

typedef jint (*sb_audiotrack_setup_fn)(
    JNIEnv *, jobject, jobject, jobject, jintArray, jint, jint, jint, jint,
    jint, jintArray, jobject, jlong, jboolean, jint, jobject, jstring);
typedef jint (*sb_audiorecord_setup_fn)(
    JNIEnv *, jobject, jobject, jobject, jintArray, jint, jint, jint, jint,
    jintArray, jobject, jlong, jint, jint);
typedef void (*sb_mediaplayer_setup_fn)(
    JNIEnv *, jobject, jobject, jobject, jint);
typedef jint (*sb_soundpool_setup_fn)(
    JNIEnv *, jobject, jint, jobject, jstring);
typedef void (*sb_tonegenerator_setup_fn)(
    JNIEnv *, jobject, jint, jint, jstring);
typedef void (*sb_mediarecorder_setup_fn)(
    JNIEnv *, jobject, jobject, jstring, jobject);
typedef jint (*sb_audioeffect_setup_fn)(
    JNIEnv *, jobject, jobject, jstring, jstring, jint, jint, jint, jstring,
    jintArray, jobjectArray, jobject, jboolean);
typedef jint (*sb_visualizer_setup_fn)(
    JNIEnv *, jobject, jobject, jint, jintArray, jobject);
typedef void (*sb_mediadrm_setup_fn)(
    JNIEnv *, jobject, jobject, jbyteArray, jstring);

static sb_audiotrack_setup_fn s_orig_audiotrack_setup = NULL;
static sb_audiorecord_setup_fn s_orig_audiorecord_setup = NULL;
static sb_mediaplayer_setup_fn s_orig_mediaplayer_setup = NULL;
static sb_soundpool_setup_fn s_orig_soundpool_setup = NULL;
static sb_tonegenerator_setup_fn s_orig_tonegenerator_setup = NULL;
static sb_mediarecorder_setup_fn s_orig_mediarecorder_setup = NULL;
static sb_audioeffect_setup_fn s_orig_audioeffect_setup = NULL;
static sb_visualizer_setup_fn s_orig_visualizer_setup = NULL;
static sb_mediadrm_setup_fn s_orig_mediadrm_setup = NULL;
static int s_audio_hooks_installed = 0;
static jfieldID s_art_method_fid = NULL;

static jobject obtain_host_attr_parcel(JNIEnv *env) {
    jclass parcel_cls = (*env)->FindClass(env, "android/os/Parcel");
    jclass bldr_cls = (*env)->FindClass(env, "android/content/AttributionSource$Builder");
    jclass attr_cls = (*env)->FindClass(env, "android/content/AttributionSource");
    clear_exc(env);
    if (!parcel_cls || !bldr_cls || !attr_cls) {
        if (parcel_cls) (*env)->DeleteLocalRef(env, parcel_cls);
        if (bldr_cls) (*env)->DeleteLocalRef(env, bldr_cls);
        if (attr_cls) (*env)->DeleteLocalRef(env, attr_cls);
        return NULL;
    }
    jmethodID obtain_mid = (*env)->GetStaticMethodID(env, parcel_cls, "obtain", "()Landroid/os/Parcel;");
    jmethodID setpos_mid = (*env)->GetMethodID(env, parcel_cls, "setDataPosition", "(I)V");
    jmethodID recycle_mid = (*env)->GetMethodID(env, parcel_cls, "recycle", "()V");
    jmethodID bldr_init = (*env)->GetMethodID(env, bldr_cls, "<init>", "(I)V");
    jmethodID set_pid = (*env)->GetMethodID(
        env, bldr_cls, "setPid", "(I)Landroid/content/AttributionSource$Builder;");
    jmethodID set_pkg = (*env)->GetMethodID(
        env, bldr_cls, "setPackageName", "(Ljava/lang/String;)Landroid/content/AttributionSource$Builder;");
    jmethodID build_mid = (*env)->GetMethodID(
        env, bldr_cls, "build", "()Landroid/content/AttributionSource;");
    jmethodID write_mid = (*env)->GetMethodID(
        env, attr_cls, "writeToParcel", "(Landroid/os/Parcel;I)V");
    clear_exc(env);

    jobject parcel = NULL;
    if (obtain_mid && setpos_mid && recycle_mid && bldr_init &&
        set_pkg && build_mid && write_mid) {
        jobject bldr = (*env)->NewObject(env, bldr_cls, bldr_init, (jint)getuid());
        clear_exc(env);
        if (bldr) {
            if (set_pid) {
                jobject b2 = (*env)->CallObjectMethod(env, bldr, set_pid, (jint)getpid());
                clear_exc(env);
                if (b2) (*env)->DeleteLocalRef(env, b2);
            }
            jstring hpkg = (*env)->NewStringUTF(env, sb_host_pkg());
            if (hpkg) {
                jobject b3 = (*env)->CallObjectMethod(env, bldr, set_pkg, hpkg);
                clear_exc(env);
                if (b3) (*env)->DeleteLocalRef(env, b3);
                (*env)->DeleteLocalRef(env, hpkg);
            }
            jobject attr = (*env)->CallObjectMethod(env, bldr, build_mid);
            clear_exc(env);
            if (attr) {
                parcel = (*env)->CallStaticObjectMethod(env, parcel_cls, obtain_mid);
                clear_exc(env);
                if (parcel) {
                    (*env)->CallVoidMethod(env, attr, write_mid, parcel, 0);
                    if ((*env)->ExceptionCheck(env)) {
                        clear_exc(env);
                        (*env)->CallVoidMethod(env, parcel, recycle_mid);
                        clear_exc(env);
                        (*env)->DeleteLocalRef(env, parcel);
                        parcel = NULL;
                    } else {
                        (*env)->CallVoidMethod(env, parcel, setpos_mid, 0);
                        clear_exc(env);
                    }
                }
                (*env)->DeleteLocalRef(env, attr);
            }
            (*env)->DeleteLocalRef(env, bldr);
        }
    }
    (*env)->DeleteLocalRef(env, parcel_cls);
    (*env)->DeleteLocalRef(env, bldr_cls);
    (*env)->DeleteLocalRef(env, attr_cls);
    return parcel;
}

static void recycle_parcel(JNIEnv *env, jobject parcel) {
    if (!parcel) return;
    jclass parcel_cls = (*env)->FindClass(env, "android/os/Parcel");
    clear_exc(env);
    if (parcel_cls) {
        jmethodID recycle_mid = (*env)->GetMethodID(env, parcel_cls, "recycle", "()V");
        clear_exc(env);
        if (recycle_mid) {
            (*env)->CallVoidMethod(env, parcel, recycle_mid);
            clear_exc(env);
        }
        (*env)->DeleteLocalRef(env, parcel_cls);
    }
    (*env)->DeleteLocalRef(env, parcel);
}

static jint JNICALL hook_audiotrack_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jobject attributes,
    jintArray sample_rate, jint channel_mask, jint channel_index_mask,
    jint audio_format, jint buff_size, jint mode, jintArray session_id,
    jobject attrib_parcel, jlong native_track_in_java, jboolean offload,
    jint encapsulation_mode, jobject tuner_config, jstring op_pkg_name) {
    if (!s_orig_audiotrack_setup) return -1;
    jobject host_parcel = attrib_parcel ? obtain_host_attr_parcel(env) : NULL;
    jstring host_pkg = (*env)->NewStringUTF(env, sb_host_pkg());
    clear_exc(env);
    jint rc = s_orig_audiotrack_setup(
        env, thiz, weak_this, attributes, sample_rate, channel_mask,
        channel_index_mask, audio_format, buff_size, mode, session_id,
        host_parcel ? host_parcel : attrib_parcel, native_track_in_java,
        offload, encapsulation_mode, tuner_config,
        host_pkg ? host_pkg : op_pkg_name);
    if (host_pkg) (*env)->DeleteLocalRef(env, host_pkg);
    if (host_parcel) recycle_parcel(env, host_parcel);
    return rc;
}

static jint JNICALL hook_audiorecord_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jobject attributes,
    jintArray sample_rate, jint channel_mask, jint channel_index_mask,
    jint audio_format, jint buff_size, jintArray session_id,
    jobject attrib_parcel, jlong native_record_in_java,
    jint max_shared_history_ms, jint hal_input_flags) {
    if (!s_orig_audiorecord_setup) return -1;
    jobject host_parcel = attrib_parcel ? obtain_host_attr_parcel(env) : NULL;
    jint rc = s_orig_audiorecord_setup(
        env, thiz, weak_this, attributes, sample_rate, channel_mask,
        channel_index_mask, audio_format, buff_size, session_id,
        host_parcel ? host_parcel : attrib_parcel, native_record_in_java,
        max_shared_history_ms, hal_input_flags);
    if (host_parcel) recycle_parcel(env, host_parcel);
    return rc;
}

static void JNICALL hook_mediaplayer_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jobject attrib_parcel,
    jint player_type) {
    if (!s_orig_mediaplayer_setup) return;
    jobject host_parcel = attrib_parcel ? obtain_host_attr_parcel(env) : NULL;
    s_orig_mediaplayer_setup(
        env, thiz, weak_this,
        host_parcel ? host_parcel : attrib_parcel, player_type);
    if (host_parcel) recycle_parcel(env, host_parcel);
}

static jint JNICALL hook_soundpool_setup(
    JNIEnv *env, jobject thiz, jint max_streams, jobject attributes,
    jstring op_pkg_name) {
    if (!s_orig_soundpool_setup) return -1;
    jstring host_pkg = (*env)->NewStringUTF(env, sb_host_pkg());
    clear_exc(env);
    jint rc = s_orig_soundpool_setup(
        env, thiz, max_streams, attributes,
        host_pkg ? host_pkg : op_pkg_name);
    if (host_pkg) (*env)->DeleteLocalRef(env, host_pkg);
    return rc;
}

static void JNICALL hook_tonegenerator_setup(
    JNIEnv *env, jobject thiz, jint stream_type, jint volume,
    jstring op_pkg_name) {
    if (!s_orig_tonegenerator_setup) return;
    jstring host_pkg = (*env)->NewStringUTF(env, sb_host_pkg());
    clear_exc(env);
    s_orig_tonegenerator_setup(
        env, thiz, stream_type, volume,
        host_pkg ? host_pkg : op_pkg_name);
    if (host_pkg) (*env)->DeleteLocalRef(env, host_pkg);
}

static void JNICALL hook_mediarecorder_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jstring client_name,
    jobject attrib_parcel) {
    if (!s_orig_mediarecorder_setup) return;
    jstring host_pkg = (*env)->NewStringUTF(env, sb_host_pkg());
    clear_exc(env);
    jobject host_parcel = attrib_parcel ? obtain_host_attr_parcel(env) : NULL;
    s_orig_mediarecorder_setup(
        env, thiz, weak_this,
        host_pkg ? host_pkg : client_name,
        host_parcel ? host_parcel : attrib_parcel);
    if (host_pkg) (*env)->DeleteLocalRef(env, host_pkg);
    if (host_parcel) recycle_parcel(env, host_parcel);
}

static jint JNICALL hook_audioeffect_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jstring type, jstring uuid,
    jint priority, jint audio_session, jint device_type, jstring device_address,
    jintArray id, jobjectArray descriptor, jobject attrib_parcel,
    jboolean probe_only) {
    if (!s_orig_audioeffect_setup) return -1;
    // NOTE: device_address must NOT be rewritten; only attrib_parcel.
    jobject host_parcel = attrib_parcel ? obtain_host_attr_parcel(env) : NULL;
    jint rc = s_orig_audioeffect_setup(
        env, thiz, weak_this, type, uuid, priority, audio_session,
        device_type, device_address, id, descriptor,
        host_parcel ? host_parcel : attrib_parcel, probe_only);
    if (host_parcel) recycle_parcel(env, host_parcel);
    return rc;
}

static jint JNICALL hook_visualizer_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jint audio_session,
    jintArray id, jobject attrib_parcel) {
    if (!s_orig_visualizer_setup) return -1;
    jobject host_parcel = attrib_parcel ? obtain_host_attr_parcel(env) : NULL;
    jint rc = s_orig_visualizer_setup(
        env, thiz, weak_this, audio_session, id,
        host_parcel ? host_parcel : attrib_parcel);
    if (host_parcel) recycle_parcel(env, host_parcel);
    return rc;
}

static void JNICALL hook_mediadrm_setup(
    JNIEnv *env, jobject thiz, jobject weak_this, jbyteArray uuid,
    jstring app_pkg_name) {
    if (!s_orig_mediadrm_setup) return;
    jstring host_pkg = (*env)->NewStringUTF(env, sb_host_pkg());
    clear_exc(env);
    s_orig_mediadrm_setup(
        env, thiz, weak_this, uuid,
        host_pkg ? host_pkg : app_pkg_name);
    if (host_pkg) (*env)->DeleteLocalRef(env, host_pkg);
}

static uintptr_t resolve_art_method(
    JNIEnv *env, jclass cls, jmethodID mid, jboolean is_static) {
    if (!env || !cls || !mid) return 0;
    uintptr_t raw = (uintptr_t)mid;
    if (raw >= 0x100000000UL && (raw & 3UL) == 0) return raw;
    jobject reflected = (*env)->ToReflectedMethod(env, cls, mid, is_static);
    if (!reflected) {
        clear_exc(env);
        return 0;
    }
    if (!s_art_method_fid) {
        jclass rcls = (*env)->GetObjectClass(env, reflected);
        if (rcls) {
            s_art_method_fid = (*env)->GetFieldID(env, rcls, "artMethod", "J");
            clear_exc(env);
            (*env)->DeleteLocalRef(env, rcls);
        }
        if (!s_art_method_fid) {
            jclass ecls = (*env)->FindClass(env, "java/lang/reflect/Executable");
            clear_exc(env);
            if (ecls) {
                s_art_method_fid = (*env)->GetFieldID(env, ecls, "artMethod", "J");
                clear_exc(env);
                (*env)->DeleteLocalRef(env, ecls);
            }
        }
    }
    uintptr_t art_method = 0;
    if (s_art_method_fid) {
        jlong val = (*env)->GetLongField(env, reflected, s_art_method_fid);
        if (!(*env)->ExceptionCheck(env)) art_method = (uintptr_t)val;
        clear_exc(env);
    }
    (*env)->DeleteLocalRef(env, reflected);
    return art_method;
}

static int bind_one_jni_hook(
    JNIEnv *env, const char *cls_name, const char *method_name,
    const char *sig, void *hook_fn, void **out_orig_fn, int jni_off) {
    if (*out_orig_fn) return 1;
    jclass cls = (*env)->FindClass(env, cls_name);
    clear_exc(env);
    if (!cls) return 0;
    int ok = 0;
    jmethodID mid = (*env)->GetMethodID(env, cls, method_name, sig);
    clear_exc(env);
    if (mid) {
        uintptr_t art_ptr = resolve_art_method(env, cls, mid, JNI_FALSE);
        void *orig = art_ptr ? *(void **)(art_ptr + (uintptr_t)jni_off) : NULL;
        if (orig && orig != hook_fn) {
            *out_orig_fn = orig;
            JNINativeMethod nm = { (char *)method_name, (char *)sig, hook_fn };
            if ((*env)->RegisterNatives(env, cls, &nm, 1) == 0) {
                ok = 1;
            } else {
                clear_exc(env);
                *out_orig_fn = NULL;
            }
        }
    }
    (*env)->DeleteLocalRef(env, cls);
    return ok;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxCompat_nativeInstallAudioHooks(
        JNIEnv *env, jclass clazz) {
    if (s_audio_hooks_installed || android_get_device_api_level() < 31) return;
    s_audio_hooks_installed = 1;

    jmethodID probe_mid = (*env)->GetStaticMethodID(
        env, clazz, "nativeClearSettingsCaches", "()V");
    clear_exc(env);
    int jni_off = -1;
    if (probe_mid) {
        uintptr_t probe_art = resolve_art_method(env, clazz, probe_mid, JNI_TRUE);
        if (probe_art) {
            void *sentinel = (void *)Java_com_xrdroid_sandbox_SandboxCompat_nativeClearSettingsCaches;
            for (int off = 0x10; off <= 0x38; off += 8) {
                if (*(void **)(probe_art + (uintptr_t)off) == sentinel) {
                    jni_off = off;
                    break;
                }
            }
        }
    }
    int count = 0;
    if (jni_off > 0) {
        count += bind_one_jni_hook(
            env, "android/media/AudioTrack", "native_setup",
            "(Ljava/lang/Object;Ljava/lang/Object;[IIIIII[ILandroid/os/Parcel;JZILjava/lang/Object;Ljava/lang/String;)I",
            (void *)hook_audiotrack_setup, (void **)&s_orig_audiotrack_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/AudioRecord", "native_setup",
            "(Ljava/lang/Object;Ljava/lang/Object;[IIIII[ILandroid/os/Parcel;JII)I",
            (void *)hook_audiorecord_setup, (void **)&s_orig_audiorecord_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/MediaPlayer", "native_setup",
            "(Ljava/lang/Object;Landroid/os/Parcel;I)V",
            (void *)hook_mediaplayer_setup, (void **)&s_orig_mediaplayer_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/SoundPool", "native_setup",
            "(ILjava/lang/Object;Ljava/lang/String;)I",
            (void *)hook_soundpool_setup, (void **)&s_orig_soundpool_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/ToneGenerator", "native_setup",
            "(IILjava/lang/String;)V",
            (void *)hook_tonegenerator_setup, (void **)&s_orig_tonegenerator_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/MediaRecorder", "native_setup",
            "(Ljava/lang/Object;Ljava/lang/String;Landroid/os/Parcel;)V",
            (void *)hook_mediarecorder_setup, (void **)&s_orig_mediarecorder_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/audiofx/AudioEffect", "native_setup",
            "(Ljava/lang/Object;Ljava/lang/String;Ljava/lang/String;IIILjava/lang/String;[I[Ljava/lang/Object;Landroid/os/Parcel;Z)I",
            (void *)hook_audioeffect_setup, (void **)&s_orig_audioeffect_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/audiofx/Visualizer", "native_setup",
            "(Ljava/lang/Object;I[ILandroid/os/Parcel;)I",
            (void *)hook_visualizer_setup, (void **)&s_orig_visualizer_setup, jni_off);
        count += bind_one_jni_hook(
            env, "android/media/MediaDrm", "native_setup",
            "(Ljava/lang/Object;[BLjava/lang/String;)V",
            (void *)hook_mediadrm_setup, (void **)&s_orig_mediadrm_setup, jni_off);
    }
    __android_log_print(ANDROID_LOG_INFO, SB_TAG,
                        "SandboxCompat audio hooks installed: count=%d (API %d, jni_off=0x%x)",
                        count, android_get_device_api_level(), jni_off);
}
