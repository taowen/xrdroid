// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder proxy for com.android.internal.app.IAppOpsService.
// Port of sanbuff-cpp vdesk_svc_security.c (IAppOpsService) rewriting guest
// package names and mismatched UIDs to the host identity while preserving
// Android 11-16 trailing parcel fields (attributionTag, message, etc.).

#include "binder_proxy_internal.h"

#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <stdlib.h>
#include <unistd.h>

#define APPOPS_IFACE "com.android.internal.app.IAppOpsService"

enum {
    APPOPS_TX_CHECK_OP = 0,
    APPOPS_TX_CHECK_OP_RAW = 1,
    APPOPS_TX_NOTE_OP = 2,
    APPOPS_TX_CHECK_PKG = 3,
    APPOPS_TX_START_OP = 4,
    APPOPS_TX_FINISH_OP = 5,
    APPOPS_TX_COUNT = 6,
};

typedef struct {
    AIBinder *remote;
    AIBinder *proxy;
    AIBinder_Class *remote_cls;
    AIBinder_Class *proxy_cls;
    char guest_pkg[256];
    char host_pkg[256];
    int32_t tx_codes[APPOPS_TX_COUNT];
} AppOpsProxyNode;

static AppOpsProxyNode *g_appops_node;

static jint normalize_uid(jint uid) {
    jint self = (jint)getuid();
    return (uid > 9999 && uid != self) ? self : uid;
}

static int rewrite_op_uid_pkg(JNIEnv *env, AppOpsProxyNode *node, transaction_code_t code,
                              const AParcel *in, int32_t start_pos, AParcel *out,
                              binder_status_t *out_rc) {
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;

    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    jint op = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_read_int);
    jint uid = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_read_int);
    jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    jint after_pkg_pos = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_pos);
    jint in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "appops op_uid_pkg read");
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return 0;
    }

    jint eff_uid = uid > 0 ? normalize_uid(uid) : uid;
    int guest = pkg && bp_jstring_equals(env, pkg, node->guest_pkg);
    if (!guest && eff_uid == uid) {
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return 0;
    }

    AParcel *fwd = NULL;
    binder_status_t rc = AIBinder_prepareTransaction(node->remote, &fwd);
    if (rc != STATUS_OK || !fwd) {
        bp_unwrap_parcel(env, jin, in_saved);
        *out_rc = rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
        return 1;
    }

    jlong fwd_saved = 0;
    jobject jfwd = bp_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        jstring jhost = guest ? (*env)->NewStringUTF(env, node->host_pkg) : NULL;
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_int, op);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_int, eff_uid);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, guest ? jhost : pkg);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (in_size > after_pkg_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, after_pkg_pos, (jint)(in_size - after_pkg_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "appops op_uid_pkg rewrite");
        bp_unwrap_parcel(env, jfwd, fwd_saved);
    }
    bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        AParcel_delete(fwd);
        *out_rc = STATUS_FAILED_TRANSACTION;
        return 1;
    }

    *out_rc = bp_transact_and_copy(env, APPOPS_IFACE, node->remote, code, &fwd, out);
    return 1;
}

static int rewrite_uid_pkg(JNIEnv *env, AppOpsProxyNode *node, transaction_code_t code,
                           const AParcel *in, int32_t start_pos, AParcel *out,
                           binder_status_t *out_rc) {
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;

    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    jint uid = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_read_int);
    jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    jint after_pkg_pos = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_pos);
    jint in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "appops uid_pkg read");
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return 0;
    }

    jint eff_uid = uid > 0 ? normalize_uid(uid) : uid;
    int guest = pkg && bp_jstring_equals(env, pkg, node->guest_pkg);
    if (!guest && eff_uid == uid) {
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return 0;
    }

    AParcel *fwd = NULL;
    binder_status_t rc = AIBinder_prepareTransaction(node->remote, &fwd);
    if (rc != STATUS_OK || !fwd) {
        bp_unwrap_parcel(env, jin, in_saved);
        *out_rc = rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
        return 1;
    }

    jlong fwd_saved = 0;
    jobject jfwd = bp_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        jstring jhost = guest ? (*env)->NewStringUTF(env, node->host_pkg) : NULL;
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_int, eff_uid);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, guest ? jhost : pkg);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (in_size > after_pkg_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, after_pkg_pos, (jint)(in_size - after_pkg_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "appops uid_pkg rewrite");
        bp_unwrap_parcel(env, jfwd, fwd_saved);
    }
    bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        AParcel_delete(fwd);
        *out_rc = STATUS_FAILED_TRANSACTION;
        return 1;
    }

    *out_rc = bp_transact_and_copy(env, APPOPS_IFACE, node->remote, code, &fwd, out);
    return 1;
}

static int rewrite_token_op_uid_pkg(JNIEnv *env, AppOpsProxyNode *node, transaction_code_t code,
                                    const AParcel *in, int32_t start_pos, AParcel *out,
                                    binder_status_t *out_rc) {
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;

    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    jobject token = (*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_strong_binder);
    jint op = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_read_int);
    jint uid = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_read_int);
    jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    jint after_pkg_pos = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_pos);
    jint in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "appops token_op_uid_pkg read");
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return 0;
    }

    jint eff_uid = uid > 0 ? normalize_uid(uid) : uid;
    int guest = pkg && bp_jstring_equals(env, pkg, node->guest_pkg);
    if (!guest && eff_uid == uid) {
        bp_unwrap_parcel(env, jin, in_saved);
        AParcel_setDataPosition(in, start_pos);
        return 0;
    }

    AParcel *fwd = NULL;
    binder_status_t rc = AIBinder_prepareTransaction(node->remote, &fwd);
    if (rc != STATUS_OK || !fwd) {
        bp_unwrap_parcel(env, jin, in_saved);
        *out_rc = rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
        return 1;
    }

    jlong fwd_saved = 0;
    jobject jfwd = bp_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        jstring jhost = guest ? (*env)->NewStringUTF(env, node->host_pkg) : NULL;
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_strong_binder, token);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_int, op);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_int, eff_uid);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, guest ? jhost : pkg);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (in_size > after_pkg_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, after_pkg_pos, (jint)(in_size - after_pkg_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "appops token_op_uid_pkg rewrite");
        bp_unwrap_parcel(env, jfwd, fwd_saved);
    }
    bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        AParcel_delete(fwd);
        *out_rc = STATUS_FAILED_TRANSACTION;
        return 1;
    }

    *out_rc = bp_transact_and_copy(env, APPOPS_IFACE, node->remote, code, &fwd, out);
    return 1;
}

static binder_status_t appops_on_transact(AIBinder *binder, transaction_code_t code,
                                          const AParcel *in, AParcel *out) {
    AppOpsProxyNode *node = (AppOpsProxyNode *)AIBinder_getUserData(binder);
    if (!node || !node->remote) {
        __android_log_print(ANDROID_LOG_WARN, BP_TAG, "appops_on_transact tx=%u missing node", code);
        return STATUS_FAILED_TRANSACTION;
    }

    int did_attach = 0;
    JNIEnv *env = bp_acquire_env(&did_attach);
    if (!env) return STATUS_FAILED_TRANSACTION;
    if ((*env)->PushLocalFrame(env, 32) < 0) {
        bp_log_clear_exc(env, "appops PushLocalFrame");
        bp_release_env(did_attach);
        return STATUS_NO_MEMORY;
    }

    int32_t start_pos = AParcel_getDataPosition(in);
    int32_t scode = (int32_t)code;
    binder_status_t rc = STATUS_OK;
    int handled = 0;

    if (scode > 0 && (scode == node->tx_codes[APPOPS_TX_CHECK_OP] ||
                      scode == node->tx_codes[APPOPS_TX_CHECK_OP_RAW] ||
                      scode == node->tx_codes[APPOPS_TX_NOTE_OP])) {
        handled = rewrite_op_uid_pkg(env, node, code, in, start_pos, out, &rc);
    } else if (scode > 0 && scode == node->tx_codes[APPOPS_TX_CHECK_PKG]) {
        handled = rewrite_uid_pkg(env, node, code, in, start_pos, out, &rc);
    } else if (scode > 0 && (scode == node->tx_codes[APPOPS_TX_START_OP] ||
                             scode == node->tx_codes[APPOPS_TX_FINISH_OP])) {
        handled = rewrite_token_op_uid_pkg(env, node, code, in, start_pos, out, &rc);
    }

    if (!handled) {
        rc = bp_forward_tail(env, APPOPS_IFACE, node->remote, code, in, start_pos, out);
    }

    (*env)->PopLocalFrame(env, NULL);
    bp_release_env(did_attach);
    return rc;
}

JNIEXPORT jobject JNICALL Java_com_xrdroid_sandbox_GuestBinderProxy_wrapAppOps(
        JNIEnv *env, jclass clazz, jobject real_binder, jstring guest_pkg, jstring host_pkg,
        jintArray tx_codes) {
    (void)clazz;
    bp_ensure_vm(env);
    if (!real_binder || !guest_pkg || !host_pkg || !tx_codes || !bp_init_jni(env)) return NULL;
    if ((*env)->GetArrayLength(env, tx_codes) < APPOPS_TX_COUNT) return NULL;

    pthread_mutex_lock(&g_bp_lock);
    if (g_appops_node && g_appops_node->proxy) {
        jobject existing = AIBinder_toJavaBinder(env, g_appops_node->proxy);
        pthread_mutex_unlock(&g_bp_lock);
        return existing;
    }
    pthread_mutex_unlock(&g_bp_lock);

    jint codes[APPOPS_TX_COUNT];
    (*env)->GetIntArrayRegion(env, tx_codes, 0, APPOPS_TX_COUNT, codes);
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "wrapAppOps tx_codes");
        return NULL;
    }

    AIBinder_Class *remote_cls = NULL;
    AIBinder *remote = bp_prepare_remote(env, real_binder, APPOPS_IFACE, &remote_cls);
    if (!remote) return NULL;

    AppOpsProxyNode *node = calloc(1, sizeof(*node));
    if (!node) {
        AIBinder_decStrong(remote);
        return NULL;
    }
    node->remote = remote;
    node->remote_cls = remote_cls;
    for (int i = 0; i < APPOPS_TX_COUNT; ++i) node->tx_codes[i] = codes[i];
    bp_copy_jstring(env, guest_pkg, node->guest_pkg, sizeof(node->guest_pkg));
    bp_copy_jstring(env, host_pkg, node->host_pkg, sizeof(node->host_pkg));

    node->proxy = bp_create_proxy(APPOPS_IFACE, appops_on_transact, node, &node->proxy_cls);
    if (!node->proxy) {
        AIBinder_decStrong(remote);
        free(node);
        return NULL;
    }

    pthread_mutex_lock(&g_bp_lock);
    g_appops_node = node;
    pthread_mutex_unlock(&g_bp_lock);
    return AIBinder_toJavaBinder(env, node->proxy);
}
