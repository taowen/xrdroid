// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder hooks for ContentProvider lookup/publishing and
// IContentService local observer/notification dispatch.
// Split out of sandbox_activity.c.

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <string.h>

#define AM_IFACE "android.app.IActivityManager"
#define AM_STUB  "android/app/IActivityManager$Stub"
#define CS_IFACE "android.content.IContentService"
#define CS_STUB  "android/content/IContentService$Stub"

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
    (void)n; (void)fwd;
    tls_gate_authority[0] = '\0';
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    jobject local_holder = NULL;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    if ((jint)code == g_tx_get_content_provider_external) {
        jstring name = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        } else if (name) {
            if (g_sb_jni.ps_get_published_prov) {
                local_holder = (*env)->CallStaticObjectMethod(
                    env, g_sb_jni.pkg_store_cls, g_sb_jni.ps_get_published_prov, name);
                if ((*env)->ExceptionCheck(env)) {
                    (*env)->ExceptionClear(env);
                    local_holder = NULL;
                }
            }
            if (!local_holder) (void)capture_gate_authority(env, name);
        }
        if (name) (*env)->DeleteLocalRef(env, name);
    } else {
        jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
        if (caller) (*env)->DeleteLocalRef(env, caller);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
        } else {
            // callingPackage, [callingFeatureId], authority (version-dependent
            // layout): check both in-process guest providers and gate authorities.
            for (int i = 0; i < 3; ++i) {
                jstring s = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
                if ((*env)->ExceptionCheck(env)) {
                    (*env)->ExceptionClear(env);
                    break;
                }
                if (!s) continue;
                if (g_sb_jni.ps_get_published_prov && !local_holder) {
                    local_holder = (*env)->CallStaticObjectMethod(
                        env, g_sb_jni.pkg_store_cls, g_sb_jni.ps_get_published_prov, s);
                    if ((*env)->ExceptionCheck(env)) {
                        (*env)->ExceptionClear(env);
                        local_holder = NULL;
                    }
                }
                int hit = local_holder != NULL || capture_gate_authority(env, s);
                (*env)->DeleteLocalRef(env, s);
                if (hit) break;
            }
        }
    }
    sb_unwrap_parcel(env, jin, saved);
    AParcel_setDataPosition(in, sp);
    if (local_holder) {
        int ok = sb_write_typed_reply(env, out, local_holder);
        (*env)->DeleteLocalRef(env, local_holder);
        return ok ? 1 : -1;
    }
    return 0;
}

static int am_on_publish_providers(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (g_sb_jni.cp_holder_creator && g_sb_jni.ps_publish_providers) {
        jlong saved = 0;
        jobject jin = sb_wrap_parcel(env, in, &saved);
        if (jin) {
            (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
            jobject caller = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
            if (caller) (*env)->DeleteLocalRef(env, caller);
            jmethodID read_list = (*env)->GetMethodID(env, g_sb_jni.parcel_cls, "createTypedArrayList",
                                                      "(Landroid/os/Parcelable$Creator;)Ljava/util/ArrayList;");
            if (!(*env)->ExceptionCheck(env) && read_list) {
                jobject list = (*env)->CallObjectMethod(env, jin, read_list, g_sb_jni.cp_holder_creator);
                if (!(*env)->ExceptionCheck(env) && list) {
                    (*env)->CallStaticVoidMethod(env, g_sb_jni.pkg_store_cls,
                                                 g_sb_jni.ps_publish_providers, list);
                    (*env)->DeleteLocalRef(env, list);
                }
            }
            (*env)->ExceptionClear(env);
            sb_unwrap_parcel(env, jin, saved);
        }
    }
    return sb_write_empty_ok_reply(out) ? 1 : -1;
}

static int cs_on_register_observer(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.uri_creator || !g_sb_jni.ps_reg_observer) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject uri = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                           g_sb_jni.uri_creator);
    jboolean desc = (*env)->CallBooleanMethod(env, jin, g_sb_jni.parcel_read_bool);
    jobject obs = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    int ok_read = !(*env)->ExceptionCheck(env) && uri && obs;
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!ok_read) {
        if (uri) (*env)->DeleteLocalRef(env, uri);
        if (obs) (*env)->DeleteLocalRef(env, obs);
        return 0;
    }
    jboolean handled = (*env)->CallStaticBooleanMethod(env, g_sb_jni.pkg_store_cls,
                                                       g_sb_jni.ps_reg_observer, uri, desc, obs);
    (*env)->DeleteLocalRef(env, uri);
    (*env)->DeleteLocalRef(env, obs);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "cs_on_register_observer");
        return 0;
    }
    return handled ? (sb_write_empty_ok_reply(out) ? 1 : -1) : 0;
}

static int cs_on_unregister_observer(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.ps_unreg_observer) return 0;
    jobject obs = sb_read_leading_binder(env, in, sp);
    if (!obs) return 0;
    jboolean handled = (*env)->CallStaticBooleanMethod(env, g_sb_jni.pkg_store_cls,
                                                       g_sb_jni.ps_unreg_observer, obs);
    (*env)->DeleteLocalRef(env, obs);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "cs_on_unregister_observer");
        return 0;
    }
    return handled ? (sb_write_empty_ok_reply(out) ? 1 : -1) : 0;
}

static int cs_on_notify_change(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                               const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.uri_creator || !g_sb_jni.ps_notify_observers || !g_sb_jni.uri_cls) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    jobjectArray uris = NULL;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    if (g_sb_jni.parcel_create_typed_arr) {
        uris = (jobjectArray)(*env)->CallObjectMethod(
            env, jin, g_sb_jni.parcel_create_typed_arr, g_sb_jni.uri_creator);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            uris = NULL;
        }
    }
    if (!uris) {
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
        jobject single = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                                  g_sb_jni.uri_creator);
        if (!(*env)->ExceptionCheck(env) && single) {
            uris = (*env)->NewObjectArray(env, 1, g_sb_jni.uri_cls, single);
            (*env)->DeleteLocalRef(env, single);
        }
    }
    jobject src_obs = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jint sync_self = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jint flags = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    jint user_id = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!uris) {
        if (src_obs) (*env)->DeleteLocalRef(env, src_obs);
        return 0;
    }
    jboolean handled = (*env)->CallStaticBooleanMethod(
        env, g_sb_jni.pkg_store_cls, g_sb_jni.ps_notify_observers,
        uris, src_obs, sync_self != 0 ? JNI_TRUE : JNI_FALSE, flags, user_id);
    if (src_obs) (*env)->DeleteLocalRef(env, src_obs);
    (*env)->DeleteLocalRef(env, uris);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "cs_on_notify_change");
        return 0;
    }
    return handled ? (sb_write_empty_ok_reply(out) ? 1 : -1) : 0;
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

SB_HIDDEN void sb_install_provider_hooks(JNIEnv *env) {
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
    sb_register_pre_hook(CS_IFACE, sb_resolve_tx(env, CS_STUB, "TRANSACTION_registerContentObserver"), cs_on_register_observer);
    sb_register_pre_hook(CS_IFACE, sb_resolve_tx(env, CS_STUB, "TRANSACTION_unregisterContentObserver"), cs_on_unregister_observer);
    sb_register_pre_hook(CS_IFACE, sb_resolve_tx(env, CS_STUB, "TRANSACTION_notifyChange"), cs_on_notify_change);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder provider/CS hooks");
}
