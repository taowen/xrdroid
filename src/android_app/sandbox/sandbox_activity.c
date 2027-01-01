// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder hooks for IActivityTaskManager, IActivityManager, and
// IActivityClientController.
// Ported from sanbuff-cpp vdesk_activity_start.c, vdesk_activity_client.c,
// vdesk_am_replies.c, and vdesk_compat_settings.c.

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

// Authority of a gate provider request captured by am_on_get_content_provider
// on the same thread and consumed by am_post_get_content_provider.
static _Thread_local char tls_gate_authority[256];
static jint g_tx_get_content_provider = -1;
static jint g_tx_get_content_provider_external = -1;

static int capture_gate_authority(JNIEnv *env, jstring s) {
    if (!s) return 0;
    const char *u = (*env)->GetStringUTFChars(env, s, NULL);
    if (!u) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return 0;
    }
    int gate = sb_is_gate_authority(u);
    if (gate) {
        strncpy(tls_gate_authority, u, sizeof(tls_gate_authority) - 1);
        tls_gate_authority[sizeof(tls_gate_authority) - 1] = '\0';
    }
    (*env)->ReleaseStringUTFChars(env, s, u);
    return gate;
}

static int am_on_get_content_provider(JNIEnv *env, SbBinderNode *n, transaction_code_t code,
                                      const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)fwd; (void)out;
    tls_gate_authority[0] = '\0';
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    if ((jint)code == g_tx_get_content_provider_external) {
        jstring name = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        } else if (name) {
            (void)capture_gate_authority(env, name);
        }
        if (name) (*env)->DeleteLocalRef(env, name);
    } else {
        jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
        if (caller) (*env)->DeleteLocalRef(env, caller);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        } else {
            // callingPackage, [callingFeatureId], authority (version-dependent
            // layout): scan the leading strings for a gate authority.
            for (int i = 0; i < 3; ++i) {
                jstring s = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
                if ((*env)->ExceptionCheck(env)) {
                    (*env)->ExceptionClear(env);
                    break;
                }
                if (!s) continue;
                int hit = capture_gate_authority(env, s);
                (*env)->DeleteLocalRef(env, s);
                if (hit) break;
            }
        }
    }
    sb_unwrap_parcel(env, jin, saved);
    AParcel_setDataPosition(in, sp);
    return 0;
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

    // 2) In-process guest Activity launch via ClientTransaction / LaunchActivityItem!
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
    if (!token || !sb_is_virtual_token(env, token)) return 0;
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                  g_sb_jni.lc_finish_activity,
                                                  token, res_code, res_data);
    (*env)->ExceptionClear(env);
    return sb_write_int_reply(out, ok ? 1 : 0) ? 1 : -1;
}

static jobject read_leading_token(JNIEnv *env, const AParcel *in, int32_t sp) {
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return NULL;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject token = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    AParcel_setDataPosition(in, sp);
    return token;
}

static int write_optional_empty_ok(AParcel *out) {
    if (out && sb_aparcel_native_ptr(out)) {
        return sb_write_empty_ok_reply(out) ? 1 : -1;
    }
    return 1;
}

static int acc_on_activity_destroyed(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_leading_token(env, in, sp);
    if (!token || !sb_is_virtual_token(env, token)) return 0;
    (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls, g_sb_jni.lc_activity_destroyed, token);
    (*env)->ExceptionClear(env);
    return write_optional_empty_ok(out);
}

static int acc_on_activity_stopped(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_leading_token(env, in, sp);
    if (!token || !sb_is_virtual_token(env, token)) return 0;
    (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls, g_sb_jni.lc_activity_stopped, token);
    (*env)->ExceptionClear(env);
    return write_optional_empty_ok(out);
}

static int acc_on_virtual_token_noop(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_leading_token(env, in, sp);
    if (!token || !sb_is_virtual_token(env, token)) return 0;
    return write_optional_empty_ok(out);
}

static int acc_on_get_package_for_token(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                        const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jobject token = read_leading_token(env, in, sp);
    if (!token || !sb_is_virtual_token(env, token)) return 0;
    return sb_write_string_reply(env, out, sb_guest_pkg()) ? 1 : -1;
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

static int am_on_publish_providers(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)env; (void)n; (void)c; (void)in; (void)sp; (void)fwd;
    return sb_write_empty_ok_reply(out) ? 1 : -1;
}

// refContentProvider / unstableProviderDied carry the system server's provider
// connection binder as their first argument. Synthetic holders (the virtual
// vip_status provider) have no system-side connection, so a null connection is
// acknowledged locally instead of reaching ActivityManagerService, where it
// would throw "connection is null" back into the guest.
static int am_on_null_provider_connection(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                          const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    int is_null = 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject conn = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
    } else {
        is_null = (conn == NULL);
    }
    if (conn) (*env)->DeleteLocalRef(env, conn);
    sb_unwrap_parcel(env, jin, saved);
    if (!is_null) return 0;
    return sb_write_bool_reply(env, out, 1) ? 1 : -1;
}

// Replaces holder.provider with a binder-proxied IContentProvider so the
// guest's provider calls flow through the sandbox binder hook. Returns 1 on
// success.
static int wrap_holder_provider(JNIEnv *env, jobject holder) {
    jobject cp = (*env)->GetObjectField(env, holder, g_sb_jni.cp_holder_provider);
    if (!cp) return 0;
    int wrapped = 0;
    jclass iface_cls = (*env)->FindClass(env, "android/content/IContentProvider");
    jmethodID as_binder = iface_cls
        ? (*env)->GetMethodID(env, iface_cls, "asBinder", "()Landroid/os/IBinder;") : NULL;
    jobject raw_b = as_binder ? (*env)->CallObjectMethod(env, cp, as_binder) : NULL;
    if (!(*env)->ExceptionCheck(env) && raw_b) {
        jobject proxy_b = (*env)->CallStaticObjectMethod(
            env, g_sb_jni.binder_bridge_cls, g_sb_jni.bb_wrap_provider, raw_b, NULL);
        if (!(*env)->ExceptionCheck(env) && proxy_b) {
            jclass native_cls = (*env)->FindClass(env, "android/content/ContentProviderNative");
            jmethodID as_iface = native_cls
                ? (*env)->GetStaticMethodID(env, native_cls, "asInterface",
                                            "(Landroid/os/IBinder;)Landroid/content/IContentProvider;")
                : NULL;
            jobject wrapped_cp = as_iface
                ? (*env)->CallStaticObjectMethod(env, native_cls, as_iface, proxy_b)
                : NULL;
            if (!(*env)->ExceptionCheck(env) && wrapped_cp) {
                (*env)->SetObjectField(env, holder, g_sb_jni.cp_holder_provider, wrapped_cp);
                (*env)->DeleteLocalRef(env, wrapped_cp);
                wrapped = 1;
            }
            if (native_cls) (*env)->DeleteLocalRef(env, native_cls);
            (*env)->DeleteLocalRef(env, proxy_b);
        }
        (*env)->DeleteLocalRef(env, raw_b);
    }
    if (iface_cls) (*env)->DeleteLocalRef(env, iface_cls);
    (*env)->DeleteLocalRef(env, cp);
    (*env)->ExceptionClear(env);
    return wrapped;
}

static int am_post_get_content_provider(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                        const AParcel *in, int32_t sp,
                                        const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c; (void)in; (void)sp;
    char gate_authority[sizeof(tls_gate_authority)];
    memcpy(gate_authority, tls_gate_authority, sizeof(gate_authority));
    tls_gate_authority[0] = '\0';

    int handled = 0;
    int need_gate = 0;
    jlong saved = 0;
    jobject jrep = sb_wrap_parcel(env, remote_reply, &saved);
    if (!jrep) {
        need_gate = 1;
    } else {
        (*env)->CallVoidMethod(env, jrep, g_sb_jni.parcel_set_data_pos, (jint)0);
        jint ex = (*env)->CallIntMethod(env, jrep, g_sb_jni.parcel_read_int);
        if ((*env)->ExceptionCheck(env) || ex != 0) {
            (*env)->ExceptionClear(env);
            need_gate = 1;
        } else if (!g_sb_jni.cp_holder_creator || !g_sb_jni.cp_holder_provider ||
                   !g_sb_jni.bb_wrap_provider) {
            need_gate = gate_authority[0] != '\0';
        } else {
            jobject holder = (*env)->CallObjectMethod(env, jrep, g_sb_jni.parcel_read_typed_object,
                                                      g_sb_jni.cp_holder_creator);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                need_gate = 1;
            } else if (!holder) {
                need_gate = 1;
            } else {
                if (wrap_holder_provider(env, holder))
                    handled = sb_write_typed_reply(env, out, holder);
                else
                    need_gate = gate_authority[0] != '\0';
                (*env)->DeleteLocalRef(env, holder);
            }
        }
        sb_unwrap_parcel(env, jrep, saved);
    }
    if (!handled && need_gate && gate_authority[0]) {
        // VR companion-app gate (Photon / Pistol Whip repacks): the guest needs
        // pipi's vip_status provider before it will start. A real installed
        // companion provider resolves through the system and keeps its own
        // data; this only fills in when the lookup failed.
        jobject gate_holder = sb_gate_provider_holder(env, gate_authority);
        if (gate_holder) {
            handled = sb_write_typed_reply(env, out, gate_holder) ? 1 : 0;
            (*env)->DeleteLocalRef(env, gate_holder);
        }
    }
    (*env)->ExceptionClear(env);
    return handled;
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
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_startActivity"), handle_start_activity);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_startActivityAsUser"), handle_start_activity);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_registerReceiver"), am_on_register_receiver);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_registerReceiverWithFeature"), am_on_register_receiver);
    sb_register_pre_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_publishContentProviders"), am_on_publish_providers);
    g_tx_get_content_provider = sb_resolve_tx(env, AM_STUB, "TRANSACTION_getContentProvider");
    g_tx_get_content_provider_external = sb_resolve_tx(env, AM_STUB, "TRANSACTION_getContentProviderExternal");
    sb_register_pre_hook(AM_IFACE, g_tx_get_content_provider, am_on_get_content_provider);
    sb_register_pre_hook(AM_IFACE, g_tx_get_content_provider_external, am_on_get_content_provider);
    sb_register_post_hook(AM_IFACE, g_tx_get_content_provider, am_post_get_content_provider);
    sb_register_post_hook(AM_IFACE, g_tx_get_content_provider_external, am_post_get_content_provider);
    jint tx_ref_content_provider = sb_resolve_tx(env, AM_STUB, "TRANSACTION_refContentProvider");
    if (tx_ref_content_provider >= 0)
        sb_register_pre_hook(AM_IFACE, tx_ref_content_provider, am_on_null_provider_connection);
    jint tx_unstable_provider_died = sb_resolve_tx(env, AM_STUB, "TRANSACTION_unstableProviderDied");
    if (tx_unstable_provider_died >= 0)
        sb_register_pre_hook(AM_IFACE, tx_unstable_provider_died, am_on_null_provider_connection);
    sb_register_post_hook(AM_IFACE, sb_resolve_tx(env, AM_STUB, "TRANSACTION_getRunningAppProcesses"), am_post_running_processes);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_finishActivity"), acc_on_finish_activity);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityDestroyed"), acc_on_activity_destroyed);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityStopped"), acc_on_activity_stopped);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityPaused"), acc_on_virtual_token_noop);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityResumed"), acc_on_virtual_token_noop);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_activityTopResumedStateLost"), acc_on_virtual_token_noop);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getPackageForToken"), acc_on_get_package_for_token);
    sb_register_pre_hook(ACC_IFACE, sb_resolve_tx(env, ACC_STUB, "TRANSACTION_getLaunchedFromPackage"), acc_on_get_package_for_token);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder ATM/AM/ACC hooks");
}
