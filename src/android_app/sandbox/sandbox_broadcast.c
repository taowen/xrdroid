// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder hooks for IActivityManager broadcast & receiver transactions
// (registerReceiver*, broadcastIntent*, finishReceiver).
// Split out of sandbox_activity.c.

#include "sandbox_binder_internal.h"

#include <android/api-level.h>
#include <android/log.h>
#include <string.h>

#define AM_IFACE "android.app.IActivityManager"
#define AM_STUB  "android/app/IActivityManager$Stub"

static jint g_tx_broadcast_with_feature = -1;
static jint g_tx_broadcast_intent = -1;

static int am_on_register_receiver(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)out;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jstring caller_pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint after_pkg = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    if ((*env)->ExceptionCheck(env) || !caller_pkg || !sb_jstring_equals(env, caller_pkg, sb_guest_pkg())) {
        (*env)->ExceptionClear(env);
        if (caller_pkg) (*env)->DeleteLocalRef(env, caller_pkg);
        if (caller) (*env)->DeleteLocalRef(env, caller);
        sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }

    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, caller);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, jhost);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (android_get_device_api_level() >= 34 && in_size >= after_pkg + 4) {
            jint body_len = (jint)(in_size - after_pkg - 4);
            if (body_len > 0) {
                (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                       jin, after_pkg, body_len);
            }
            (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)(in_size - 4));
            jint flags = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
            // Android 14-16 requires RECEIVER_EXPORTED (0x2) or RECEIVER_NOT_EXPORTED (0x4).
            if ((flags & 6) == 0) flags |= 2;
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_int, flags);
        } else if (in_size > after_pkg) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                   jin, after_pkg, (jint)(in_size - after_pkg));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) sb_log_clear_exc(env, "am_on_register_receiver");
        sb_unwrap_parcel(env, jfwd, fwd_saved);
    }
    if (caller_pkg) (*env)->DeleteLocalRef(env, caller_pkg);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    sb_unwrap_parcel(env, jin, in_saved);
    return ok ? 2 : 0;
}

static int count_str_arrays_in_sig(const char *sig) {
    int count = 0;
    if (!sig) return 0;
    const char *needle = "[Ljava/lang/String;";
    size_t nlen = strlen(needle);
    const char *p = sig;
    while (*p && *p != ')') {
        if (strncmp(p, needle, nlen) == 0) {
            ++count;
            p += nlen;
        } else {
            ++p;
        }
    }
    return count;
}

static int am_on_broadcast_intent(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                  const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n;
    if (!g_sb_jni.intent_creator || !g_sb_jni.broadcasts_cls || !g_sb_jni.bc_dispatch_static) {
        return 0;
    }
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    int has_feature = ((jint)c == g_tx_broadcast_with_feature);
    jstring feature_id = has_feature
        ? (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string) : NULL;
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    jint after_intent = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    if ((*env)->ExceptionCheck(env) || !intent) {
        (*env)->ExceptionClear(env);
        if (feature_id) (*env)->DeleteLocalRef(env, feature_id);
        if (caller) (*env)->DeleteLocalRef(env, caller);
        if (intent) (*env)->DeleteLocalRef(env, intent);
        sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }

    jstring resolved_type = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject result_to = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jint result_code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jstring result_data = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject result_extras = g_sb_jni.bundle_creator
        ? (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object, g_sb_jni.bundle_creator)
        : NULL;
    jboolean ordered = JNI_FALSE;
    if (!(*env)->ExceptionCheck(env)) {
        const char *sig = sb_lookup_tx_sig(AM_IFACE, (int32_t)c);
        int n_arr = count_str_arrays_in_sig(sig);
        if (g_sb_jni.parcel_create_str_arr) {
            for (int i = 0; i < n_arr; ++i) {
                jobject arr = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_create_str_arr);
                if ((*env)->ExceptionCheck(env)) break;
                if (arr) (*env)->DeleteLocalRef(env, arr);
            }
        }
        if (!(*env)->ExceptionCheck(env) && n_arr > 0) {
            (void)(*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int); // appOp
            if (g_sb_jni.bundle_creator) {
                jobject b_opts = (*env)->CallObjectMethod(
                    env, jin, g_sb_jni.parcel_read_typed_object, g_sb_jni.bundle_creator);
                if (b_opts) (*env)->DeleteLocalRef(env, b_opts);
            }
            jint serialized = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
            if (!(*env)->ExceptionCheck(env)) ordered = serialized != 0 ? JNI_TRUE : JNI_FALSE;
        } else if (result_to != NULL) {
            ordered = JNI_TRUE;
        }
    }
    (*env)->ExceptionClear(env);
    if (resolved_type) (*env)->DeleteLocalRef(env, resolved_type);

    jboolean handled = (*env)->CallStaticBooleanMethod(
        env, g_sb_jni.broadcasts_cls, g_sb_jni.bc_dispatch_static,
        intent, result_to, result_code, result_data, result_extras, ordered);
    if (result_extras) (*env)->DeleteLocalRef(env, result_extras);
    if (result_data) (*env)->DeleteLocalRef(env, result_data);
    if (result_to) (*env)->DeleteLocalRef(env, result_to);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_broadcast_intent dispatch");
        handled = JNI_FALSE;
    }
    if (handled) {
        (*env)->DeleteLocalRef(env, intent);
        if (feature_id) (*env)->DeleteLocalRef(env, feature_id);
        if (caller) (*env)->DeleteLocalRef(env, caller);
        sb_unwrap_parcel(env, jin, in_saved);
        return sb_write_int_reply(out, 0) ? 1 : -1;
    }

    int rewritten = 0;
    if (g_sb_jni.intent_get_pkg && g_sb_jni.intent_set_pkg) {
        jstring ipkg = (jstring)(*env)->CallObjectMethod(env, intent, g_sb_jni.intent_get_pkg);
        if (!(*env)->ExceptionCheck(env) && ipkg && sb_jstring_equals(env, ipkg, sb_guest_pkg())) {
            jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
            if (jhost) {
                jobject ign = (*env)->CallObjectMethod(env, intent, g_sb_jni.intent_set_pkg, jhost);
                if (ign) (*env)->DeleteLocalRef(env, ign);
                (*env)->DeleteLocalRef(env, jhost);
            }
            if (!(*env)->ExceptionCheck(env)) {
                jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
                if (jfwd) {
                    (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, caller);
                    if (has_feature) {
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, feature_id);
                    }
                    (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, intent, (jint)0);
                    if (in_size > after_intent) {
                        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                               jin, after_intent, (jint)(in_size - after_intent));
                    }
                    rewritten = !(*env)->ExceptionCheck(env);
                    if (!rewritten) sb_log_clear_exc(env, "am_on_broadcast_intent rewrite");
                    sb_unwrap_parcel(env, jfwd, fwd_saved);
                }
            }
        }
        if (ipkg) (*env)->DeleteLocalRef(env, ipkg);
        (*env)->ExceptionClear(env);
    }

    (*env)->DeleteLocalRef(env, intent);
    if (feature_id) (*env)->DeleteLocalRef(env, feature_id);
    if (caller) (*env)->DeleteLocalRef(env, caller);
    sb_unwrap_parcel(env, jin, in_saved);
    return rewritten ? 2 : 0;
}

static int am_on_finish_receiver(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                 const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.broadcasts_cls || !g_sb_jni.bc_finish_receiver) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject who = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jint res_code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jstring res_data = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject res_extras = g_sb_jni.bundle_creator
        ? (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object, g_sb_jni.bundle_creator)
        : NULL;
    jint abort_bc = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    int ok_read = !(*env)->ExceptionCheck(env) && who != NULL;
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!ok_read) {
        if (res_extras) (*env)->DeleteLocalRef(env, res_extras);
        if (res_data) (*env)->DeleteLocalRef(env, res_data);
        if (who) (*env)->DeleteLocalRef(env, who);
        return 0;
    }
    jboolean handled = (*env)->CallStaticBooleanMethod(
        env, g_sb_jni.broadcasts_cls, g_sb_jni.bc_finish_receiver,
        who, res_code, res_data, res_extras, abort_bc != 0 ? JNI_TRUE : JNI_FALSE);
    if (res_extras) (*env)->DeleteLocalRef(env, res_extras);
    if (res_data) (*env)->DeleteLocalRef(env, res_data);
    (*env)->DeleteLocalRef(env, who);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "am_on_finish_receiver");
        return 0;
    }
    return handled ? sb_write_optional_empty_ok(out) : 0;
}

SB_HIDDEN void sb_install_broadcast_hooks(JNIEnv *env) {
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_registerReceiver"),
                         am_on_register_receiver);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_registerReceiverWithFeature"),
                         am_on_register_receiver);
    g_tx_broadcast_with_feature = sb_resolve_tx(env, AM_STUB, "TRANSACTION_broadcastIntentWithFeature");
    g_tx_broadcast_intent = sb_resolve_tx(env, AM_STUB, "TRANSACTION_broadcastIntent");
    sb_register_pre_hook(AM_IFACE, g_tx_broadcast_with_feature, am_on_broadcast_intent);
    sb_register_pre_hook(AM_IFACE, g_tx_broadcast_intent, am_on_broadcast_intent);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_finishReceiver"),
                         am_on_finish_receiver);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder broadcast hooks");
}
