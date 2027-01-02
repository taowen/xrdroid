// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder pre-hooks routing local guest Services through SandboxServices.
// Split out of sandbox_activity.c.

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <string.h>

#define AM_IFACE "android.app.IActivityManager"
#define AM_STUB  "android/app/IActivityManager$Stub"

static jint g_tx_bind_service = -1;
static jint g_tx_bind_instance = -1;
static jint g_tx_bind_isolated = -1;
static jint g_tx_update_group = -1;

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

static int bind_flags_is_64bit(int32_t tx_code) {
    const char *sig = sb_lookup_tx_sig(AM_IFACE, tx_code);
    return sig != NULL && strstr(sig, "Landroid/os/IBinder;J") != NULL;
}

static int am_on_bind_service(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                              const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)fwd;
    if (!g_sb_jni.services_cls || !g_sb_jni.svc_bind || !g_sb_jni.intent_creator) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    jstring resolved_type = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject conn = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    int ok_read = !(*env)->ExceptionCheck(env) && intent != NULL;
    (*env)->ExceptionClear(env);
    if (!ok_read) {
        if (caller) (*env)->DeleteLocalRef(env, caller);
        if (token) (*env)->DeleteLocalRef(env, token);
        if (intent) (*env)->DeleteLocalRef(env, intent);
        if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);
        if (conn) (*env)->DeleteLocalRef(env, conn);
        sb_unwrap_parcel(env, jin, saved);
        return 0;
    }

    jint rc = (*env)->CallStaticIntMethod(env, g_sb_jni.services_cls, g_sb_jni.svc_bind, intent, conn);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_bind_service");
        rc = 0;
    }
    if (rc > 0) {
        if (caller) (*env)->DeleteLocalRef(env, caller);
        if (token) (*env)->DeleteLocalRef(env, token);
        (*env)->DeleteLocalRef(env, intent);
        if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);
        if (conn) (*env)->DeleteLocalRef(env, conn);
        sb_unwrap_parcel(env, jin, saved);
        return sb_write_int_reply(out, 1) ? 1 : -1;
    }

    // Remote / isolated guest service: route to StubService$S1..S8 (:svc1..:svc8)
    // and downgrade bindIsolatedService / bindServiceInstance to bindService.
    int handled = 0;
    if (g_sb_jni.svc_prepare_remote_bind && g_tx_bind_service > 0) {
        int in_64 = bind_flags_is_64bit((int32_t)c);
        jlong bind_flags = in_64
            ? (*env)->CallLongMethod(env, jin, g_sb_jni.parcel_read_long)
            : (jlong)(*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        int has_instance = ((jint)c == g_tx_bind_isolated || (jint)c == g_tx_bind_instance);
        jstring instance_name = has_instance
            ? (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string)
            : NULL;
        jstring calling_pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
        jint user_id = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        jint tail_pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
        int ok_tail = !(*env)->ExceptionCheck(env);
        (*env)->ExceptionClear(env);

        if (ok_tail) {
            jobjectArray pair = (jobjectArray)(*env)->CallStaticObjectMethod(
                env, g_sb_jni.services_cls, g_sb_jni.svc_prepare_remote_bind,
                intent, conn, instance_name);
            if ((*env)->ExceptionCheck(env)) {
                sb_log_clear_exc(env, "svc_prepare_remote_bind");
                pair = NULL;
            }
            if (pair && (*env)->GetArrayLength(env, pair) >= 2) {
                jobject stub_intent = (*env)->GetObjectArrayElement(env, pair, 0);
                jobject wrapped_conn = (*env)->GetObjectArrayElement(env, pair, 1);
                AParcel *call_fwd = NULL;
                if (stub_intent && AIBinder_prepareTransaction(n->remote, &call_fwd) == STATUS_OK && call_fwd) {
                    jlong fwd_saved = 0;
                    jobject jfwd = sb_wrap_parcel(env, call_fwd, &fwd_saved);
                    int ok_write = 0;
                    if (jfwd) {
                        jobject out_token = token;
                        jobject host_tok = NULL;
                        if (token && sb_is_virtual_token(env, token)) {
                            host_tok = sb_get_host_token(env, token);
                            if (host_tok) out_token = host_tok;
                        }
                        jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
                        // Clear Context.BIND_EXTERNAL_SERVICE (0x80000000) when binding our own stub.
                        jlong masked_flags = bind_flags & ~((jlong)0x80000000LL);
                        int out_64 = bind_flags_is_64bit((int32_t)g_tx_bind_service);
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, caller);
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, out_token);
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, stub_intent, (jint)0);
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, resolved_type);
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder,
                                               wrapped_conn ? wrapped_conn : conn);
                        if (out_64) {
                            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_long, masked_flags);
                        } else {
                            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_int, (jint)masked_flags);
                        }
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, jhost);
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_int, user_id);
                        if (in_size > tail_pos) {
                            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                                   jin, tail_pos, (jint)(in_size - tail_pos));
                        }
                        ok_write = !(*env)->ExceptionCheck(env);
                        if (!ok_write) sb_log_clear_exc(env, "am_on_bind_service remote write");
                        if (jhost) (*env)->DeleteLocalRef(env, jhost);
                        if (host_tok) (*env)->DeleteLocalRef(env, host_tok);
                        sb_unwrap_parcel(env, jfwd, fwd_saved);
                    }
                    if (ok_write) {
                        binder_status_t trc = sb_transact_and_copy(
                            env, n->iface_desc, n->remote,
                            (transaction_code_t)g_tx_bind_service, &call_fwd, out);
                        handled = (trc == STATUS_OK) ? 1 : (int)trc;
                    } else {
                        AParcel_delete(call_fwd);
                    }
                }
                if (stub_intent) (*env)->DeleteLocalRef(env, stub_intent);
                if (wrapped_conn) (*env)->DeleteLocalRef(env, wrapped_conn);
            }
            if (pair) (*env)->DeleteLocalRef(env, pair);
        }
        if (instance_name) (*env)->DeleteLocalRef(env, instance_name);
        if (calling_pkg) (*env)->DeleteLocalRef(env, calling_pkg);
    }

    if (caller) (*env)->DeleteLocalRef(env, caller);
    if (token) (*env)->DeleteLocalRef(env, token);
    (*env)->DeleteLocalRef(env, intent);
    if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);
    if (conn) (*env)->DeleteLocalRef(env, conn);
    sb_unwrap_parcel(env, jin, saved);
    return handled;
}

static int am_on_service_connection(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n;
    const int unbind = (jint)c != g_tx_update_group;
    if (!g_sb_jni.services_cls) return 0;
    int32_t tail = sp;
    jobject conn = sb_read_binder_prefix(env, in, sp, &tail);
    if (!conn) return 0;
    jboolean ok = unbind && g_sb_jni.svc_unbind &&
        (*env)->CallStaticBooleanMethod(env, g_sb_jni.services_cls, g_sb_jni.svc_unbind, conn);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_unbind_service");
        (*env)->DeleteLocalRef(env, conn);
        return 0;
    }
    if (ok) {
        (*env)->DeleteLocalRef(env, conn);
        return sb_write_bool_reply(env, out, 1) ? 1 : -1;
    }
    if (g_sb_jni.svc_remote_connection) {
        jobject wrapped = (*env)->CallStaticObjectMethod(
            env, g_sb_jni.services_cls, g_sb_jni.svc_remote_connection, conn, (jboolean)unbind);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "svc_remote_connection");
            wrapped = NULL;
        }
        if (wrapped) {
            jlong fwd_saved = 0;
            jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
            int w_ok = 0;
            if (jfwd) {
                (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, wrapped);
                w_ok = !(*env)->ExceptionCheck(env);
                if (!w_ok) sb_log_clear_exc(env, "am_on_service_connection remote");
                sb_unwrap_parcel(env, jfwd, fwd_saved);
            }
            (*env)->DeleteLocalRef(env, wrapped);
            (*env)->DeleteLocalRef(env, conn);
            // Preserve the group and importance arguments after IServiceConnection.
            return w_ok && sb_copy_tail(env, in, tail, fwd) ? 2 : -1;
        }
    }
    (*env)->DeleteLocalRef(env, conn);
    return 0;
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
    g_tx_bind_service = sb_resolve_tx(env, AM_STUB, "TRANSACTION_bindService");
    g_tx_bind_instance = sb_resolve_tx(env, AM_STUB, "TRANSACTION_bindServiceInstance");
    g_tx_bind_isolated = sb_resolve_tx(env, AM_STUB, "TRANSACTION_bindIsolatedService");
    sb_register_pre_hook(AM_IFACE, g_tx_bind_service, am_on_bind_service);
    sb_register_pre_hook(AM_IFACE, g_tx_bind_instance, am_on_bind_service);
    sb_register_pre_hook(AM_IFACE, g_tx_bind_isolated, am_on_bind_service);
    g_tx_update_group = sb_resolve_tx(env, AM_STUB, "TRANSACTION_updateServiceGroup");
    sb_register_pre_hook(AM_IFACE, g_tx_update_group, am_on_service_connection);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_unbindService"), am_on_service_connection);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_unbindFinished"), am_on_unbind_finished);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder local service hooks");
}
