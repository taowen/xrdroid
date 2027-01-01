// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder pre-hooks routing local guest Services through SandboxServices.
// Split out of sandbox_activity.c.

#include "sandbox_binder_internal.h"

#include <android/log.h>

#define AM_IFACE "android.app.IActivityManager"
#define AM_STUB  "android/app/IActivityManager$Stub"

static int am_on_start_service(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                               const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_start || !g_sb_jni.intent_creator) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    int ok_read = !(*env)->ExceptionCheck(env) && intent != NULL;
    (*env)->ExceptionClear(env);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    sb_unwrap_parcel(env, jin, saved);
    if (!ok_read) {
        if (intent) (*env)->DeleteLocalRef(env, intent);
        return 0;
    }
    jobject cn = (*env)->CallStaticObjectMethod(env, g_sb_jni.services_cls, g_sb_jni.svc_start, intent);
    (*env)->DeleteLocalRef(env, intent);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_start_service");
        return 0;
    }
    if (!cn) return 0;
    int ok = sb_write_typed_reply(env, out, cn);
    (*env)->DeleteLocalRef(env, cn);
    return ok ? 1 : -1;
}

static int am_on_stop_service(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                              const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_stop || !g_sb_jni.intent_creator) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    int ok_read = !(*env)->ExceptionCheck(env) && intent != NULL;
    (*env)->ExceptionClear(env);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    sb_unwrap_parcel(env, jin, saved);
    if (!ok_read) {
        if (intent) (*env)->DeleteLocalRef(env, intent);
        return 0;
    }
    jint rc = (*env)->CallStaticIntMethod(env, g_sb_jni.services_cls, g_sb_jni.svc_stop, intent);
    (*env)->DeleteLocalRef(env, intent);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_stop_service");
        return 0;
    }
    if (rc < 0) return 0;
    return sb_write_int_reply(out, rc) ? 1 : -1;
}

static int am_on_stop_service_token(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_stop_token) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    jobject token = NULL;
    jint start_id = -1;
    int parsed = 0;
    if (g_sb_jni.cn_creator) {
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
        jobject cn = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.cn_creator);
        token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
        start_id = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        parsed = !(*env)->ExceptionCheck(env) && token != NULL;
        (*env)->ExceptionClear(env);
        if (cn) (*env)->DeleteLocalRef(env, cn);
    }
    if (!parsed) {
        if (token) { (*env)->DeleteLocalRef(env, token); token = NULL; }
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
        jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
        token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
        start_id = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        parsed = !(*env)->ExceptionCheck(env) && token != NULL;
        (*env)->ExceptionClear(env);
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
    }
    sb_unwrap_parcel(env, jin, saved);
    if (!parsed) {
        if (token) (*env)->DeleteLocalRef(env, token);
        return 0;
    }
    jint rc = (*env)->CallStaticIntMethod(env, g_sb_jni.services_cls,
                                          g_sb_jni.svc_stop_token, token, start_id);
    (*env)->DeleteLocalRef(env, token);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_stop_service_token");
        return 0;
    }
    if (rc < 0) return 0;
    return sb_write_bool_reply(env, out, rc != 0) ? 1 : -1;
}

static int am_on_bind_service(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                              const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_bind || !g_sb_jni.intent_creator) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    jstring resolved_type = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject conn = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    int ok_read = !(*env)->ExceptionCheck(env) && intent != NULL;
    (*env)->ExceptionClear(env);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    if (token) (*env)->DeleteLocalRef(env, token);
    if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);
    sb_unwrap_parcel(env, jin, saved);
    if (!ok_read) {
        if (intent) (*env)->DeleteLocalRef(env, intent);
        if (conn) (*env)->DeleteLocalRef(env, conn);
        return 0;
    }
    jint rc = (*env)->CallStaticIntMethod(env, g_sb_jni.services_cls, g_sb_jni.svc_bind, intent, conn);
    (*env)->DeleteLocalRef(env, intent);
    if (conn) (*env)->DeleteLocalRef(env, conn);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_bind_service");
        return 0;
    }
    if (rc <= 0) return 0;
    return sb_write_int_reply(out, 1) ? 1 : -1;
}

static int am_on_unbind_service(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_unbind) return 0;
    jobject conn = sb_read_leading_binder(env, in, sp);
    if (!conn) return 0;
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_sb_jni.services_cls, g_sb_jni.svc_unbind, conn);
    (*env)->DeleteLocalRef(env, conn);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_unbind_service");
        return 0;
    }
    if (!ok) return 0;
    return sb_write_bool_reply(env, out, 1) ? 1 : -1;
}

static int am_on_unbind_finished(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                 const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_is_local_token) return 0;
    jobject token = sb_read_leading_binder(env, in, sp);
    if (!token) return 0;
    jboolean local = (*env)->CallStaticBooleanMethod(env, g_sb_jni.services_cls,
                                                     g_sb_jni.svc_is_local_token, token);
    (*env)->DeleteLocalRef(env, token);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_unbind_finished");
        return 0;
    }
    if (!local) return 0;
    return sb_write_optional_empty_ok(out);
}

SB_HIDDEN void sb_install_service_hooks(JNIEnv *env) {
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_startService"), am_on_start_service);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_stopService"), am_on_stop_service);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_stopServiceToken"), am_on_stop_service_token);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_bindService"), am_on_bind_service);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_bindServiceInstance"), am_on_bind_service);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_bindIsolatedService"), am_on_bind_service);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_unbindService"), am_on_unbind_service);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_unbindFinished"), am_on_unbind_finished);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder local service hooks");
}
