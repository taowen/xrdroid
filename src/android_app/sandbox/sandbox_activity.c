// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder hooks for IActivityTaskManager, IActivityManager (activity
// launch, running processes, receivers, broadcasts), and IActivityClientController.
// Provider/observer hooks live in sandbox_provider.c; local service hooks live
// in sandbox_service.c; PendingIntent hooks live in sandbox_pending_intent.c.

#include "sandbox_binder_internal.h"

#include <android/api-level.h>
#include <android/log.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define AM_IFACE  "android.app.IActivityManager"
#define AM_STUB   "android/app/IActivityManager$Stub"
#define ATM_IFACE "android.app.IActivityTaskManager"
#define ATM_STUB  "android/app/IActivityTaskManager$Stub"
#define ACC_IFACE "android.app.IActivityClientController"
#define ACC_STUB  "android/app/IActivityClientController$Stub"

static jint g_tx_broadcast_with_feature = -1;
static jint g_tx_broadcast_intent = -1;

static jobject read_virtual_token(JNIEnv *env, const AParcel *in, int32_t sp) {
    jobject token = sb_read_leading_binder(env, in, sp);
    if (!token) return NULL;
    if (!sb_is_virtual_token(env, token)) {
        (*env)->DeleteLocalRef(env, token);
        return NULL;
    }
    return token;
}

static void rewrite_package_uri_on_intent(JNIEnv *env, jobject intent) {
    if (!intent || !g_sb_jni.intent_get_data_str || !g_sb_jni.intent_set_data || !g_sb_jni.uri_parse) return;
    jstring data = (jstring)(*env)->CallObjectMethod(env, intent, g_sb_jni.intent_get_data_str);
    if ((*env)->ExceptionCheck(env) || !data) { (*env)->ExceptionClear(env); return; }
    const char *utf = (*env)->GetStringUTFChars(env, data, NULL);
    if (utf && strncmp(utf, "package:", 8) == 0 && strcmp(utf + 8, sb_guest_pkg()) == 0) {
        char buf[300];
        snprintf(buf, sizeof(buf), "package:%s", sb_host_pkg());
        jstring jnew = (*env)->NewStringUTF(env, buf);
        if (jnew) {
            jobject uri = (*env)->CallStaticObjectMethod(env, g_sb_jni.uri_cls, g_sb_jni.uri_parse, jnew);
            if (!(*env)->ExceptionCheck(env) && uri) {
                jobject ign = (*env)->CallObjectMethod(env, intent, g_sb_jni.intent_set_data, uri);
                if (ign) (*env)->DeleteLocalRef(env, ign);
                (*env)->DeleteLocalRef(env, uri);
            }
            (*env)->DeleteLocalRef(env, jnew);
        }
    }
    if (utf) (*env)->ReleaseStringUTFChars(env, data, utf);
    (*env)->DeleteLocalRef(env, data);
    (*env)->ExceptionClear(env);
}

static int is_guest_intent(JNIEnv *env, jobject intent) {
    if (!intent || !g_sb_jni.intent_get_component) return 0;
    jobject cn = (*env)->CallObjectMethod(env, intent, g_sb_jni.intent_get_component);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); return 0; }
    if (cn) {
        jstring pkg = (jstring)(*env)->CallObjectMethod(env, cn, g_sb_jni.cn_get_pkg);
        int eq = pkg && sb_jstring_equals(env, pkg, sb_guest_pkg());
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
        (*env)->DeleteLocalRef(env, cn);
        return eq;
    }
    if (g_sb_jni.ps_resolve_intent) {
        jobject ri = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                    g_sb_jni.ps_resolve_intent, intent);
        if (!(*env)->ExceptionCheck(env) && ri) {
            (*env)->DeleteLocalRef(env, ri);
            return 1;
        }
        (*env)->ExceptionClear(env);
    }
    return 0;
}

static int handle_start_activity(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                                 const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)node; (void)code;
    if (!g_sb_jni.intent_creator) return 0;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);

    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jstring calling_pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    // Android 11+ has callingFeatureId right after callingPackage.
    jint pos_after_pkg = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    jstring feature_id = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint intent_pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    int has_feature = 1;
    if ((*env)->ExceptionCheck(env) || !intent) {
        (*env)->ExceptionClear(env);
        if (feature_id) { (*env)->DeleteLocalRef(env, feature_id); feature_id = NULL; }
        if (intent) { (*env)->DeleteLocalRef(env, intent); intent = NULL; }
        has_feature = 0;
        intent_pos = pos_after_pkg;
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, intent_pos);
        intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                          g_sb_jni.intent_creator);
    }
    if ((*env)->ExceptionCheck(env) || !intent) {
        (*env)->ExceptionClear(env);
        if (caller) (*env)->DeleteLocalRef(env, caller);
        if (calling_pkg) (*env)->DeleteLocalRef(env, calling_pkg);
        if (feature_id) (*env)->DeleteLocalRef(env, feature_id);
        sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }

    jint after_intent = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    jstring resolved_type = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobject result_to = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jstring result_who = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint req_code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jint after_req = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    (*env)->ExceptionClear(env);

    jstring action = g_sb_jni.intent_get_action
        ? (jstring)(*env)->CallObjectMethod(env, intent, g_sb_jni.intent_get_action) : NULL;
    (*env)->ExceptionClear(env);

    // 1) In-process permission request routing via StubActivity (handles both
    //    standard Android and PICO OS VR permission request actions).
    if (action && (sb_jstring_equals(env, action, "android.content.pm.action.REQUEST_PERMISSIONS")
                   || sb_jstring_equals(env, action, "android.content.pm.action.REQUEST_PERMISSIONS_VR"))
        && g_sb_jni.intent_get_str_array_extra && g_sb_jni.lc_request_permissions) {
        jstring key = (*env)->NewStringUTF(env, "android.content.pm.extra.REQUEST_PERMISSIONS");
        jobjectArray perms = key ? (jobjectArray)(*env)->CallObjectMethod(
            env, intent, g_sb_jni.intent_get_str_array_extra, key) : NULL;
        if (key) (*env)->DeleteLocalRef(env, key);
        (*env)->ExceptionClear(env);
        if (!perms) {
            jstring alt = (*env)->NewStringUTF(env, "android.content.pm.extra.REQUEST_PERMISSIONS_NAMES");
            perms = alt ? (jobjectArray)(*env)->CallObjectMethod(
                env, intent, g_sb_jni.intent_get_str_array_extra, alt) : NULL;
            if (alt) (*env)->DeleteLocalRef(env, alt);
            (*env)->ExceptionClear(env);
        }
        if (perms) {
            jint rc = (*env)->CallStaticIntMethod(env, g_sb_jni.lifecycle_cls,
                                                  g_sb_jni.lc_request_permissions,
                                                  perms, result_to, result_who, req_code);
            (*env)->ExceptionClear(env);
            (*env)->DeleteLocalRef(env, perms);
            if (rc >= 0) {
                sb_unwrap_parcel(env, jin, in_saved);
                return sb_write_int_reply(out, 0) ? 1 : -1;
            }
        }
    }

    // 2) In-process guest Activity launch via ClientTransaction / LaunchActivityItem.
    if (is_guest_intent(env, intent) && g_sb_jni.lc_launch_activity) {
        jint rc = (*env)->CallStaticIntMethod(env, g_sb_jni.lifecycle_cls,
                                              g_sb_jni.lc_launch_activity,
                                              intent, result_to, result_who, req_code);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "lc_launch_activity");
            rc = 0;
        }
        sb_unwrap_parcel(env, jin, in_saved);
        return sb_write_int_reply(out, rc) ? 1 : -1;
    }

    // 3) External Activity launch (e.g. 4XVR file manager / settings): rewrite
    //    callingPackage, package:<guestPkg> URI, and virtual resultTo token.
    int modified = 0;
    jstring out_pkg = calling_pkg;
    if (calling_pkg && sb_jstring_equals(env, calling_pkg, sb_guest_pkg())) {
        out_pkg = (*env)->NewStringUTF(env, sb_host_pkg());
        modified = 1;
    }
    rewrite_package_uri_on_intent(env, intent);
    jobject out_result_to = result_to;
    if (result_to && sb_is_virtual_token(env, result_to)) {
        jobject host_tok = sb_get_host_token();
        if (host_tok) {
            out_result_to = host_tok;
            modified = 1;
        }
    }
    int ok = 0;
    if (modified) {
        jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
        if (jfwd) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, caller);
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, out_pkg);
            if (has_feature) (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, feature_id);
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, intent, (jint)0);
            (void)after_intent;
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, resolved_type);
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, out_result_to);
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, result_who);
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_int, req_code);
            if (in_size > after_req) {
                (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                       jin, after_req, (jint)(in_size - after_req));
            }
            ok = !(*env)->ExceptionCheck(env);
            if (!ok) sb_log_clear_exc(env, "handle_start_activity external");
            sb_unwrap_parcel(env, jfwd, fwd_saved);
        }
    }
    if (out_pkg && out_pkg != calling_pkg) (*env)->DeleteLocalRef(env, out_pkg);
    sb_unwrap_parcel(env, jin, in_saved);
    return ok ? 2 : 0;
}

static int acc_on_finish_activity(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                  const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jint res_code = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jobject res_data = g_sb_jni.intent_creator
        ? (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object, g_sb_jni.intent_creator)
        : NULL;
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!token || !sb_is_virtual_token(env, token)) {
        if (token) (*env)->DeleteLocalRef(env, token);
        if (res_data) (*env)->DeleteLocalRef(env, res_data);
        return 0;
    }
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                  g_sb_jni.lc_finish_activity,
                                                  token, res_code, res_data);
    (*env)->DeleteLocalRef(env, token);
    if (res_data) (*env)->DeleteLocalRef(env, res_data);
    (*env)->ExceptionClear(env);
    return sb_write_int_reply(out, ok ? 1 : 0) ? 1 : -1;
}

static int acc_on_activity_destroyed(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls, g_sb_jni.lc_activity_destroyed, token);
    (*env)->DeleteLocalRef(env, token);
    (*env)->ExceptionClear(env);
    return sb_write_optional_empty_ok(out);
}

static int acc_on_activity_stopped(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls, g_sb_jni.lc_activity_stopped, token);
    (*env)->DeleteLocalRef(env, token);
    (*env)->ExceptionClear(env);
    return sb_write_optional_empty_ok(out);
}

static int acc_on_virtual_token_noop(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    (*env)->DeleteLocalRef(env, token);
    return sb_write_optional_empty_ok(out);
}

static int acc_on_get_package_for_token(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                        const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    (*env)->DeleteLocalRef(env, token);
    return sb_write_string_reply(env, out, sb_guest_pkg()) ? 1 : -1;
}

static int acc_on_get_launched_from_uid(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                        const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    (*env)->DeleteLocalRef(env, token);
    return sb_write_int_reply(out, (int32_t)getuid()) ? 1 : -1;
}

static int acc_on_get_calling_package(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                      const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.lc_calling_pkg) return 0;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    jstring pkg = (jstring)(*env)->CallStaticObjectMethod(env, g_sb_jni.lifecycle_cls,
                                                          g_sb_jni.lc_calling_pkg, token);
    (*env)->DeleteLocalRef(env, token);
    (*env)->ExceptionClear(env);
    int ok = 0;
    if (pkg) {
        const char *u = (*env)->GetStringUTFChars(env, pkg, NULL);
        ok = sb_write_string_reply(env, out, u);
        if (u) (*env)->ReleaseStringUTFChars(env, pkg, u);
        (*env)->DeleteLocalRef(env, pkg);
    } else {
        ok = sb_write_string_reply(env, out, NULL);
    }
    return ok ? 1 : -1;
}

static int acc_on_get_component_for_token(JNIEnv *env, const AParcel *in, int32_t sp,
                                          AParcel *out, jmethodID mid) {
    if (!mid) return 0;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    jobject cn = (*env)->CallStaticObjectMethod(env, g_sb_jni.lifecycle_cls, mid, token);
    (*env)->DeleteLocalRef(env, token);
    (*env)->ExceptionClear(env);
    int ok = sb_write_typed_reply(env, out, cn);
    if (cn) (*env)->DeleteLocalRef(env, cn);
    return ok ? 1 : -1;
}

static int acc_on_get_calling_activity(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                       const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return acc_on_get_component_for_token(env, in, sp, out, g_sb_jni.lc_calling_activity);
}

static int acc_on_get_activity_class(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return acc_on_get_component_for_token(env, in, sp, out, g_sb_jni.lc_activity_class);
}

static int acc_on_is_top_of_task(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                 const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.lc_is_top_token) return 0;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    jboolean top = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                   g_sb_jni.lc_is_top_token, token);
    (*env)->DeleteLocalRef(env, token);
    (*env)->ExceptionClear(env);
    return sb_write_bool_reply(env, out, top ? 1 : 0) ? 1 : -1;
}

static int acc_on_get_task_for_activity(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                        const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jboolean only_root = (*env)->CallBooleanMethod(env, jin, g_sb_jni.parcel_read_bool);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, in_saved);
    if (!token || !sb_is_virtual_token(env, token)) {
        if (token) (*env)->DeleteLocalRef(env, token);
        return 0;
    }
    if (only_root && g_sb_jni.lc_is_root_token) {
        jboolean is_root = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                           g_sb_jni.lc_is_root_token, token);
        (*env)->ExceptionClear(env);
        if (!is_root) {
            (*env)->DeleteLocalRef(env, token);
            return sb_write_int_reply(out, -1) ? 1 : -1;
        }
    }
    (*env)->DeleteLocalRef(env, token);
    jobject host_tok = sb_get_host_token();
    if (!host_tok) return sb_write_int_reply(out, 1) ? 1 : -1;
    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, host_tok);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_bool, JNI_FALSE);
        ok = !(*env)->ExceptionCheck(env);
        (*env)->ExceptionClear(env);
        sb_unwrap_parcel(env, jfwd, fwd_saved);
    }
    return ok ? 2 : 0;
}

static int acc_on_finish_affinity(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                  const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.lc_finish_affinity) return 0;
    jobject token = read_virtual_token(env, in, sp);
    if (!token) return 0;
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                  g_sb_jni.lc_finish_affinity, token);
    (*env)->DeleteLocalRef(env, token);
    (*env)->ExceptionClear(env);
    return sb_write_bool_reply(env, out, ok ? 1 : 0) ? 1 : -1;
}

static int handle_start_activities(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)node; (void)code; (void)fwd;
    if (!g_sb_jni.intent_creator || !g_sb_jni.lc_launch_activity ||
        !g_sb_jni.parcel_create_typed_arr) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jstring calling_pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint pos_after_pkg = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    jstring feature_id = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jobjectArray intents = (jobjectArray)(*env)->CallObjectMethod(
        env, jin, g_sb_jni.parcel_create_typed_arr, g_sb_jni.intent_creator);
    if ((*env)->ExceptionCheck(env) || !intents) {
        (*env)->ExceptionClear(env);
        if (intents) (*env)->DeleteLocalRef(env, intents);
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, pos_after_pkg);
        intents = (jobjectArray)(*env)->CallObjectMethod(
            env, jin, g_sb_jni.parcel_create_typed_arr, g_sb_jni.intent_creator);
    }
    if (caller) (*env)->DeleteLocalRef(env, caller);
    if (calling_pkg) (*env)->DeleteLocalRef(env, calling_pkg);
    if (feature_id) (*env)->DeleteLocalRef(env, feature_id);
    if ((*env)->ExceptionCheck(env) || !intents) {
        (*env)->ExceptionClear(env);
        if (intents) (*env)->DeleteLocalRef(env, intents);
        sb_unwrap_parcel(env, jin, saved);
        return 0;
    }
    sb_unwrap_parcel(env, jin, saved);

    jsize len = (*env)->GetArrayLength(env, intents);
    int any_guest = 0;
    for (jsize i = 0; i < len; ++i) {
        jobject it = (*env)->GetObjectArrayElement(env, intents, i);
        if (it && is_guest_intent(env, it)) any_guest = 1;
        if (it) (*env)->DeleteLocalRef(env, it);
        if (any_guest) break;
    }
    if (!any_guest) {
        (*env)->DeleteLocalRef(env, intents);
        return 0;
    }
    for (jsize i = 0; i < len; ++i) {
        jobject it = (*env)->GetObjectArrayElement(env, intents, i);
        if (it) {
            (void)(*env)->CallStaticIntMethod(env, g_sb_jni.lifecycle_cls,
                                              g_sb_jni.lc_launch_activity,
                                              it, NULL, NULL, (jint)-1);
            if ((*env)->ExceptionCheck(env)) sb_log_clear_exc(env, "handle_start_activities");
            (*env)->DeleteLocalRef(env, it);
        }
    }
    (*env)->DeleteLocalRef(env, intents);
    return sb_write_int_reply(out, 0) ? 1 : -1;
}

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

static int am_on_broadcast_intent(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                  const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n;
    if (!g_sb_jni.intent_creator || !g_sb_jni.ps_dispatch_static_bc) return 0;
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

    jboolean handled = (*env)->CallStaticBooleanMethod(env, g_sb_jni.pkg_store_cls,
                                                       g_sb_jni.ps_dispatch_static_bc, intent);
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

static int am_post_running_processes(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp,
                                     const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c; (void)in; (void)sp;
    if (!sb_guest_pkg()[0]) return 0;
    jlong saved = 0;
    jobject jrep = sb_wrap_parcel(env, remote_reply, &saved);
    if (!jrep) return 0;
    (*env)->CallVoidMethod(env, jrep, g_sb_jni.parcel_set_data_pos, (jint)0);
    jint ex = (*env)->CallIntMethod(env, jrep, g_sb_jni.parcel_read_int);
    if ((*env)->ExceptionCheck(env) || ex != 0) {
        (*env)->ExceptionClear(env);
        sb_unwrap_parcel(env, jrep, saved);
        return 0;
    }
    jclass rpi_cls = (*env)->FindClass(env, "android/app/ActivityManager$RunningAppProcessInfo");
    jmethodID read_list = (*env)->GetMethodID(env, g_sb_jni.parcel_cls, "createTypedArrayList",
                                              "(Landroid/os/Parcelable$Creator;)Ljava/util/ArrayList;");
    jmethodID write_list = (*env)->GetMethodID(env, g_sb_jni.parcel_cls, "writeTypedList",
                                               "(Ljava/util/List;)V");
    jfieldID creator_fid = rpi_cls ? (*env)->GetStaticFieldID(env, rpi_cls, "CREATOR", "Landroid/os/Parcelable$Creator;") : NULL;
    jobject creator = creator_fid ? (*env)->GetStaticObjectField(env, rpi_cls, creator_fid) : NULL;
    int handled = 0;
    if (creator && read_list && write_list) {
        jobject list = (*env)->CallObjectMethod(env, jrep, read_list, creator);
        if (!(*env)->ExceptionCheck(env) && list) {
            jclass list_cls = (*env)->GetObjectClass(env, list);
            jmethodID sz_m = (*env)->GetMethodID(env, list_cls, "size", "()I");
            jmethodID get_m = (*env)->GetMethodID(env, list_cls, "get", "(I)Ljava/lang/Object;");
            jfieldID pname_f = (*env)->GetFieldID(env, rpi_cls, "processName", "Ljava/lang/String;");
            jfieldID pkglist_f = (*env)->GetFieldID(env, rpi_cls, "pkgList", "[Ljava/lang/String;");
            jfieldID pid_f = (*env)->GetFieldID(env, rpi_cls, "pid", "I");
            jint count = (*env)->CallIntMethod(env, list, sz_m);
            jint self_pid = (jint)getpid();
            char stub_name[300];
            snprintf(stub_name, sizeof(stub_name), "%s:stub1", sb_host_pkg());
            int modified = 0;
            for (jint i = 0; i < count; ++i) {
                jobject info = (*env)->CallObjectMethod(env, list, get_m, i);
                if (!info) continue;
                jstring pn = (jstring)(*env)->GetObjectField(env, info, pname_f);
                jint info_pid = pid_f ? (*env)->GetIntField(env, info, pid_f) : -1;
                if ((info_pid == self_pid) || (pn && sb_jstring_equals(env, pn, stub_name))) {
                    jstring gp = (*env)->NewStringUTF(env, sb_guest_pkg());
                    (*env)->SetObjectField(env, info, pname_f, gp);
                    jclass str_cls = (*env)->FindClass(env, "java/lang/String");
                    jobjectArray arr = (*env)->NewObjectArray(env, 1, str_cls, gp);
                    if (arr) {
                        (*env)->SetObjectField(env, info, pkglist_f, arr);
                        (*env)->DeleteLocalRef(env, arr);
                    }
                    if (str_cls) (*env)->DeleteLocalRef(env, str_cls);
                    if (gp) (*env)->DeleteLocalRef(env, gp);
                    modified = 1;
                }
                if (pn) (*env)->DeleteLocalRef(env, pn);
                (*env)->DeleteLocalRef(env, info);
            }
            if (modified) {
                jlong out_saved = 0;
                AParcel_setDataPosition(out, 0);
                jobject jout = sb_wrap_parcel(env, out, &out_saved);
                if (jout) {
                    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
                    (*env)->CallVoidMethod(env, jout, write_list, list);
                    handled = !(*env)->ExceptionCheck(env);
                    sb_unwrap_parcel(env, jout, out_saved);
                    AParcel_setDataPosition(out, 0);
                }
            }
            (*env)->DeleteLocalRef(env, list_cls);
            (*env)->DeleteLocalRef(env, list);
        }
    }
    if (creator) (*env)->DeleteLocalRef(env, creator);
    if (rpi_cls) (*env)->DeleteLocalRef(env, rpi_cls);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jrep, saved);
    return handled;
}

SB_HIDDEN void sb_install_activity_hooks(JNIEnv *env) {
    sb_register_pre_hook(ATM_IFACE, sb_resolve_tx(env, ATM_STUB, "TRANSACTION_startActivity"), handle_start_activity);
    sb_register_pre_hook(ATM_IFACE, sb_resolve_tx(env, ATM_STUB, "TRANSACTION_startActivityAsUser"), handle_start_activity);
    sb_register_pre_hook(ATM_IFACE, sb_resolve_tx(env, ATM_STUB, "TRANSACTION_startActivities"), handle_start_activities);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_startActivity"), handle_start_activity);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_startActivityAsUser"), handle_start_activity);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_startActivities"), handle_start_activities);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_registerReceiver"), am_on_register_receiver);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_registerReceiverWithFeature"), am_on_register_receiver);
    g_tx_broadcast_with_feature = sb_resolve_tx(env, AM_STUB, "TRANSACTION_broadcastIntentWithFeature");
    g_tx_broadcast_intent = sb_resolve_tx(env, AM_STUB, "TRANSACTION_broadcastIntent");
    sb_register_pre_hook(AM_IFACE, g_tx_broadcast_with_feature, am_on_broadcast_intent);
    sb_register_pre_hook(AM_IFACE, g_tx_broadcast_intent, am_on_broadcast_intent);
    sb_register_post_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_getRunningAppProcesses"), am_post_running_processes);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_finishActivity"), acc_on_finish_activity);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_finishActivityAffinity"), acc_on_finish_affinity);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityDestroyed"), acc_on_activity_destroyed);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityStopped"), acc_on_activity_stopped);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityPaused"), acc_on_virtual_token_noop);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityResumed"), acc_on_virtual_token_noop);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityTopResumedStateLost"), acc_on_virtual_token_noop);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getPackageForToken"), acc_on_get_package_for_token);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getLaunchedFromPackage"), acc_on_get_package_for_token);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getLaunchedFromUid"), acc_on_get_launched_from_uid);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getCallingPackage"), acc_on_get_calling_package);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getCallingActivity"), acc_on_get_calling_activity);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getActivityClassForToken"), acc_on_get_activity_class);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_isTopOfTask"), acc_on_is_top_of_task);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getTaskForActivity"), acc_on_get_task_for_activity);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder ATM/AM/ACC hooks");
}
