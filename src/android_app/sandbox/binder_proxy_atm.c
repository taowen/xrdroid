// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder proxy for android.app.IActivityTaskManager.
// Rewrites guest callingPackage and routes Intent targets/URIs via
// GuestActivity.routeIntent() while keeping ActivityTaskManager.getService()
// as a genuine IActivityTaskManager$Stub$Proxy.

#include "binder_proxy_internal.h"

#include <android/api-level.h>
#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <stdlib.h>

#define ATM_IFACE "android.app.IActivityTaskManager"

typedef struct {
    AIBinder *remote;
    AIBinder *proxy;
    AIBinder_Class *remote_cls;
    AIBinder_Class *proxy_cls;
    char guest_pkg[256];
    char host_pkg[256];
    int32_t tx_start;
    int32_t tx_start_as_user;
} AtmProxyNode;

static AtmProxyNode *g_atm_node;

static binder_status_t atm_rewrite_start(JNIEnv *env, AtmProxyNode *node, transaction_code_t code,
                                         const AParcel *in, int32_t start_pos, AParcel *out,
                                         int *handled) {
    *handled = 0;
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return STATUS_OK;

    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    jobject caller = (*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_strong_binder);
    jstring calling_pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    int has_feature_id = android_get_device_api_level() >= 30;
    jstring calling_feature = has_feature_id
        ? (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string)
        : NULL;
    jobject intent = (*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_typed_object,
                                              g_bp_jni.intent_creator);
    jint after_intent_pos = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_pos);
    jint in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);

    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "atm parse startActivity");
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return STATUS_OK;
    }

    int pkg_changed = bp_jstring_equals(env, calling_pkg, node->guest_pkg);
    jobject routed = intent
        ? (*env)->CallStaticObjectMethod(env, g_bp_jni.guest_activity_cls,
                                         g_bp_jni.route_intent, intent)
        : NULL;
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "atm routeIntent");
        routed = intent;
    }
    int intent_changed = intent && routed && !(*env)->IsSameObject(env, intent, routed);
    if (!pkg_changed && !intent_changed) {
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return STATUS_OK;
    }

    AParcel *fwd = NULL;
    binder_status_t rc = AIBinder_prepareTransaction(node->remote, &fwd);
    if (rc != STATUS_OK || !fwd) {
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return STATUS_OK;
    }

    jlong fwd_saved = 0;
    jobject jfwd = bp_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        jstring out_pkg = pkg_changed ? (*env)->NewStringUTF(env, node->host_pkg) : calling_pkg;
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_strong_binder, caller);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, out_pkg);
        if (has_feature_id) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, calling_feature);
        }
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_typed_object, routed, (jint)0);
        if (in_size > after_intent_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, after_intent_pos, (jint)(in_size - after_intent_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "atm rewrite fwd");
        bp_unwrap_parcel(env, jfwd, fwd_saved);
    }
    bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        AParcel_delete(fwd);
        AParcel_setDataPosition(in, start_pos);
        return STATUS_OK;
    }

    *handled = 1;
    return bp_transact_and_copy(env, ATM_IFACE, node->remote, code, &fwd, out);
}

static binder_status_t atm_on_transact(AIBinder *binder, transaction_code_t code,
                                       const AParcel *in, AParcel *out) {
    AtmProxyNode *node = (AtmProxyNode *)AIBinder_getUserData(binder);
    if (!node || !node->remote) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG, "atm_on_transact tx=%u missing node", code);
        return STATUS_FAILED_TRANSACTION;
    }
    int did_attach = 0;
    JNIEnv *env = bp_acquire_env(&did_attach);
    if (!env) return STATUS_FAILED_TRANSACTION;
    if ((*env)->PushLocalFrame(env, 32) < 0) {
        bp_log_clear_exc(env, "atm PushLocalFrame");
        bp_release_env(did_attach);
        return STATUS_NO_MEMORY;
    }

    int32_t start_pos = AParcel_getDataPosition(in);
    int32_t scode = (int32_t)code;
    int handled = 0;
    binder_status_t rc = STATUS_OK;
    if (scode > 0 && (scode == node->tx_start || scode == node->tx_start_as_user)) {
        rc = atm_rewrite_start(env, node, code, in, start_pos, out, &handled);
    }
    if (!handled) {
        rc = bp_forward_tail(env, ATM_IFACE, node->remote, code, in, start_pos, out);
    }

    (*env)->PopLocalFrame(env, NULL);
    bp_release_env(did_attach);
    return rc;
}

JNIEXPORT jobject JNICALL Java_com_xrdroid_sandbox_GuestBinderProxy_wrapActivityTaskManager(
        JNIEnv *env, jclass clazz, jobject real_binder, jstring guest_pkg, jstring host_pkg,
        jint tx_start, jint tx_start_as_user) {
    (void)clazz;
    bp_ensure_vm(env);
    if (!real_binder || !guest_pkg || !host_pkg || !bp_init_jni(env)) return NULL;

    pthread_mutex_lock(&g_bp_lock);
    if (g_atm_node && g_atm_node->proxy) {
        jobject existing = AIBinder_toJavaBinder(env, g_atm_node->proxy);
        pthread_mutex_unlock(&g_bp_lock);
        return existing;
    }
    pthread_mutex_unlock(&g_bp_lock);

    AIBinder_Class *remote_cls = NULL;
    AIBinder *remote = bp_prepare_remote(env, real_binder, ATM_IFACE, &remote_cls);
    if (!remote) return NULL;

    AtmProxyNode *node = calloc(1, sizeof(*node));
    if (!node) {
        AIBinder_decStrong(remote);
        return NULL;
    }
    node->remote = remote;
    node->remote_cls = remote_cls;
    node->tx_start = tx_start;
    node->tx_start_as_user = tx_start_as_user;
    bp_copy_jstring(env, guest_pkg, node->guest_pkg, sizeof(node->guest_pkg));
    bp_copy_jstring(env, host_pkg, node->host_pkg, sizeof(node->host_pkg));

    node->proxy = bp_create_proxy(ATM_IFACE, atm_on_transact, node, &node->proxy_cls);
    if (!node->proxy) {
        AIBinder_decStrong(remote);
        free(node);
        return NULL;
    }

    pthread_mutex_lock(&g_bp_lock);
    g_atm_node = node;
    pthread_mutex_unlock(&g_bp_lock);
    return AIBinder_toJavaBinder(env, node->proxy);
}
