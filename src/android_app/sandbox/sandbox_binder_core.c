// SPDX-License-Identifier: GPL-3.0-or-later
// Unified native libbinder_ndk AIBinder proxy engine, registry, and
// Android 10-16 (including API 36 'SYST' UTF-8 token) AParcel bridge.
// Ported from sanbuff-cpp vdesk_binder_node.c, vdesk_rebind.c, vdesk_servicemanager.c.

#include "sandbox_binder_internal.h"

#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PARCEL_BRIDGE_MAGIC ((int32_t)0x58524432)

typedef struct {
    char iface[128];
    int32_t code;
    SbPreHookFn fn;
} SbPreHookEntry;

typedef struct {
    char iface[128];
    int32_t code;
    SbPostHookFn fn;
} SbPostHookEntry;

typedef struct {
    char iface[128];
    int32_t code;
    char sig[512];
} SbTxSigEntry;

SB_HIDDEN pthread_mutex_t g_sb_lock = PTHREAD_MUTEX_INITIALIZER;
SB_HIDDEN SbJniCache g_sb_jni;

static JavaVM *g_vm;
static int g_bridge_verified;
static char g_guest_pkg[256];
static char g_host_pkg[256] = "com.xrdroid.venture";
static jobject g_host_token;
static SbBinderNode g_nodes[SB_MAX_NODES];
static SbPreHookEntry g_pre_hooks[SB_MAX_HOOKS];
static size_t g_pre_hook_count;
static SbPostHookEntry g_post_hooks[SB_MAX_HOOKS];
static size_t g_post_hook_count;
static SbTxSigEntry g_tx_sigs[SB_MAX_SIGS];
static size_t g_tx_sig_count;
static int g_hooks_installed;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_vm = vm;
    return JNI_VERSION_1_6;
}

SB_HIDDEN void sb_log_clear_exc(JNIEnv *env, const char *where) {
    if (!(*env)->ExceptionCheck(env)) return;
    jthrowable exc = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    if (exc) {
        jclass obj_cls = (*env)->FindClass(env, "java/lang/Object");
        jmethodID to_str = obj_cls ? (*env)->GetMethodID(env, obj_cls, "toString",
                                                         "()Ljava/lang/String;") : NULL;
        jstring msg = to_str ? (jstring)(*env)->CallObjectMethod(env, exc, to_str) : NULL;
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        const char *utf = msg ? (*env)->GetStringUTFChars(env, msg, NULL) : NULL;
        __android_log_print(ANDROID_LOG_WARN, SB_TAG, "AIBinder JNI exc in %s: %s",
                            where, utf ? utf : "<unknown>");
        if (utf) (*env)->ReleaseStringUTFChars(env, msg, utf);
        if (msg) (*env)->DeleteLocalRef(env, msg);
        if (obj_cls) (*env)->DeleteLocalRef(env, obj_cls);
        (*env)->DeleteLocalRef(env, exc);
    }
}

SB_HIDDEN JNIEnv *sb_acquire_env(int *did_attach) {
    *did_attach = 0;
    if (!g_vm) return NULL;
    JNIEnv *env = NULL;
    jint st = (*g_vm)->GetEnv(g_vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_OK) return env;
    if (st == JNI_EDETACHED && (*g_vm)->AttachCurrentThread(g_vm, &env, NULL) == JNI_OK) {
        *did_attach = 1;
        return env;
    }
    return NULL;
}

SB_HIDDEN void sb_release_env(int did_attach) {
    if (did_attach && g_vm) (*g_vm)->DetachCurrentThread(g_vm);
}

SB_HIDDEN const char *sb_guest_pkg(void) { return g_guest_pkg; }
SB_HIDDEN const char *sb_host_pkg(void) { return g_host_pkg; }

SB_HIDDEN void sb_set_packages(const char *guest_pkg, const char *host_pkg) {
    pthread_mutex_lock(&g_sb_lock);
    if (guest_pkg) {
        strncpy(g_guest_pkg, guest_pkg, sizeof(g_guest_pkg) - 1);
        g_guest_pkg[sizeof(g_guest_pkg) - 1] = '\0';
    }
    if (host_pkg && host_pkg[0]) {
        strncpy(g_host_pkg, host_pkg, sizeof(g_host_pkg) - 1);
        g_host_pkg[sizeof(g_host_pkg) - 1] = '\0';
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN void sb_set_host_token(JNIEnv *env, jobject token) {
    pthread_mutex_lock(&g_sb_lock);
    if (g_host_token) {
        (*env)->DeleteGlobalRef(env, g_host_token);
        g_host_token = NULL;
    }
    if (token) g_host_token = (*env)->NewGlobalRef(env, token);
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN jobject sb_get_host_token(void) {
    return g_host_token;
}

SB_HIDDEN int sb_is_virtual_token(JNIEnv *env, jobject token) {
    if (!token || !g_sb_jni.ready || !g_sb_jni.lc_is_virtual_token) return 0;
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                 g_sb_jni.lc_is_virtual_token, token);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "lc_is_virtual_token");
        return 0;
    }
    return r ? 1 : 0;
}

static jobject load_creator(JNIEnv *env, const char *cls_name) {
    jclass local = (*env)->FindClass(env, cls_name);
    if (!local) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    jfieldID fid = (*env)->GetStaticFieldID(env, local, "CREATOR",
                                            "Landroid/os/Parcelable$Creator;");
    jobject global = NULL;
    if (fid) {
        jobject creator = (*env)->GetStaticObjectField(env, local, fid);
        if (creator) {
            global = (*env)->NewGlobalRef(env, creator);
            (*env)->DeleteLocalRef(env, creator);
        }
    }
    (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, local);
    return global;
}

static jclass load_global_class(JNIEnv *env, const char *name) {
    jclass local = (*env)->FindClass(env, name);
    if (!local) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    jclass g = (jclass)(*env)->NewGlobalRef(env, local);
    (*env)->DeleteLocalRef(env, local);
    return g;
}

static jmethodID find_static_method(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!cls) return NULL;
    jmethodID m = (*env)->GetStaticMethodID(env, cls, name, sig);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return m;
}

static jmethodID find_method(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!cls) return NULL;
    jmethodID m = (*env)->GetMethodID(env, cls, name, sig);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return m;
}

static jfieldID find_field(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!cls) return NULL;
    jfieldID f = (*env)->GetFieldID(env, cls, name, sig);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return f;
}

SB_HIDDEN int sb_init_jni(JNIEnv *env) {
    pthread_mutex_lock(&g_sb_lock);
    if (g_sb_jni.ready || g_sb_jni.failed) {
        int ok = g_sb_jni.ready;
        pthread_mutex_unlock(&g_sb_lock);
        return ok;
    }

    g_sb_jni.parcel_cls = load_global_class(env, "android/os/Parcel");
    g_sb_jni.pkg_store_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxPackageStore");
    g_sb_jni.lifecycle_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxLifecycle");
    g_sb_jni.binder_bridge_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxBinderBridge");
    g_sb_jni.intent_cls = load_global_class(env, "android/content/Intent");
    g_sb_jni.bundle_cls = load_global_class(env, "android/os/Bundle");
    g_sb_jni.uri_cls = load_global_class(env, "android/net/Uri");
    g_sb_jni.lp_cls = load_global_class(env, "android/view/WindowManager$LayoutParams");
    g_sb_jni.attr_src_cls = load_global_class(env, "android/content/AttributionSource");
    g_sb_jni.attr_state_cls = load_global_class(env, "android/content/AttributionSourceState");
    g_sb_jni.comp_name_cls = load_global_class(env, "android/content/ComponentName");
    g_sb_jni.ver_pkg_cls = load_global_class(env, "android/content/pm/VersionedPackage");
    g_sb_jni.pkg_info_cls = load_global_class(env, "android/content/pm/PackageInfo");
    g_sb_jni.app_info_cls = load_global_class(env, "android/content/pm/ApplicationInfo");

    if (!g_sb_jni.parcel_cls || !g_sb_jni.pkg_store_cls || !g_sb_jni.lifecycle_cls ||
        !g_sb_jni.binder_bridge_cls) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG, "sb_init_jni core classes missing");
        g_sb_jni.failed = 1;
        pthread_mutex_unlock(&g_sb_lock);
        return 0;
    }

    jclass p = g_sb_jni.parcel_cls;
    g_sb_jni.parcel_obtain = find_static_method(env, p, "obtain", "()Landroid/os/Parcel;");
    g_sb_jni.parcel_recycle = find_method(env, p, "recycle", "()V");
    g_sb_jni.parcel_data_pos = find_method(env, p, "dataPosition", "()I");
    g_sb_jni.parcel_set_data_pos = find_method(env, p, "setDataPosition", "(I)V");
    g_sb_jni.parcel_data_size = find_method(env, p, "dataSize", "()I");
    g_sb_jni.parcel_append_from = find_method(env, p, "appendFrom", "(Landroid/os/Parcel;II)V");
    g_sb_jni.parcel_read_int = find_method(env, p, "readInt", "()I");
    g_sb_jni.parcel_write_int = find_method(env, p, "writeInt", "(I)V");
    g_sb_jni.parcel_read_long = find_method(env, p, "readLong", "()J");
    g_sb_jni.parcel_write_long = find_method(env, p, "writeLong", "(J)V");
    g_sb_jni.parcel_read_float = find_method(env, p, "readFloat", "()F");
    g_sb_jni.parcel_write_float = find_method(env, p, "writeFloat", "(F)V");
    g_sb_jni.parcel_read_double = find_method(env, p, "readDouble", "()D");
    g_sb_jni.parcel_write_double = find_method(env, p, "writeDouble", "(D)V");
    g_sb_jni.parcel_read_bool = find_method(env, p, "readBoolean", "()Z");
    g_sb_jni.parcel_write_bool = find_method(env, p, "writeBoolean", "(Z)V");
    g_sb_jni.parcel_read_byte = find_method(env, p, "readByte", "()B");
    g_sb_jni.parcel_write_byte = find_method(env, p, "writeByte", "(B)V");
    g_sb_jni.parcel_read_string = find_method(env, p, "readString", "()Ljava/lang/String;");
    g_sb_jni.parcel_write_string = find_method(env, p, "writeString", "(Ljava/lang/String;)V");
    g_sb_jni.parcel_read_strong_binder = find_method(env, p, "readStrongBinder", "()Landroid/os/IBinder;");
    g_sb_jni.parcel_write_strong_binder = find_method(env, p, "writeStrongBinder", "(Landroid/os/IBinder;)V");
    g_sb_jni.parcel_read_typed_object = find_method(env, p, "readTypedObject",
                                                    "(Landroid/os/Parcelable$Creator;)Ljava/lang/Object;");
    g_sb_jni.parcel_write_typed_object = find_method(env, p, "writeTypedObject",
                                                     "(Landroid/os/Parcelable;I)V");
    g_sb_jni.parcel_read_bundle = find_method(env, p, "readBundle", "()Landroid/os/Bundle;");
    g_sb_jni.parcel_write_bundle = find_method(env, p, "writeBundle", "(Landroid/os/Bundle;)V");
    g_sb_jni.parcel_write_no_exception = find_method(env, p, "writeNoException", "()V");
    g_sb_jni.parcel_native_ptr = find_field(env, p, "mNativePtr", "J");

    g_sb_jni.intent_creator = load_creator(env, "android/content/Intent");
    g_sb_jni.pkg_info_creator = load_creator(env, "android/content/pm/PackageInfo");
    g_sb_jni.app_info_creator = load_creator(env, "android/content/pm/ApplicationInfo");
    g_sb_jni.act_info_creator = load_creator(env, "android/content/pm/ActivityInfo");
    g_sb_jni.prov_info_creator = load_creator(env, "android/content/pm/ProviderInfo");
    g_sb_jni.svc_info_creator = load_creator(env, "android/content/pm/ServiceInfo");
    g_sb_jni.lp_creator = load_creator(env, "android/view/WindowManager$LayoutParams");
    g_sb_jni.cn_creator = load_creator(env, "android/content/ComponentName");
    g_sb_jni.vp_creator = load_creator(env, "android/content/pm/VersionedPackage");
    g_sb_jni.attr_src_creator = load_creator(env, "android/content/AttributionSource");
    g_sb_jni.attr_state_creator = load_creator(env, "android/content/AttributionSourceState");
    g_sb_jni.cp_holder_creator = load_creator(env, "android/app/ContentProviderHolder");
    g_sb_jni.parceled_list_creator = load_creator(env, "android/content/pm/ParceledListSlice");

    g_sb_jni.cn_get_pkg = find_method(env, g_sb_jni.comp_name_cls, "getPackageName", "()Ljava/lang/String;");
    g_sb_jni.cn_get_cls = find_method(env, g_sb_jni.comp_name_cls, "getClassName", "()Ljava/lang/String;");
    g_sb_jni.vp_get_name = find_method(env, g_sb_jni.ver_pkg_cls, "getPackageName", "()Ljava/lang/String;");
    g_sb_jni.attr_m_state = find_field(env, g_sb_jni.attr_src_cls,
                                       "mAttributionSourceState",
                                       "Landroid/content/AttributionSourceState;");
    g_sb_jni.attr_state_pkg = find_field(env, g_sb_jni.attr_state_cls, "packageName", "Ljava/lang/String;");
    g_sb_jni.attr_state_tag = find_field(env, g_sb_jni.attr_state_cls, "attributionTag", "Ljava/lang/String;");
    g_sb_jni.attr_state_uid = find_field(env, g_sb_jni.attr_state_cls, "uid", "I");
    g_sb_jni.lp_pkg_name = find_field(env, g_sb_jni.lp_cls, "packageName", "Ljava/lang/String;");
    g_sb_jni.lp_token = find_field(env, g_sb_jni.lp_cls, "token", "Landroid/os/IBinder;");
    g_sb_jni.lp_title = find_field(env, g_sb_jni.lp_cls, "mTitle", "Ljava/lang/CharSequence;");
    g_sb_jni.lp_a11y_title = find_field(env, g_sb_jni.lp_cls, "accessibilityTitle", "Ljava/lang/CharSequence;");
    jclass cph_cls = load_global_class(env, "android/app/ContentProviderHolder");
    if (cph_cls) {
        g_sb_jni.cp_holder_provider = find_field(env, cph_cls, "provider",
                                                 "Landroid/content/IContentProvider;");
        (*env)->DeleteGlobalRef(env, cph_cls);
    }
    g_sb_jni.intent_get_action = find_method(env, g_sb_jni.intent_cls, "getAction", "()Ljava/lang/String;");
    g_sb_jni.intent_get_component = find_method(env, g_sb_jni.intent_cls, "getComponent",
                                                "()Landroid/content/ComponentName;");
    g_sb_jni.intent_get_data_str = find_method(env, g_sb_jni.intent_cls, "getDataString", "()Ljava/lang/String;");
    g_sb_jni.intent_set_data = find_method(env, g_sb_jni.intent_cls, "setData",
                                           "(Landroid/net/Uri;)Landroid/content/Intent;");
    g_sb_jni.intent_get_flags = find_method(env, g_sb_jni.intent_cls, "getFlags", "()I");
    g_sb_jni.intent_get_str_array_extra = find_method(env, g_sb_jni.intent_cls, "getStringArrayExtra",
                                                      "(Ljava/lang/String;)[Ljava/lang/String;");
    g_sb_jni.uri_parse = find_static_method(env, g_sb_jni.uri_cls, "parse",
                                            "(Ljava/lang/String;)Landroid/net/Uri;");

    jclass ps = g_sb_jni.pkg_store_cls;
    g_sb_jni.ps_get_pkg_info = find_static_method(env, ps, "getPackageInfo",
                                                  "(J)Landroid/content/pm/PackageInfo;");
    g_sb_jni.ps_get_app_info = find_static_method(env, ps, "getApplicationInfo",
                                                  "(J)Landroid/content/pm/ApplicationInfo;");
    g_sb_jni.ps_find_act_info = find_static_method(env, ps, "findActivityInfo",
                                                   "(Ljava/lang/String;)Landroid/content/pm/ActivityInfo;");
    g_sb_jni.ps_find_prov_info = find_static_method(env, ps, "findProviderInfo",
                                                    "(Ljava/lang/String;)Landroid/content/pm/ProviderInfo;");
    g_sb_jni.ps_find_svc_info = find_static_method(env, ps, "findServiceInfo",
                                                   "(Ljava/lang/String;)Landroid/content/pm/ServiceInfo;");
    g_sb_jni.ps_find_rcv_info = find_static_method(env, ps, "findReceiverInfo",
                                                   "(Ljava/lang/String;)Landroid/content/pm/ActivityInfo;");
    g_sb_jni.ps_resolve_intent = find_static_method(env, ps, "resolveIntent",
                                                    "(Landroid/content/Intent;)Landroid/content/pm/ResolveInfo;");
    g_sb_jni.ps_query_intent_acts = find_static_method(env, ps, "queryIntentActivities",
                                                       "(Landroid/content/Intent;)Ljava/lang/Object;");
    g_sb_jni.ps_make_install_source = find_static_method(env, ps, "makeInstallSourceInfo",
                                                         "()Landroid/os/Parcelable;");

    jclass lc = g_sb_jni.lifecycle_cls;
    g_sb_jni.lc_is_virtual_token = find_static_method(env, lc, "isVirtualToken",
                                                      "(Landroid/os/IBinder;)Z");
    g_sb_jni.lc_get_host_token = find_static_method(env, lc, "getHostToken",
                                                    "()Landroid/os/IBinder;");
    g_sb_jni.lc_launch_activity = find_static_method(
        env, lc, "launchFromBinder",
        "(Landroid/content/Intent;Landroid/os/IBinder;Ljava/lang/String;I)I");
    g_sb_jni.lc_finish_activity = find_static_method(
        env, lc, "finishFromBinder", "(Landroid/os/IBinder;ILandroid/content/Intent;)Z");
    g_sb_jni.lc_activity_destroyed = find_static_method(
        env, lc, "onDestroyedFromBinder", "(Landroid/os/IBinder;)Z");
    g_sb_jni.lc_activity_stopped = find_static_method(
        env, lc, "onStoppedFromBinder", "(Landroid/os/IBinder;)Z");
    g_sb_jni.lc_request_permissions = find_static_method(
        env, lc, "requestPermissionsFromBinder",
        "([Ljava/lang/String;Landroid/os/IBinder;Ljava/lang/String;I)I");

    g_sb_jni.bb_wrap_provider = find_static_method(
        env, g_sb_jni.binder_bridge_cls, "wrapProviderBinder",
        "(Landroid/os/IBinder;Ljava/lang/String;)Landroid/os/IBinder;");

    if (!g_sb_jni.parcel_obtain || !g_sb_jni.parcel_native_ptr || !g_sb_jni.parcel_append_from) {
        g_sb_jni.failed = 1;
        pthread_mutex_unlock(&g_sb_lock);
        return 0;
    }

    g_sb_jni.ready = 1;
    pthread_mutex_unlock(&g_sb_lock);
    return 1;
}

SB_HIDDEN jlong sb_aparcel_native_ptr(const AParcel *p) {
    jlong ptr = 0;
    if (p) memcpy(&ptr, (const char *)p + sizeof(void *), sizeof(ptr));
    return ptr;
}

SB_HIDDEN jobject sb_wrap_parcel(JNIEnv *env, const AParcel *p, jlong *saved_ptr) {
    jlong native = sb_aparcel_native_ptr(p);
    if (!native) return NULL;
    jobject jparcel = (*env)->CallStaticObjectMethod(env, g_sb_jni.parcel_cls, g_sb_jni.parcel_obtain);
    if ((*env)->ExceptionCheck(env) || !jparcel) {
        sb_log_clear_exc(env, "sb_wrap_parcel");
        return NULL;
    }
    *saved_ptr = (*env)->GetLongField(env, jparcel, g_sb_jni.parcel_native_ptr);
    (*env)->SetLongField(env, jparcel, g_sb_jni.parcel_native_ptr, native);
    return jparcel;
}

SB_HIDDEN void sb_unwrap_parcel(JNIEnv *env, jobject jparcel, jlong saved_ptr) {
    if (!jparcel) return;
    (*env)->SetLongField(env, jparcel, g_sb_jni.parcel_native_ptr, saved_ptr);
    (*env)->CallVoidMethod(env, jparcel, g_sb_jni.parcel_recycle);
    sb_log_clear_exc(env, "sb_unwrap_parcel");
    (*env)->DeleteLocalRef(env, jparcel);
}

SB_HIDDEN int sb_copy_tail(JNIEnv *env, const AParcel *in, int32_t from_pos, AParcel *fwd) {
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jin && jfwd) {
        jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
        if (in_size > from_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                   jin, (jint)from_pos, (jint)(in_size - from_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) sb_log_clear_exc(env, "sb_copy_tail");
    }
    if (jfwd) sb_unwrap_parcel(env, jfwd, fwd_saved);
    if (jin) sb_unwrap_parcel(env, jin, in_saved);
    return ok;
}

SB_HIDDEN int sb_copy_reply(JNIEnv *env, const AParcel *remote_reply, AParcel *out) {
    if (!out || !sb_aparcel_native_ptr(out)) return 1;
    AParcel_setDataPosition(out, 0);
    return sb_copy_tail(env, remote_reply, 0, out);
}

SB_HIDDEN int sb_write_typed_reply(JNIEnv *env, AParcel *out, jobject obj) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_typed_object, obj, (jint)1);
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_typed_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_string_reply(JNIEnv *env, AParcel *out, const char *value) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    jstring js = value ? (*env)->NewStringUTF(env, value) : NULL;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_string, js);
    if (js) (*env)->DeleteLocalRef(env, js);
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_string_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_int_reply(AParcel *out, int32_t value) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    int ok = AParcel_writeInt32(out, 0) == STATUS_OK &&
             AParcel_writeInt32(out, value) == STATUS_OK;
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_empty_ok_reply(AParcel *out) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    int ok = AParcel_writeInt32(out, 0) == STATUS_OK;
    AParcel_setDataPosition(out, 0);
    return ok;
}

// Handles both standard UTF-16 interface tokens and Android 16 'SYST' UTF-8 String8 tokens.
SB_HIDDEN int sb_parcel_read_iface_token(const AParcel *in, char *buf, size_t cap) {
    if (!in || !buf || cap == 0) return -1;
    buf[0] = '\0';
    int32_t saved = AParcel_getDataPosition(in);
    AParcel_setDataPosition(in, 0);
    int32_t strict_policy = 0;
    if (AParcel_readInt32(in, &strict_policy) != STATUS_OK) {
        AParcel_setDataPosition(in, saved);
        return -1;
    }
    int32_t next = 0;
    if (AParcel_readInt32(in, &next) != STATUS_OK) {
        AParcel_setDataPosition(in, saved);
        return -1;
    }
    if ((uint32_t)next == SB_PARCEL_TAG_SYST) {
        // Android 16 (API 36) 'SYST' header followed by length-prefixed UTF-8 bytes.
        int32_t header_or_len = 0;
        if (AParcel_readInt32(in, &header_or_len) != STATUS_OK) {
            AParcel_setDataPosition(in, saved);
            return -1;
        }
        int32_t byte_len = header_or_len;
        if (byte_len < 0 || byte_len > 255) {
            AParcel_setDataPosition(in, saved);
            return -1;
        }
        // Advance 4-byte aligned past the length-prefixed UTF-8 payload.
        int32_t cur = AParcel_getDataPosition(in);
        int32_t padded = (byte_len + 1 + 3) & ~3;
        AParcel_setDataPosition(in, cur + padded);
        return 0;
    }
    // Standard Parcel::writeInterfaceToken: rewind to let AParcel_getDataPosition stay right after token.
    AParcel_setDataPosition(in, saved);
    return 0;
}

SB_HIDDEN int sb_jstring_equals(JNIEnv *env, jstring s, const char *utf8) {
    if (!s || !utf8) return 0;
    const char *c = (*env)->GetStringUTFChars(env, s, NULL);
    if (!c) return 0;
    int eq = (strcmp(c, utf8) == 0);
    (*env)->ReleaseStringUTFChars(env, s, c);
    return eq;
}

SB_HIDDEN jstring sb_replace_pkg_in_jstring(JNIEnv *env, jstring s, int *changed) {
    if (changed) *changed = 0;
    if (!s || !g_guest_pkg[0]) return s;
    const char *src = (*env)->GetStringUTFChars(env, s, NULL);
    if (!src) return s;
    if (strcmp(src, g_guest_pkg) == 0) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        if (changed) *changed = 1;
        return (*env)->NewStringUTF(env, g_host_pkg);
    }
    const char *hit = strstr(src, g_guest_pkg);
    if (!hit) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        return s;
    }
    // Avoid rewriting component paths like com.foo.bar/.MainActivity? Keep guest class names
    // intact only when the caller explicitly handles Intent/ComponentName; for generic strings
    // only replace exact package or "package:<pkg>" / "<pkg>:" prefixes.
    size_t g_len = strlen(g_guest_pkg);
    char after = hit[g_len];
    int exact_or_prefix = (hit == src && (after == '\0' || after == ':' || after == ' '))
                       || (strncmp(src, "package:", 8) == 0 && strcmp(src + 8, g_guest_pkg) == 0);
    if (!exact_or_prefix) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        return s;
    }
    size_t h_len = strlen(g_host_pkg);
    size_t src_len = strlen(src);
    char out[512];
    size_t pre = (size_t)(hit - src);
    size_t tail = src_len - pre - g_len;
    if (pre + h_len + tail >= sizeof(out)) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        return s;
    }
    memcpy(out, src, pre);
    memcpy(out + pre, g_host_pkg, h_len);
    memcpy(out + pre + h_len, hit + g_len, tail + 1);
    (*env)->ReleaseStringUTFChars(env, s, src);
    if (changed) *changed = 1;
    return (*env)->NewStringUTF(env, out);
}

SB_HIDDEN int sb_rewrite_attr_source_obj(JNIEnv *env, jobject obj, int is_state) {
    if (!obj || !g_sb_jni.attr_state_pkg) return 0;
    jobject state = is_state ? obj
        : (g_sb_jni.attr_m_state ? (*env)->GetObjectField(env, obj, g_sb_jni.attr_m_state) : NULL);
    if (!state) return 0;
    int modified = 0;
    jstring pkg = (jstring)(*env)->GetObjectField(env, state, g_sb_jni.attr_state_pkg);
    if (pkg && sb_jstring_equals(env, pkg, g_guest_pkg)) {
        jstring jhost = (*env)->NewStringUTF(env, g_host_pkg);
        (*env)->SetObjectField(env, state, g_sb_jni.attr_state_pkg, jhost);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (g_sb_jni.attr_state_tag) {
            (*env)->SetObjectField(env, state, g_sb_jni.attr_state_tag, NULL);
        }
        if (g_sb_jni.attr_state_uid) {
            (*env)->SetIntField(env, state, g_sb_jni.attr_state_uid, (jint)getuid());
        }
        modified = 1;
    }
    if (pkg) (*env)->DeleteLocalRef(env, pkg);
    if (!is_state) (*env)->DeleteLocalRef(env, state);
    if ((*env)->ExceptionCheck(env)) sb_log_clear_exc(env, "sb_rewrite_attr_source_obj");
    return modified;
}

SB_HIDDEN binder_status_t sb_transact_and_copy(JNIEnv *env, const char *iface, AIBinder *remote,
                                               transaction_code_t code, AParcel **fwd, AParcel *out) {
    int has_reply = (out != NULL && sb_aparcel_native_ptr(out) != 0);
    AParcel *remote_reply = NULL;
    binder_status_t rc = AIBinder_transact(remote, code, fwd, &remote_reply,
                                           has_reply ? 0 : FLAG_ONEWAY);
    if (rc == STATUS_OK && has_reply && remote_reply) {
        if (!sb_copy_reply(env, remote_reply, out)) {
            __android_log_print(ANDROID_LOG_WARN, SB_TAG, "%s tx=%u reply copy failed", iface, code);
            rc = STATUS_FAILED_TRANSACTION;
        }
    }
    if (remote_reply) AParcel_delete(remote_reply);
    return rc;
}

SB_HIDDEN void sb_register_pre_hook(const char *iface, int32_t code, SbPreHookFn fn) {
    if (!iface || code <= 0 || !fn) return;
    pthread_mutex_lock(&g_sb_lock);
    for (size_t i = 0; i < g_pre_hook_count; ++i) {
        if (g_pre_hooks[i].code == code && strcmp(g_pre_hooks[i].iface, iface) == 0) {
            g_pre_hooks[i].fn = fn;
            pthread_mutex_unlock(&g_sb_lock);
            return;
        }
    }
    if (g_pre_hook_count < SB_MAX_HOOKS) {
        SbPreHookEntry *e = &g_pre_hooks[g_pre_hook_count++];
        strncpy(e->iface, iface, sizeof(e->iface) - 1);
        e->code = code;
        e->fn = fn;
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN void sb_register_post_hook(const char *iface, int32_t code, SbPostHookFn fn) {
    if (!iface || code <= 0 || !fn) return;
    pthread_mutex_lock(&g_sb_lock);
    for (size_t i = 0; i < g_post_hook_count; ++i) {
        if (g_post_hooks[i].code == code && strcmp(g_post_hooks[i].iface, iface) == 0) {
            g_post_hooks[i].fn = fn;
            pthread_mutex_unlock(&g_sb_lock);
            return;
        }
    }
    if (g_post_hook_count < SB_MAX_HOOKS) {
        SbPostHookEntry *e = &g_post_hooks[g_post_hook_count++];
        strncpy(e->iface, iface, sizeof(e->iface) - 1);
        e->code = code;
        e->fn = fn;
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN void sb_register_tx_sig(const char *iface, int32_t code, const char *sig) {
    if (!iface || code <= 0 || !sig || !sig[0]) return;
    pthread_mutex_lock(&g_sb_lock);
    for (size_t i = 0; i < g_tx_sig_count; ++i) {
        if (g_tx_sigs[i].code == code && strcmp(g_tx_sigs[i].iface, iface) == 0) {
            strncpy(g_tx_sigs[i].sig, sig, sizeof(g_tx_sigs[i].sig) - 1);
            pthread_mutex_unlock(&g_sb_lock);
            return;
        }
    }
    if (g_tx_sig_count < SB_MAX_SIGS) {
        SbTxSigEntry *e = &g_tx_sigs[g_tx_sig_count++];
        strncpy(e->iface, iface, sizeof(e->iface) - 1);
        e->code = code;
        strncpy(e->sig, sig, sizeof(e->sig) - 1);
    } else {
        static int s_warned;
        if (!s_warned) {
            s_warned = 1;
            __android_log_print(ANDROID_LOG_WARN, SB_TAG,
                                "SB_MAX_SIGS (%d) reached; dropping %s tx=%d",
                                SB_MAX_SIGS, iface, code);
        }
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN const char *sb_lookup_tx_sig(const char *iface, int32_t code) {
    if (!iface || code <= 0) return NULL;
    for (size_t i = 0; i < g_tx_sig_count; ++i) {
        if (g_tx_sigs[i].code == code && strcmp(g_tx_sigs[i].iface, iface) == 0) {
            return g_tx_sigs[i].sig;
        }
    }
    return NULL;
}

static SbPreHookFn find_pre_hook(const char *iface, int32_t code) {
    for (size_t i = 0; i < g_pre_hook_count; ++i) {
        if (g_pre_hooks[i].code == code && strcmp(g_pre_hooks[i].iface, iface) == 0) {
            return g_pre_hooks[i].fn;
        }
    }
    return NULL;
}

static SbPostHookFn find_post_hook(const char *iface, int32_t code) {
    for (size_t i = 0; i < g_post_hook_count; ++i) {
        if (g_post_hooks[i].code == code && strcmp(g_post_hooks[i].iface, iface) == 0) {
            return g_post_hooks[i].fn;
        }
    }
    return NULL;
}

static void *sb_on_create(void *args) { return args; }
static void sb_on_destroy(void *user_data) { (void)user_data; }

static binder_status_t sb_remote_on_transact(AIBinder *b, transaction_code_t c,
                                             const AParcel *in, AParcel *out) {
    (void)b; (void)c; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t sb_node_on_transact(AIBinder *binder, transaction_code_t code,
                                           const AParcel *in, AParcel *out) {
    SbBinderNode *node = (SbBinderNode *)AIBinder_getUserData(binder);
    if (!node || !node->remote) return STATUS_FAILED_TRANSACTION;
    if (code == SB_TX_INTERFACE) {
        AParcel_writeString(out, node->iface_desc, (int32_t)strlen(node->iface_desc));
        return STATUS_OK;
    }
    if (code == SB_TX_DUMP) return STATUS_OK;
    if (code == SB_TX_SHELL_CMD) return STATUS_UNKNOWN_ERROR;

    int did_attach = 0;
    JNIEnv *env = sb_acquire_env(&did_attach);
    if (!env) return STATUS_FAILED_TRANSACTION;
    if ((*env)->PushLocalFrame(env, 48) < 0) {
        sb_log_clear_exc(env, "sb PushLocalFrame");
        sb_release_env(did_attach);
        return STATUS_NO_MEMORY;
    }

    int32_t start_pos = AParcel_getDataPosition(in);
    AParcel *fwd = NULL;
    binder_status_t rc = STATUS_OK;
    SbPreHookFn pre = find_pre_hook(node->iface_desc, (int32_t)code);
    SbPostHookFn post = find_post_hook(node->iface_desc, (int32_t)code);

    if (pre) {
        AParcel *pre_fwd = NULL;
        if (AIBinder_prepareTransaction(node->remote, &pre_fwd) == STATUS_OK && pre_fwd) {
            int prc = pre(env, node, code, in, start_pos, pre_fwd, out);
            if (prc == 1) {
                AParcel_delete(pre_fwd);
                (*env)->PopLocalFrame(env, NULL);
                sb_release_env(did_attach);
                return STATUS_OK;
            } else if (prc == 2) {
                fwd = pre_fwd;
            } else if (prc < 0) {
                AParcel_delete(pre_fwd);
                (*env)->PopLocalFrame(env, NULL);
                sb_release_env(did_attach);
                return (binder_status_t)prc;
            } else {
                AParcel_delete(pre_fwd);
                AParcel_setDataPosition(in, start_pos);
            }
        }
    }

    if (!fwd && node->is_provider) {
        AParcel *cp_fwd = NULL;
        if (AIBinder_prepareTransaction(node->remote, &cp_fwd) == STATUS_OK && cp_fwd) {
            if (sb_rewrite_leading_attr_or_pkg(env, node, code, in, start_pos, cp_fwd, out)) {
                fwd = cp_fwd;
            } else {
                AParcel_delete(cp_fwd);
                AParcel_setDataPosition(in, start_pos);
            }
        }
    }

    if (!fwd) {
        const char *sig = sb_lookup_tx_sig(node->iface_desc, (int32_t)code);
        if (sig && (strstr(sig, "String;") || strstr(sig, "AttributionSource"))) {
            AParcel *rw_fwd = NULL;
            if (AIBinder_prepareTransaction(node->remote, &rw_fwd) == STATUS_OK && rw_fwd) {
                if (sb_rewrite_request_by_sig(env, node, code, sig, in, start_pos, rw_fwd)) {
                    fwd = rw_fwd;
                } else {
                    AParcel_delete(rw_fwd);
                    AParcel_setDataPosition(in, start_pos);
                }
            }
        }
    }

    if (!fwd) {
        rc = AIBinder_prepareTransaction(node->remote, &fwd);
        if (rc != STATUS_OK || !fwd) {
            (*env)->PopLocalFrame(env, NULL);
            sb_release_env(did_attach);
            return rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
        }
        if (!sb_copy_tail(env, in, start_pos, fwd)) {
            AParcel_delete(fwd);
            (*env)->PopLocalFrame(env, NULL);
            sb_release_env(did_attach);
            return STATUS_FAILED_TRANSACTION;
        }
    }

    if (!post) {
        rc = sb_transact_and_copy(env, node->iface_desc, node->remote, code, &fwd, out);
    } else {
        int has_reply = (out != NULL && sb_aparcel_native_ptr(out) != 0);
        AParcel *remote_reply = NULL;
        rc = AIBinder_transact(node->remote, code, &fwd, &remote_reply,
                               has_reply ? 0 : FLAG_ONEWAY);
        if (rc == STATUS_OK && has_reply && remote_reply) {
            int handled = post(env, node, code, remote_reply, out);
            if (!handled && !sb_copy_reply(env, remote_reply, out)) {
                rc = STATUS_FAILED_TRANSACTION;
            }
        }
        if (remote_reply) AParcel_delete(remote_reply);
    }

    (*env)->PopLocalFrame(env, NULL);
    sb_release_env(did_attach);
    return rc;
}

static int verify_aparcel_bridge(JNIEnv *env, AIBinder *remote) {
    pthread_mutex_lock(&g_sb_lock);
    if (g_bridge_verified) {
        int ok = g_bridge_verified > 0;
        pthread_mutex_unlock(&g_sb_lock);
        return ok;
    }
    pthread_mutex_unlock(&g_sb_lock);

    AParcel *probe = NULL;
    binder_status_t st = AIBinder_prepareTransaction(remote, &probe);
    if (st != STATUS_OK || !probe) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder parcel bridge prepare failed: %d", st);
        pthread_mutex_lock(&g_sb_lock);
        g_bridge_verified = -1;
        pthread_mutex_unlock(&g_sb_lock);
        return 0;
    }
    int32_t pos = AParcel_getDataPosition(probe);
    st = AParcel_writeInt32(probe, PARCEL_BRIDGE_MAGIC);
    jint val = 0;
    int exc = 0;
    if (st == STATUS_OK) {
        jlong saved = 0;
        jobject jp = sb_wrap_parcel(env, probe, &saved);
        if (jp) {
            (*env)->CallVoidMethod(env, jp, g_sb_jni.parcel_set_data_pos, (jint)pos);
            val = (*env)->CallIntMethod(env, jp, g_sb_jni.parcel_read_int);
            exc = (*env)->ExceptionCheck(env);
            if (exc) (*env)->ExceptionClear(env);
            sb_unwrap_parcel(env, jp, saved);
        }
    }
    AParcel_delete(probe);
    int ok = (st == STATUS_OK && !exc && val == PARCEL_BRIDGE_MAGIC);
    pthread_mutex_lock(&g_sb_lock);
    g_bridge_verified = ok ? 1 : -1;
    pthread_mutex_unlock(&g_sb_lock);
    if (ok) {
        __android_log_print(ANDROID_LOG_INFO, SB_TAG, "AIBinder parcel bridge self-test OK");
    } else {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder parcel bridge self-test FAILED (st=%d exc=%d val=0x%x)",
                            st, exc, (unsigned int)val);
    }
    return ok;
}

SB_HIDDEN SbBinderNode *sb_wrap_binder_node(JNIEnv *env, const char *svc_name,
                                            const char *iface_desc, AIBinder *remote,
                                            int is_provider) {
    if (!remote || !iface_desc || !sb_init_jni(env)) {
        return NULL;
    }
    pthread_mutex_lock(&g_sb_lock);
    AIBinder_Class *existing_remote_cls = NULL;
    AIBinder_Class *existing_proxy_cls = NULL;
    SbBinderNode *slot = NULL;
    for (size_t i = 0; i < SB_MAX_NODES; ++i) {
        if (g_nodes[i].in_use) {
            if (!existing_remote_cls && strcmp(g_nodes[i].iface_desc, iface_desc) == 0) {
                existing_remote_cls = g_nodes[i].remote_cls;
                existing_proxy_cls = g_nodes[i].proxy_cls;
            }
        } else if (!slot) {
            slot = &g_nodes[i];
        }
    }
    if (!slot) {
        pthread_mutex_unlock(&g_sb_lock);
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG, "AIBinder node table full for %s", iface_desc);
        return NULL;
    }
    memset(slot, 0, sizeof(*slot));
    slot->in_use = 1;
    slot->is_provider = is_provider;
    strncpy(slot->svc_name, svc_name ? svc_name : "", sizeof(slot->svc_name) - 1);
    strncpy(slot->iface_desc, iface_desc, sizeof(slot->iface_desc) - 1);
    pthread_mutex_unlock(&g_sb_lock);

    slot->remote_cls = existing_remote_cls
        ? existing_remote_cls
        : AIBinder_Class_define(slot->iface_desc, sb_on_create, sb_on_destroy, sb_remote_on_transact);
    slot->proxy_cls = existing_proxy_cls
        ? existing_proxy_cls
        : AIBinder_Class_define(slot->iface_desc, sb_on_create, sb_on_destroy, sb_node_on_transact);
    if (!slot->remote_cls || !slot->proxy_cls ||
        !AIBinder_associateClass(remote, slot->remote_cls)) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder_associateClass failed for %s (svc=%s)",
                            iface_desc, svc_name ? svc_name : "");
        slot->in_use = 0;
        return NULL;
    }
    if (!verify_aparcel_bridge(env, remote)) {
        slot->in_use = 0;
        return NULL;
    }
    AIBinder_incStrong(remote);
    slot->remote = remote;
    slot->proxy = AIBinder_new(slot->proxy_cls, slot);
    if (!slot->proxy) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder_new proxy failed for %s", iface_desc);
        AIBinder_decStrong(slot->remote);
        slot->remote = NULL;
        slot->in_use = 0;
        return NULL;
    }
    return slot;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeInit(
        JNIEnv *env, jclass clazz, jstring guest_pkg, jstring host_pkg) {
    (void)clazz;
    if (!g_vm) (*env)->GetJavaVM(env, &g_vm);
    const char *gp = guest_pkg ? (*env)->GetStringUTFChars(env, guest_pkg, NULL) : NULL;
    const char *hp = host_pkg ? (*env)->GetStringUTFChars(env, host_pkg, NULL) : NULL;
    sb_set_packages(gp, hp);
    if (gp) (*env)->ReleaseStringUTFChars(env, guest_pkg, gp);
    if (hp) (*env)->ReleaseStringUTFChars(env, host_pkg, hp);
    sb_init_jni(env);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeSetHostToken(
        JNIEnv *env, jclass clazz, jobject token) {
    (void)clazz;
    sb_set_host_token(env, token);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeRegisterTxSig(
        JNIEnv *env, jclass clazz, jstring iface, jint code, jstring sig) {
    (void)clazz;
    const char *ic = iface ? (*env)->GetStringUTFChars(env, iface, NULL) : NULL;
    const char *sc = sig ? (*env)->GetStringUTFChars(env, sig, NULL) : NULL;
    if (ic && sc) sb_register_tx_sig(ic, (int32_t)code, sc);
    if (ic) (*env)->ReleaseStringUTFChars(env, iface, ic);
    if (sc) (*env)->ReleaseStringUTFChars(env, sig, sc);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeInstallHooks(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!sb_init_jni(env)) return;
    pthread_mutex_lock(&g_sb_lock);
    int already = g_hooks_installed;
    g_hooks_installed = 1;
    pthread_mutex_unlock(&g_sb_lock);
    if (already) return;
    sb_install_pm_hooks(env);
    sb_install_window_session_hooks(env);
    sb_install_activity_hooks(env);
}

JNIEXPORT jobject JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeWrapService(
        JNIEnv *env, jclass clazz, jstring svc_name, jstring iface_desc,
        jobject real_binder, jboolean is_provider) {
    (void)clazz;
    if (!real_binder || !iface_desc) return NULL;
    if (!g_vm) (*env)->GetJavaVM(env, &g_vm);
    AIBinder *remote = AIBinder_fromJavaBinder(env, real_binder);
    if (!remote) return NULL;
    const char *sn = svc_name ? (*env)->GetStringUTFChars(env, svc_name, NULL) : NULL;
    const char *id = (*env)->GetStringUTFChars(env, iface_desc, NULL);
    SbBinderNode *node = id ? sb_wrap_binder_node(env, sn, id, remote, is_provider ? 1 : 0) : NULL;
    if (sn) (*env)->ReleaseStringUTFChars(env, svc_name, sn);
    if (id) (*env)->ReleaseStringUTFChars(env, iface_desc, id);
    AIBinder_decStrong(remote);
    if (!node || !node->proxy) return NULL;
    return AIBinder_toJavaBinder(env, node->proxy);
}
