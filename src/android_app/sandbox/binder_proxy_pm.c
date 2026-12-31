// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder proxy for android.content.pm.IPackageManager.
// Serves guest package queries from the imported archive and patches host
// PackageInfo responses via GuestPackageCompat.patchHostPackageInfo() while
// keeping ActivityThread.sPackageManager as a genuine IPackageManager$Stub$Proxy.

#include "binder_proxy_internal.h"

#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <stdlib.h>

#define PM_IFACE "android.content.pm.IPackageManager"

typedef struct {
    AIBinder *remote;
    AIBinder *proxy;
    AIBinder_Class *remote_cls;
    AIBinder_Class *proxy_cls;
    char guest_pkg[256];
    char host_pkg[256];
    jobject guest_info;
    jobject guest_app_info;
    int32_t tx_get_pkg;
    int32_t tx_get_pkg_versioned;
    int32_t tx_get_app;
} PmProxyNode;

static PmProxyNode *g_pm_node;

static jstring read_target_pkg(JNIEnv *env, const AParcel *in, int32_t start_pos, int is_versioned) {
    jstring target = NULL;
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return NULL;
    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    if (is_versioned) {
        jobject vp = (*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_typed_object,
                                              g_bp_jni.versioned_pkg_creator);
        if (!(*env)->ExceptionCheck(env) && vp) {
            target = (jstring)(*env)->CallObjectMethod(env, vp, g_bp_jni.versioned_pkg_get_name);
        }
    } else {
        target = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    }
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "pm read target package");
        target = NULL;
    }
    bp_unwrap_parcel(env, jin, in_saved);
    AParcel_setDataPosition(in, start_pos);
    return target;
}

static binder_status_t forward_and_patch_host_pkg(JNIEnv *env, PmProxyNode *node,
                                                  transaction_code_t code, const AParcel *in,
                                                  int32_t start_pos, AParcel *out) {
    AParcel *fwd = NULL;
    binder_status_t rc = AIBinder_prepareTransaction(node->remote, &fwd);
    if (rc != STATUS_OK || !fwd) {
        return rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
    }

    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    jobject jfwd = bp_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jin && jfwd) {
        jint in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);
        if (in_size > start_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, (jint)start_pos, (jint)(in_size - start_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "pm host appendFrom");
    }
    if (jfwd) bp_unwrap_parcel(env, jfwd, fwd_saved);
    if (jin) bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        AParcel_delete(fwd);
        return STATUS_FAILED_TRANSACTION;
    }

    AParcel *remote_reply = NULL;
    int has_reply = (out != NULL && bp_aparcel_native_ptr(out) != 0);
    binder_flags_t flags = has_reply ? 0 : FLAG_ONEWAY;
    rc = AIBinder_transact(node->remote, code, &fwd, &remote_reply, flags);
    if (rc == STATUS_OK && has_reply && remote_reply) {
        jlong rep_saved = 0;
        jobject jrep = bp_wrap_parcel(env, remote_reply, &rep_saved);
        int patched = 0;
        if (jrep) {
            (*env)->CallVoidMethod(env, jrep, g_bp_jni.parcel_set_data_pos, (jint)0);
            jint ex = (*env)->CallIntMethod(env, jrep, g_bp_jni.parcel_read_int);
            if (!(*env)->ExceptionCheck(env) && ex == 0) {
                jobject pi = (*env)->CallObjectMethod(env, jrep, g_bp_jni.parcel_read_typed_object,
                                                      g_bp_jni.pkg_info_creator);
                if (!(*env)->ExceptionCheck(env) && pi) {
                    (*env)->CallStaticVoidMethod(env, g_bp_jni.guest_pm_compat_cls,
                                                 g_bp_jni.patch_host_pkg_info,
                                                 pi, node->guest_info);
                    if (!(*env)->ExceptionCheck(env)) {
                        patched = bp_write_typed_reply(env, out, pi);
                    } else {
                        bp_log_clear_exc(env, "pm patchHostPackageInfo");
                    }
                } else if ((*env)->ExceptionCheck(env)) {
                    bp_log_clear_exc(env, "pm read host PackageInfo");
                }
            } else if ((*env)->ExceptionCheck(env)) {
                bp_log_clear_exc(env, "pm read host exception header");
            }
            bp_unwrap_parcel(env, jrep, rep_saved);
        }
        if (!patched && !bp_copy_reply(env, remote_reply, out)) {
            rc = STATUS_FAILED_TRANSACTION;
        }
    }
    if (remote_reply) AParcel_delete(remote_reply);
    return rc;
}

static binder_status_t pm_on_transact(AIBinder *binder, transaction_code_t code,
                                      const AParcel *in, AParcel *out) {
    PmProxyNode *node = (PmProxyNode *)AIBinder_getUserData(binder);
    if (!node || !node->remote) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG, "pm_on_transact tx=%u missing node", code);
        return STATUS_FAILED_TRANSACTION;
    }

    int did_attach = 0;
    JNIEnv *env = bp_acquire_env(&did_attach);
    if (!env) return STATUS_FAILED_TRANSACTION;
    if ((*env)->PushLocalFrame(env, 32) < 0) {
        bp_log_clear_exc(env, "pm PushLocalFrame");
        bp_release_env(did_attach);
        return STATUS_NO_MEMORY;
    }

    int32_t start_pos = AParcel_getDataPosition(in);
    int32_t scode = (int32_t)code;
    int is_pkg = scode > 0 && scode == node->tx_get_pkg;
    int is_pkg_ver = scode > 0 && scode == node->tx_get_pkg_versioned;
    int is_app = scode > 0 && scode == node->tx_get_app;
    binder_status_t rc;

    if (is_pkg || is_pkg_ver || is_app) {
        jstring target = read_target_pkg(env, in, start_pos, is_pkg_ver);
        if (target && bp_jstring_equals(env, target, node->guest_pkg)) {
            jobject reply_obj = is_app ? node->guest_app_info : node->guest_info;
            rc = bp_write_typed_reply(env, out, reply_obj) ? STATUS_OK : STATUS_FAILED_TRANSACTION;
            (*env)->PopLocalFrame(env, NULL);
            bp_release_env(did_attach);
            return rc;
        }
        if (target && bp_jstring_equals(env, target, node->host_pkg) && (is_pkg || is_pkg_ver)) {
            rc = forward_and_patch_host_pkg(env, node, code, in, start_pos, out);
            (*env)->PopLocalFrame(env, NULL);
            bp_release_env(did_attach);
            return rc;
        }
    }

    rc = bp_forward_tail(env, PM_IFACE, node->remote, code, in, start_pos, out);
    if (rc != STATUS_OK) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG, "pm_on_transact exit tx=%u rc=%d", code, rc);
    }
    (*env)->PopLocalFrame(env, NULL);
    bp_release_env(did_attach);
    return rc;
}

JNIEXPORT jobject JNICALL Java_com_xrdroid_sandbox_GuestBinderProxy_wrapPackageManager(
        JNIEnv *env, jclass clazz, jobject real_binder, jstring guest_pkg, jstring host_pkg,
        jobject guest_info, jint tx_get_pkg, jint tx_get_pkg_versioned, jint tx_get_app) {
    (void)clazz;
    bp_ensure_vm(env);
    if (!real_binder || !guest_pkg || !host_pkg || !guest_info || !bp_init_jni(env)) return NULL;

    pthread_mutex_lock(&g_bp_lock);
    if (g_pm_node && g_pm_node->proxy) {
        jobject existing = AIBinder_toJavaBinder(env, g_pm_node->proxy);
        pthread_mutex_unlock(&g_bp_lock);
        return existing;
    }
    pthread_mutex_unlock(&g_bp_lock);

    jobject app_info = (*env)->GetObjectField(env, guest_info, g_bp_jni.pkg_info_app_info);
    if (!app_info) {
        bp_log_clear_exc(env, "wrapPackageManager applicationInfo");
        return NULL;
    }

    AIBinder_Class *remote_cls = NULL;
    AIBinder *remote = bp_prepare_remote(env, real_binder, PM_IFACE, &remote_cls);
    if (!remote) {
        (*env)->DeleteLocalRef(env, app_info);
        return NULL;
    }

    PmProxyNode *node = calloc(1, sizeof(*node));
    if (!node) {
        (*env)->DeleteLocalRef(env, app_info);
        AIBinder_decStrong(remote);
        return NULL;
    }
    node->remote = remote;
    node->remote_cls = remote_cls;
    node->guest_info = (*env)->NewGlobalRef(env, guest_info);
    node->guest_app_info = (*env)->NewGlobalRef(env, app_info);
    (*env)->DeleteLocalRef(env, app_info);
    node->tx_get_pkg = tx_get_pkg;
    node->tx_get_pkg_versioned = tx_get_pkg_versioned;
    node->tx_get_app = tx_get_app;
    bp_copy_jstring(env, guest_pkg, node->guest_pkg, sizeof(node->guest_pkg));
    bp_copy_jstring(env, host_pkg, node->host_pkg, sizeof(node->host_pkg));

    node->proxy = bp_create_proxy(PM_IFACE, pm_on_transact, node, &node->proxy_cls);
    if (!node->proxy) {
        (*env)->DeleteGlobalRef(env, node->guest_info);
        (*env)->DeleteGlobalRef(env, node->guest_app_info);
        AIBinder_decStrong(remote);
        free(node);
        return NULL;
    }

    pthread_mutex_lock(&g_bp_lock);
    g_pm_node = node;
    pthread_mutex_unlock(&g_bp_lock);
    return AIBinder_toJavaBinder(env, node->proxy);
}
