// SPDX-License-Identifier: GPL-3.0-or-later
// Core native AIBinder proxy helpers, JNI cache, and AParcel <-> Parcel bridge.
// Modeled after sanbuff-cpp (vdesk_binder_node.c, vdesk_parcel_jni.c) so
// framework singletons remain genuine *$Stub$Proxy instances.

#include "binder_proxy_internal.h"

#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <string.h>

#define PARCEL_BRIDGE_MAGIC ((int32_t)0x58524431)

BP_HIDDEN pthread_mutex_t g_bp_lock = PTHREAD_MUTEX_INITIALIZER;
BP_HIDDEN BpJniCache g_bp_jni;

static JavaVM *g_vm;
static int g_bridge_verified;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_vm = vm;
    return JNI_VERSION_1_6;
}

BP_HIDDEN void bp_ensure_vm(JNIEnv *env) {
    if (!g_vm && env) (*env)->GetJavaVM(env, &g_vm);
}

BP_HIDDEN void bp_log_clear_exc(JNIEnv *env, const char *where) {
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
        __android_log_print(ANDROID_LOG_WARN, BP_TAG, "AIBinder proxy JNI exception in %s: %s",
                            where, utf ? utf : "<unknown>");
        if (utf) (*env)->ReleaseStringUTFChars(env, msg, utf);
        if (msg) (*env)->DeleteLocalRef(env, msg);
        if (obj_cls) (*env)->DeleteLocalRef(env, obj_cls);
        (*env)->DeleteLocalRef(env, exc);
    } else {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG, "AIBinder proxy JNI exception in %s", where);
    }
}

BP_HIDDEN JNIEnv *bp_acquire_env(int *did_attach) {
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

BP_HIDDEN void bp_release_env(int did_attach) {
    if (did_attach && g_vm) (*g_vm)->DetachCurrentThread(g_vm);
}

static jobject load_creator(JNIEnv *env, const char *cls_name) {
    jclass local = (*env)->FindClass(env, cls_name);
    if (!local) {
        bp_log_clear_exc(env, cls_name);
        return NULL;
    }
    jfieldID fid = (*env)->GetStaticFieldID(env, local, "CREATOR", "Landroid/os/Parcelable$Creator;");
    jobject global = NULL;
    if (fid) {
        jobject creator = (*env)->GetStaticObjectField(env, local, fid);
        if (creator) {
            global = (*env)->NewGlobalRef(env, creator);
            (*env)->DeleteLocalRef(env, creator);
        }
    }
    bp_log_clear_exc(env, cls_name);
    (*env)->DeleteLocalRef(env, local);
    return global;
}

BP_HIDDEN int bp_init_jni(JNIEnv *env) {
    pthread_mutex_lock(&g_bp_lock);
    if (g_bp_jni.ready || g_bp_jni.failed) {
        int ok = g_bp_jni.ready;
        pthread_mutex_unlock(&g_bp_lock);
        return ok;
    }

    jclass parcel_local = (*env)->FindClass(env, "android/os/Parcel");
    jclass vp_local = (*env)->FindClass(env, "android/content/pm/VersionedPackage");
    jclass pi_local = (*env)->FindClass(env, "android/content/pm/PackageInfo");
    jclass cn_local = (*env)->FindClass(env, "android/content/ComponentName");
    jclass ga_local = (*env)->FindClass(env, "com/xrdroid/sandbox/GuestActivity");
    jclass gp_local = (*env)->FindClass(env, "com/xrdroid/sandbox/GuestPackageCompat");
    if (!parcel_local || !vp_local || !pi_local || !cn_local || !ga_local || !gp_local) {
        bp_log_clear_exc(env, "bp_init_jni FindClass");
        goto fail;
    }

    g_bp_jni.parcel_cls = (jclass)(*env)->NewGlobalRef(env, parcel_local);
    g_bp_jni.guest_activity_cls = (jclass)(*env)->NewGlobalRef(env, ga_local);
    g_bp_jni.guest_pm_compat_cls = (jclass)(*env)->NewGlobalRef(env, gp_local);

    g_bp_jni.parcel_obtain = (*env)->GetStaticMethodID(env, parcel_local, "obtain", "()Landroid/os/Parcel;");
    g_bp_jni.parcel_recycle = (*env)->GetMethodID(env, parcel_local, "recycle", "()V");
    g_bp_jni.parcel_data_pos = (*env)->GetMethodID(env, parcel_local, "dataPosition", "()I");
    g_bp_jni.parcel_set_data_pos = (*env)->GetMethodID(env, parcel_local, "setDataPosition", "(I)V");
    g_bp_jni.parcel_data_size = (*env)->GetMethodID(env, parcel_local, "dataSize", "()I");
    g_bp_jni.parcel_append_from = (*env)->GetMethodID(env, parcel_local, "appendFrom", "(Landroid/os/Parcel;II)V");
    g_bp_jni.parcel_read_int = (*env)->GetMethodID(env, parcel_local, "readInt", "()I");
    g_bp_jni.parcel_write_int = (*env)->GetMethodID(env, parcel_local, "writeInt", "(I)V");
    g_bp_jni.parcel_read_string = (*env)->GetMethodID(env, parcel_local, "readString", "()Ljava/lang/String;");
    g_bp_jni.parcel_write_string = (*env)->GetMethodID(env, parcel_local, "writeString", "(Ljava/lang/String;)V");
    g_bp_jni.parcel_read_strong_binder = (*env)->GetMethodID(env, parcel_local, "readStrongBinder", "()Landroid/os/IBinder;");
    g_bp_jni.parcel_write_strong_binder = (*env)->GetMethodID(env, parcel_local, "writeStrongBinder", "(Landroid/os/IBinder;)V");
    g_bp_jni.parcel_read_typed_object = (*env)->GetMethodID(env, parcel_local, "readTypedObject",
                                                            "(Landroid/os/Parcelable$Creator;)Ljava/lang/Object;");
    g_bp_jni.parcel_write_typed_object = (*env)->GetMethodID(env, parcel_local, "writeTypedObject",
                                                             "(Landroid/os/Parcelable;I)V");
    g_bp_jni.parcel_write_no_exception = (*env)->GetMethodID(env, parcel_local, "writeNoException", "()V");
    g_bp_jni.parcel_native_ptr = (*env)->GetFieldID(env, parcel_local, "mNativePtr", "J");

    g_bp_jni.intent_creator = load_creator(env, "android/content/Intent");
    g_bp_jni.pkg_info_creator = load_creator(env, "android/content/pm/PackageInfo");
    g_bp_jni.app_info_creator = load_creator(env, "android/content/pm/ApplicationInfo");
    g_bp_jni.act_info_creator = load_creator(env, "android/content/pm/ActivityInfo");
    g_bp_jni.component_name_creator = load_creator(env, "android/content/ComponentName");
    g_bp_jni.component_name_get_pkg = (*env)->GetMethodID(env, cn_local, "getPackageName", "()Ljava/lang/String;");
    g_bp_jni.component_name_get_cls = (*env)->GetMethodID(env, cn_local, "getClassName", "()Ljava/lang/String;");
    g_bp_jni.versioned_pkg_creator = load_creator(env, "android/content/pm/VersionedPackage");
    g_bp_jni.versioned_pkg_get_name = (*env)->GetMethodID(env, vp_local, "getPackageName", "()Ljava/lang/String;");
    g_bp_jni.pkg_info_app_info = (*env)->GetFieldID(env, pi_local, "applicationInfo",
                                                    "Landroid/content/pm/ApplicationInfo;");

    g_bp_jni.route_intent = (*env)->GetStaticMethodID(env, ga_local, "routeIntent",
                                                      "(Landroid/content/Intent;)Landroid/content/Intent;");
    g_bp_jni.patch_host_pkg_info = (*env)->GetStaticMethodID(
        env, gp_local, "patchHostPackageInfo",
        "(Landroid/content/pm/PackageInfo;Landroid/content/pm/PackageInfo;)V");
    g_bp_jni.patch_host_app_info = (*env)->GetStaticMethodID(
        env, gp_local, "patchHostApplicationInfo",
        "(Landroid/content/pm/ApplicationInfo;Landroid/content/pm/PackageInfo;)V");
    g_bp_jni.patch_host_act_info = (*env)->GetStaticMethodID(
        env, gp_local, "patchHostActivityInfo",
        "(Landroid/content/pm/ActivityInfo;Landroid/content/pm/PackageInfo;Ljava/lang/String;)V");
    g_bp_jni.find_guest_act_info = (*env)->GetStaticMethodID(
        env, gp_local, "findGuestActivityInfo",
        "(Landroid/content/pm/PackageInfo;Ljava/lang/String;Ljava/lang/String;)Landroid/content/pm/ActivityInfo;");
    g_bp_jni.find_guest_prov_info = (*env)->GetStaticMethodID(
        env, gp_local, "findGuestProviderInfo",
        "(Landroid/content/pm/PackageInfo;Ljava/lang/String;)Landroid/content/pm/ProviderInfo;");

    if ((*env)->ExceptionCheck(env) || !g_bp_jni.parcel_cls || !g_bp_jni.parcel_obtain ||
        !g_bp_jni.parcel_recycle || !g_bp_jni.parcel_data_pos || !g_bp_jni.parcel_set_data_pos ||
        !g_bp_jni.parcel_data_size || !g_bp_jni.parcel_append_from || !g_bp_jni.parcel_read_int ||
        !g_bp_jni.parcel_write_int || !g_bp_jni.parcel_read_string || !g_bp_jni.parcel_write_string ||
        !g_bp_jni.parcel_read_strong_binder || !g_bp_jni.parcel_write_strong_binder ||
        !g_bp_jni.parcel_read_typed_object || !g_bp_jni.parcel_write_typed_object ||
        !g_bp_jni.parcel_write_no_exception || !g_bp_jni.parcel_native_ptr ||
        !g_bp_jni.intent_creator || !g_bp_jni.pkg_info_creator ||
        !g_bp_jni.app_info_creator || !g_bp_jni.act_info_creator ||
        !g_bp_jni.component_name_creator || !g_bp_jni.component_name_get_pkg ||
        !g_bp_jni.component_name_get_cls || !g_bp_jni.versioned_pkg_creator ||
        !g_bp_jni.versioned_pkg_get_name || !g_bp_jni.pkg_info_app_info ||
        !g_bp_jni.route_intent || !g_bp_jni.patch_host_pkg_info ||
        !g_bp_jni.patch_host_app_info || !g_bp_jni.patch_host_act_info ||
        !g_bp_jni.find_guest_act_info || !g_bp_jni.find_guest_prov_info) {
        bp_log_clear_exc(env, "bp_init_jni members");
        goto fail;
    }

    (*env)->DeleteLocalRef(env, parcel_local);
    (*env)->DeleteLocalRef(env, vp_local);
    (*env)->DeleteLocalRef(env, pi_local);
    (*env)->DeleteLocalRef(env, cn_local);
    (*env)->DeleteLocalRef(env, ga_local);
    (*env)->DeleteLocalRef(env, gp_local);
    g_bp_jni.ready = 1;
    pthread_mutex_unlock(&g_bp_lock);
    return 1;

fail:
    if (parcel_local) (*env)->DeleteLocalRef(env, parcel_local);
    if (vp_local) (*env)->DeleteLocalRef(env, vp_local);
    if (pi_local) (*env)->DeleteLocalRef(env, pi_local);
    if (cn_local) (*env)->DeleteLocalRef(env, cn_local);
    if (ga_local) (*env)->DeleteLocalRef(env, ga_local);
    if (gp_local) (*env)->DeleteLocalRef(env, gp_local);
    g_bp_jni.failed = 1;
    pthread_mutex_unlock(&g_bp_lock);
    return 0;
}

// Matches sanbuff-cpp 002aced4_FUN_002aced4.c: AParcel stores android::Parcel* at +sizeof(void*).
BP_HIDDEN jlong bp_aparcel_native_ptr(const AParcel *p) {
    jlong ptr = 0;
    if (p) memcpy(&ptr, (const char *)p + sizeof(void *), sizeof(ptr));
    return ptr;
}

BP_HIDDEN jobject bp_wrap_parcel(JNIEnv *env, const AParcel *p, jlong *saved_ptr) {
    jlong native = bp_aparcel_native_ptr(p);
    if (!native) return NULL;
    jobject jparcel = (*env)->CallStaticObjectMethod(env, g_bp_jni.parcel_cls, g_bp_jni.parcel_obtain);
    if ((*env)->ExceptionCheck(env) || !jparcel) {
        bp_log_clear_exc(env, "bp_wrap_parcel obtain");
        return NULL;
    }
    *saved_ptr = (*env)->GetLongField(env, jparcel, g_bp_jni.parcel_native_ptr);
    (*env)->SetLongField(env, jparcel, g_bp_jni.parcel_native_ptr, native);
    return jparcel;
}

BP_HIDDEN void bp_unwrap_parcel(JNIEnv *env, jobject jparcel, jlong saved_ptr) {
    if (!jparcel) return;
    (*env)->SetLongField(env, jparcel, g_bp_jni.parcel_native_ptr, saved_ptr);
    (*env)->CallVoidMethod(env, jparcel, g_bp_jni.parcel_recycle);
    bp_log_clear_exc(env, "bp_unwrap_parcel recycle");
    (*env)->DeleteLocalRef(env, jparcel);
}

static int verify_aparcel_bridge(JNIEnv *env, AIBinder *remote) {
    pthread_mutex_lock(&g_bp_lock);
    if (g_bridge_verified) {
        int ok = g_bridge_verified > 0;
        pthread_mutex_unlock(&g_bp_lock);
        return ok;
    }
    pthread_mutex_unlock(&g_bp_lock);

    AParcel *probe = NULL;
    binder_status_t st = AIBinder_prepareTransaction(remote, &probe);
    if (st != STATUS_OK || !probe) {
        __android_log_print(ANDROID_LOG_ERROR, BP_TAG, "AIBinder parcel bridge prepare failed: %d", st);
        pthread_mutex_lock(&g_bp_lock);
        g_bridge_verified = -1;
        pthread_mutex_unlock(&g_bp_lock);
        return 0;
    }

    int32_t pos = AParcel_getDataPosition(probe);
    st = AParcel_writeInt32(probe, PARCEL_BRIDGE_MAGIC);
    jint read_val = 0;
    int exc = 0;
    if (st == STATUS_OK) {
        jlong saved = 0;
        jobject jprobe = bp_wrap_parcel(env, probe, &saved);
        if (jprobe) {
            (*env)->CallVoidMethod(env, jprobe, g_bp_jni.parcel_set_data_pos, (jint)pos);
            read_val = (*env)->CallIntMethod(env, jprobe, g_bp_jni.parcel_read_int);
            exc = (*env)->ExceptionCheck(env);
            if (exc) (*env)->ExceptionClear(env);
            bp_unwrap_parcel(env, jprobe, saved);
        }
    }
    AParcel_delete(probe);

    int ok = (st == STATUS_OK && !exc && read_val == PARCEL_BRIDGE_MAGIC);
    pthread_mutex_lock(&g_bp_lock);
    g_bridge_verified = ok ? 1 : -1;
    pthread_mutex_unlock(&g_bp_lock);
    if (ok) {
        __android_log_print(ANDROID_LOG_INFO, BP_TAG, "AIBinder parcel bridge self-test OK");
    } else {
        __android_log_print(ANDROID_LOG_ERROR, BP_TAG,
                            "AIBinder parcel bridge self-test FAILED (st=%d exc=%d val=0x%x)",
                            st, exc, (unsigned int)read_val);
    }
    return ok;
}

BP_HIDDEN int bp_jstring_equals(JNIEnv *env, jstring jstr, const char *cstr) {
    if (!jstr || !cstr) return 0;
    const char *utf = (*env)->GetStringUTFChars(env, jstr, NULL);
    if (!utf) {
        bp_log_clear_exc(env, "bp_jstring_equals");
        return 0;
    }
    int eq = strcmp(utf, cstr) == 0;
    (*env)->ReleaseStringUTFChars(env, jstr, utf);
    return eq;
}

BP_HIDDEN void bp_copy_jstring(JNIEnv *env, jstring jstr, char *dst, size_t cap) {
    dst[0] = '\0';
    if (!jstr || cap == 0) return;
    const char *utf = (*env)->GetStringUTFChars(env, jstr, NULL);
    if (!utf) {
        bp_log_clear_exc(env, "bp_copy_jstring");
        return;
    }
    size_t len = strlen(utf);
    if (len >= cap) len = cap - 1;
    memcpy(dst, utf, len);
    dst[len] = '\0';
    (*env)->ReleaseStringUTFChars(env, jstr, utf);
}

BP_HIDDEN int bp_copy_reply(JNIEnv *env, const AParcel *src, AParcel *dst) {
    // Oneway transactions pass a wrapper AParcel whose android::Parcel* is null.
    if (!dst || !bp_aparcel_native_ptr(dst)) return 1;
    if (!src || !bp_aparcel_native_ptr(src)) return 1;
    jlong s_saved = 0, d_saved = 0;
    jobject jsrc = bp_wrap_parcel(env, src, &s_saved);
    jobject jdst = bp_wrap_parcel(env, dst, &d_saved);
    int ok = 0;
    if (jsrc && jdst) {
        jint size = (*env)->CallIntMethod(env, jsrc, g_bp_jni.parcel_data_size);
        (*env)->CallVoidMethod(env, jdst, g_bp_jni.parcel_set_data_pos, (jint)0);
        if (size > 0) {
            (*env)->CallVoidMethod(env, jdst, g_bp_jni.parcel_append_from, jsrc, (jint)0, size);
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "bp_copy_reply");
    }
    if (jdst) bp_unwrap_parcel(env, jdst, d_saved);
    if (jsrc) bp_unwrap_parcel(env, jsrc, s_saved);
    if (ok) AParcel_setDataPosition(dst, 0);
    return ok;
}

BP_HIDDEN int bp_write_typed_reply(JNIEnv *env, AParcel *out, jobject obj) {
    if (!out || !bp_aparcel_native_ptr(out)) return 1;
    jlong out_saved = 0;
    jobject jout = bp_wrap_parcel(env, out, &out_saved);
    int ok = 0;
    if (jout) {
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_set_data_pos, (jint)0);
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_write_no_exception);
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_write_typed_object,
                               obj, (jint)BP_PARCELABLE_WRITE_RETURN_VALUE);
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "bp_write_typed_reply");
        bp_unwrap_parcel(env, jout, out_saved);
    }
    if (ok) AParcel_setDataPosition(out, 0);
    return ok;
}

BP_HIDDEN int bp_write_string_reply(JNIEnv *env, AParcel *out, const char *value) {
    if (!out || !bp_aparcel_native_ptr(out)) return 1;
    jlong out_saved = 0;
    jobject jout = bp_wrap_parcel(env, out, &out_saved);
    int ok = 0;
    if (jout) {
        jstring jval = value ? (*env)->NewStringUTF(env, value) : NULL;
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_set_data_pos, (jint)0);
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_write_no_exception);
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_write_string, jval);
        if (jval) (*env)->DeleteLocalRef(env, jval);
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "bp_write_string_reply");
        bp_unwrap_parcel(env, jout, out_saved);
    }
    if (ok) AParcel_setDataPosition(out, 0);
    return ok;
}

BP_HIDDEN int bp_write_int_reply(JNIEnv *env, AParcel *out, jint value) {
    if (!out || !bp_aparcel_native_ptr(out)) return 1;
    jlong out_saved = 0;
    jobject jout = bp_wrap_parcel(env, out, &out_saved);
    int ok = 0;
    if (jout) {
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_set_data_pos, (jint)0);
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_write_no_exception);
        (*env)->CallVoidMethod(env, jout, g_bp_jni.parcel_write_int, value);
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "bp_write_int_reply");
        bp_unwrap_parcel(env, jout, out_saved);
    }
    if (ok) AParcel_setDataPosition(out, 0);
    return ok;
}

// Always takes ownership of *fwd via AIBinder_transact.
BP_HIDDEN binder_status_t bp_transact_and_copy(JNIEnv *env, const char *iface, AIBinder *remote,
                                               transaction_code_t code, AParcel **fwd,
                                               AParcel *out) {
    AParcel *remote_reply = NULL;
    int has_reply = (out != NULL && bp_aparcel_native_ptr(out) != 0);
    binder_flags_t flags = has_reply ? 0 : FLAG_ONEWAY;
    binder_status_t rc = AIBinder_transact(remote, code, fwd, &remote_reply, flags);
    if (rc != STATUS_OK) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG,
                            "AIBinder %s tx=%u transact FAILED rc=%d flags=%u",
                            iface, code, rc, flags);
    }
    if (rc == STATUS_OK && has_reply && remote_reply) {
        if (!bp_copy_reply(env, remote_reply, out)) {
            __android_log_print(ANDROID_LOG_WARN, BP_TAG,
                                "AIBinder %s tx=%u copy reply FAILED", iface, code);
            rc = STATUS_FAILED_TRANSACTION;
        }
    }
    if (remote_reply) AParcel_delete(remote_reply);
    return rc;
}

BP_HIDDEN binder_status_t bp_forward_tail(JNIEnv *env, const char *iface, AIBinder *remote,
                                          transaction_code_t code, const AParcel *in,
                                          int32_t start_pos, AParcel *out) {
    AParcel *fwd = NULL;
    binder_status_t rc = AIBinder_prepareTransaction(remote, &fwd);
    if (rc != STATUS_OK || !fwd) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG,
                            "AIBinder %s tx=%u prepare failed rc=%d", iface, code, rc);
        return rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
    }

    jint in_size = 0;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    jobject jfwd = bp_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jin && jfwd) {
        in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);
        if (in_size > start_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, (jint)start_pos, (jint)(in_size - start_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "bp_forward_tail appendFrom");
    }
    if (jfwd) bp_unwrap_parcel(env, jfwd, fwd_saved);
    if (jin) bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG,
                            "AIBinder %s tx=%u forward append FAILED (start=%d size=%d)",
                            iface, code, start_pos, (int)in_size);
        AParcel_delete(fwd);
        return STATUS_FAILED_TRANSACTION;
    }

    return bp_transact_and_copy(env, iface, remote, code, &fwd, out);
}

static void *passthrough_create(void *args) { return args; }
static void noop_destroy(void *user_data) { (void)user_data; }
static binder_status_t noop_transact(AIBinder *binder, transaction_code_t code,
                                     const AParcel *in, AParcel *out) {
    (void)binder;
    (void)code;
    (void)in;
    (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

BP_HIDDEN AIBinder *bp_prepare_remote(JNIEnv *env, jobject real_binder, const char *iface,
                                      AIBinder_Class **out_remote_cls) {
    AIBinder *remote = AIBinder_fromJavaBinder(env, real_binder);
    if (!remote) return NULL;
    AIBinder_Class *remote_cls = AIBinder_Class_define(
        iface, passthrough_create, noop_destroy, noop_transact);
    if (!remote_cls || !AIBinder_associateClass(remote, remote_cls) ||
        !verify_aparcel_bridge(env, remote)) {
        AIBinder_decStrong(remote);
        return NULL;
    }
    *out_remote_cls = remote_cls;
    return remote;
}

BP_HIDDEN AIBinder *bp_create_proxy(const char *iface, AIBinder_Class_onTransact on_transact,
                                    void *user_data, AIBinder_Class **out_proxy_cls) {
    AIBinder_Class *proxy_cls = AIBinder_Class_define(
        iface, passthrough_create, noop_destroy, on_transact);
    if (!proxy_cls) return NULL;
    AIBinder *proxy = AIBinder_new(proxy_cls, user_data);
    if (!proxy) return NULL;
    *out_proxy_cls = proxy_cls;
    return proxy;
}
