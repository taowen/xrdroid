// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder hooks for in-process PendingIntent / IIntentSender registry
// on IActivityManager and IActivityTaskManager.

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <string.h>
#include <unistd.h>

#define AM_IFACE  "android.app.IActivityManager"
#define AM_STUB   "android/app/IActivityManager$Stub"
#define ATM_IFACE "android.app.IActivityTaskManager"
#define ATM_STUB  "android/app/IActivityTaskManager$Stub"

static jint g_tx_get_sender_with_feature = -1;
static jint g_tx_get_sender = -1;

static int pi_is_local_leading_sender(JNIEnv *env, const AParcel *in, int32_t sp) {
    if (!g_sb_jni.pending_cls || !g_sb_jni.pi_is_local_sender) return 0;
    jobject sender = sb_read_leading_binder(env, in, sp);
    if (!sender) return 0;
    jboolean local = (*env)->CallStaticBooleanMethod(
        env, g_sb_jni.pending_cls, g_sb_jni.pi_is_local_sender, sender);
    (*env)->DeleteLocalRef(env, sender);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return 0;
    }
    return local ? 1 : 0;
}

static int pi_dispatch_sender(JNIEnv *env, jobject target, jint send_code, jobject fill_in,
                              jobject fin_recv, jobject result_to, jstring result_who,
                              jint req_code, AParcel *out, const char *where) {
    int handled = 0;
    if (target && g_sb_jni.pending_cls && g_sb_jni.pi_is_local_sender && g_sb_jni.pi_send_sender) {
        jboolean local = (*env)->CallStaticBooleanMethod(
            env, g_sb_jni.pending_cls, g_sb_jni.pi_is_local_sender, target);
        if ((*env)->ExceptionCheck(env) || !local) {
            (*env)->ExceptionClear(env);
        } else {
            jint rc = (*env)->CallStaticIntMethod(
                env, g_sb_jni.pending_cls, g_sb_jni.pi_send_sender,
                target, send_code, fill_in, fin_recv, result_to, result_who, req_code);
            if ((*env)->ExceptionCheck(env)) {
                sb_log_clear_exc(env, where);
            } else if (rc != -999) {
                handled = sb_write_int_reply(out, rc) ? 1 : -1;
            }
        }
    }
    if (target) (*env)->DeleteLocalRef(env, target);
    if (fill_in) (*env)->DeleteLocalRef(env, fill_in);
    if (fin_recv) (*env)->DeleteLocalRef(env, fin_recv);
    if (result_to) (*env)->DeleteLocalRef(env, result_to);
    if (result_who) (*env)->DeleteLocalRef(env, result_who);
    return handled;
}

static int am_on_get_intent_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)fwd;
    if (!g_sb_jni.pending_cls || !g_sb_jni.pi_should_intercept || !g_sb_jni.pi_get_sender ||
        !g_sb_jni.intent_creator || !g_sb_jni.parcel_create_typed_arr ||
        !g_sb_jni.parcel_create_str_arr) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint type = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    int has_feature = ((jint)c == g_tx_get_sender_with_feature);
    jstring feature_id = has_feature
        ? (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string) : NULL;
    jobject token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jstring result_who = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint req_code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jobjectArray intents = (jobjectArray)(*env)->CallObjectMethod(
        env, jin, g_sb_jni.parcel_create_typed_arr, g_sb_jni.intent_creator);
    jobjectArray resolved = (jobjectArray)(*env)->CallObjectMethod(
        env, jin, g_sb_jni.parcel_create_str_arr);
    jint flags = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    int ok_read = !(*env)->ExceptionCheck(env) && pkg != NULL && intents != NULL;
    (*env)->ExceptionClear(env);
    if (feature_id) (*env)->DeleteLocalRef(env, feature_id);
    if (token) (*env)->DeleteLocalRef(env, token);
    if (result_who) (*env)->DeleteLocalRef(env, result_who);
    if (resolved) (*env)->DeleteLocalRef(env, resolved);
    sb_unwrap_parcel(env, jin, saved);
    if (!ok_read) {
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
        if (intents) (*env)->DeleteLocalRef(env, intents);
        return 0;
    }
    jboolean intercept = (*env)->CallStaticBooleanMethod(
        env, g_sb_jni.pending_cls, g_sb_jni.pi_should_intercept, type, pkg, intents);
    if ((*env)->ExceptionCheck(env) || !intercept) {
        (*env)->ExceptionClear(env);
        (*env)->DeleteLocalRef(env, pkg);
        (*env)->DeleteLocalRef(env, intents);
        return 0;
    }
    jobject sender = (*env)->CallStaticObjectMethod(
        env, g_sb_jni.pending_cls, g_sb_jni.pi_get_sender, type, pkg, req_code, intents, flags);
    (*env)->DeleteLocalRef(env, pkg);
    (*env)->DeleteLocalRef(env, intents);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_get_intent_sender");
        return 0;
    }
    int ok = sb_write_binder_reply(env, out, sender);
    if (sender) (*env)->DeleteLocalRef(env, sender);
    return ok ? 1 : -1;
}

static int am_on_cancel_intent_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                      const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.pending_cls || !g_sb_jni.pi_cancel_sender) return 0;
    jobject sender = sb_read_leading_binder(env, in, sp);
    if (!sender) return 0;
    jboolean handled = (*env)->CallStaticBooleanMethod(
        env, g_sb_jni.pending_cls, g_sb_jni.pi_cancel_sender, sender);
    (*env)->DeleteLocalRef(env, sender);
    (*env)->ExceptionClear(env);
    return handled ? (sb_write_empty_ok_reply(out) ? 1 : -1) : 0;
}

static int am_on_get_pkg_for_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!pi_is_local_leading_sender(env, in, sp)) return 0;
    return sb_write_string_reply(env, out, sb_guest_pkg()) ? 1 : -1;
}

static int am_on_get_uid_for_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!pi_is_local_leading_sender(env, in, sp)) return 0;
    return sb_write_int_reply(out, (int32_t)getuid()) ? 1 : -1;
}

static int am_on_get_info_for_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.pending_cls || !g_sb_jni.pi_get_info) return 0;
    jobject sender = sb_read_leading_binder(env, in, sp);
    if (!sender) return 0;
    jint encoded = (*env)->CallStaticIntMethod(
        env, g_sb_jni.pending_cls, g_sb_jni.pi_get_info, sender);
    (*env)->DeleteLocalRef(env, sender);
    if ((*env)->ExceptionCheck(env) || encoded < 0) {
        (*env)->ExceptionClear(env);
        return 0;
    }
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    int32_t immutable = encoded & 1;
    int32_t sender_type = encoded >> 1;
    const char *pkg = sb_guest_pkg();
    AParcel_setDataPosition(out, 0);
    int ok = AParcel_writeInt32(out, 0) == STATUS_OK &&
             AParcel_writeInt32(out, 1) == STATUS_OK &&
             AParcel_writeString(out, pkg, (int32_t)strlen(pkg)) == STATUS_OK &&
             AParcel_writeInt32(out, (int32_t)getuid()) == STATUS_OK &&
             AParcel_writeInt32(out, immutable) == STATUS_OK &&
             AParcel_writeInt32(out, sender_type) == STATUS_OK;
    AParcel_setDataPosition(out, 0);
    return ok ? 1 : -1;
}

static int am_on_send_intent_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject target = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject wl = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jint code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jobject fill_in = g_sb_jni.intent_creator
        ? (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                   g_sb_jni.intent_creator) : NULL;
    jstring resolved_type = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject fin_recv = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    (*env)->ExceptionClear(env);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    if (wl) (*env)->DeleteLocalRef(env, wl);
    if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);
    sb_unwrap_parcel(env, jin, saved);
    return pi_dispatch_sender(env, target, code, fill_in, fin_recv, NULL, NULL, (jint)-1,
                              out, "am_on_send_intent_sender");
}

static int atm_on_start_activity_intent_sender(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                               const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject target = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject wl = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jobject fill_in = g_sb_jni.intent_creator
        ? (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                   g_sb_jni.intent_creator) : NULL;
    jstring resolved_type = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject result_to = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jstring result_who = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint req_code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    (*env)->ExceptionClear(env);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    if (wl) (*env)->DeleteLocalRef(env, wl);
    if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);
    sb_unwrap_parcel(env, jin, saved);
    return pi_dispatch_sender(env, target, (jint)0, fill_in, NULL, result_to, result_who, req_code,
                              out, "atm_on_start_activity_intent_sender");
}

SB_HIDDEN void sb_install_pending_intent_hooks(JNIEnv *env) {
    sb_register_pre_hook(ATM_IFACE, sb_resolve_tx(env, ATM_STUB, "TRANSACTION_startActivityIntentSender"),
                         atm_on_start_activity_intent_sender);
    g_tx_get_sender_with_feature = sb_resolve_tx(env, AM_STUB, "TRANSACTION_getIntentSenderWithFeature");
    g_tx_get_sender = sb_resolve_tx(env, AM_STUB, "TRANSACTION_getIntentSender");
    sb_register_pre_hook(AM_IFACE, g_tx_get_sender_with_feature, am_on_get_intent_sender);
    sb_register_pre_hook(AM_IFACE, g_tx_get_sender, am_on_get_intent_sender);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_cancelIntentSender"),
                         am_on_cancel_intent_sender);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_getPackageForIntentSender"),
                         am_on_get_pkg_for_sender);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_getUidForIntentSender"),
                         am_on_get_uid_for_sender);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_getInfoForIntentSender"),
                         am_on_get_info_for_sender);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_sendIntentSender"),
                         am_on_send_intent_sender);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder PendingIntent hooks");
}
