// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder proxy for android.content.pm.IPackageManager.
// Serves guest package/application/activity/installer/uid queries from the
// imported archive, rewrites guest checkPermission package arguments to the
// host package, and patches host PackageInfo/ApplicationInfo/ActivityInfo
// responses via GuestPackageCompat while keeping ActivityThread.sPackageManager
// as a genuine IPackageManager$Stub$Proxy.

#include "binder_proxy_internal.h"

#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <stdlib.h>
#include <unistd.h>

#define PM_IFACE "android.content.pm.IPackageManager"
#define PM_INSTALLER_PKG "com.oculus.ocms"

enum {
    PM_TX_GET_PKG = 0,
    PM_TX_GET_PKG_VERSIONED = 1,
    PM_TX_GET_APP = 2,
    PM_TX_GET_ACT = 3,
    PM_TX_GET_INSTALLER = 4,
    PM_TX_GET_UID = 5,
    PM_TX_CHECK_PERM = 6,
    PM_TX_GET_PROVIDER = 7,
    PM_TX_COUNT = 8,
};

typedef enum {
    PM_PATCH_PKG = 0,
    PM_PATCH_APP = 1,
    PM_PATCH_ACT = 2,
} PmPatchKind;

typedef struct {
    AIBinder *remote;
    AIBinder *proxy;
    AIBinder_Class *remote_cls;
    AIBinder_Class *proxy_cls;
    char guest_pkg[256];
    char host_pkg[256];
    char primary_activity[256];
    jobject guest_info;
    jobject guest_app_info;
    int32_t tx_get_pkg;
    int32_t tx_get_pkg_versioned;
    int32_t tx_get_app;
    int32_t tx_get_act;
    int32_t tx_get_installer;
    int32_t tx_get_uid;
    int32_t tx_check_perm;
    int32_t tx_get_provider;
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

static int read_component_name(JNIEnv *env, const AParcel *in, int32_t start_pos,
                               jstring *out_pkg, jstring *out_cls) {
    *out_pkg = NULL;
    *out_cls = NULL;
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    jobject cn = (*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_typed_object,
                                          g_bp_jni.component_name_creator);
    int ok = 0;
    if (!(*env)->ExceptionCheck(env) && cn) {
        *out_pkg = (jstring)(*env)->CallObjectMethod(env, cn, g_bp_jni.component_name_get_pkg);
        *out_cls = (jstring)(*env)->CallObjectMethod(env, cn, g_bp_jni.component_name_get_cls);
        ok = !(*env)->ExceptionCheck(env) && *out_pkg != NULL && *out_cls != NULL;
        if (!ok) {
            *out_pkg = NULL;
            *out_cls = NULL;
            bp_log_clear_exc(env, "pm read ComponentName fields");
        }
    } else if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "pm read ComponentName");
    }
    bp_unwrap_parcel(env, jin, in_saved);
    AParcel_setDataPosition(in, start_pos);
    return ok;
}

static binder_status_t forward_and_patch_typed(JNIEnv *env, PmProxyNode *node,
                                               transaction_code_t code, const AParcel *in,
                                               int32_t start_pos, AParcel *out,
                                               PmPatchKind kind) {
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

    jobject creator = kind == PM_PATCH_PKG ? g_bp_jni.pkg_info_creator
                    : kind == PM_PATCH_APP ? g_bp_jni.app_info_creator
                    : g_bp_jni.act_info_creator;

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
                jobject obj = (*env)->CallObjectMethod(env, jrep, g_bp_jni.parcel_read_typed_object,
                                                       creator);
                if (!(*env)->ExceptionCheck(env) && obj) {
                    if (kind == PM_PATCH_PKG) {
                        (*env)->CallStaticVoidMethod(env, g_bp_jni.guest_pm_compat_cls,
                                                     g_bp_jni.patch_host_pkg_info,
                                                     obj, node->guest_info);
                    } else if (kind == PM_PATCH_APP) {
                        (*env)->CallStaticVoidMethod(env, g_bp_jni.guest_pm_compat_cls,
                                                     g_bp_jni.patch_host_app_info,
                                                     obj, node->guest_info);
                    } else {
                        jstring jprimary = node->primary_activity[0]
                                ? (*env)->NewStringUTF(env, node->primary_activity) : NULL;
                        (*env)->CallStaticVoidMethod(env, g_bp_jni.guest_pm_compat_cls,
                                                     g_bp_jni.patch_host_act_info,
                                                     obj, node->guest_info, jprimary);
                        if (jprimary) (*env)->DeleteLocalRef(env, jprimary);
                    }
                    if (!(*env)->ExceptionCheck(env)) {
                        patched = bp_write_typed_reply(env, out, obj);
                    } else {
                        bp_log_clear_exc(env, "pm patch host reply");
                    }
                } else if ((*env)->ExceptionCheck(env)) {
                    bp_log_clear_exc(env, "pm read host typed object");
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

static int rewrite_check_permission(JNIEnv *env, PmProxyNode *node, transaction_code_t code,
                                    const AParcel *in, int32_t start_pos, AParcel *out,
                                    binder_status_t *out_rc) {
    jlong in_saved = 0;
    jobject jin = bp_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;

    (*env)->CallVoidMethod(env, jin, g_bp_jni.parcel_set_data_pos, (jint)start_pos);
    jstring perm = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_bp_jni.parcel_read_string);
    jint after_pkg_pos = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_pos);
    jint in_size = (*env)->CallIntMethod(env, jin, g_bp_jni.parcel_data_size);
    if ((*env)->ExceptionCheck(env) || !pkg || !bp_jstring_equals(env, pkg, node->guest_pkg)) {
        if ((*env)->ExceptionCheck(env)) bp_log_clear_exc(env, "pm checkPermission read");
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
        jstring jhost = (*env)->NewStringUTF(env, node->host_pkg);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, perm);
        (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_write_string, jhost);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (in_size > after_pkg_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_bp_jni.parcel_append_from,
                                   jin, after_pkg_pos, (jint)(in_size - after_pkg_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) bp_log_clear_exc(env, "pm checkPermission rewrite");
        bp_unwrap_parcel(env, jfwd, fwd_saved);
    }
    bp_unwrap_parcel(env, jin, in_saved);
    if (!ok) {
        AParcel_delete(fwd);
        *out_rc = STATUS_FAILED_TRANSACTION;
        return 1;
    }

    *out_rc = bp_transact_and_copy(env, PM_IFACE, node->remote, code, &fwd, out);
    return 1;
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
    binder_status_t rc;

    if (scode > 0 && (scode == node->tx_get_pkg || scode == node->tx_get_pkg_versioned
                      || scode == node->tx_get_app)) {
        int is_pkg_ver = scode == node->tx_get_pkg_versioned;
        int is_app = scode == node->tx_get_app;
        jstring target = read_target_pkg(env, in, start_pos, is_pkg_ver);
        if (target && bp_jstring_equals(env, target, node->guest_pkg)) {
            jobject reply_obj = is_app ? node->guest_app_info : node->guest_info;
            rc = bp_write_typed_reply(env, out, reply_obj) ? STATUS_OK : STATUS_FAILED_TRANSACTION;
            (*env)->PopLocalFrame(env, NULL);
            bp_release_env(did_attach);
            return rc;
        }
        if (target && bp_jstring_equals(env, target, node->host_pkg)) {
            rc = forward_and_patch_typed(env, node, code, in, start_pos, out,
                                         is_app ? PM_PATCH_APP : PM_PATCH_PKG);
            (*env)->PopLocalFrame(env, NULL);
            bp_release_env(did_attach);
            return rc;
        }
    } else if (scode > 0 && scode == node->tx_get_act) {
        jstring pkg = NULL, cls = NULL;
        if (read_component_name(env, in, start_pos, &pkg, &cls)) {
            if (bp_jstring_equals(env, pkg, node->guest_pkg)) {
                jstring jprimary = node->primary_activity[0]
                        ? (*env)->NewStringUTF(env, node->primary_activity) : NULL;
                jobject act = (*env)->CallStaticObjectMethod(
                    env, g_bp_jni.guest_pm_compat_cls, g_bp_jni.find_guest_act_info,
                    node->guest_info, jprimary, cls);
                if (jprimary) (*env)->DeleteLocalRef(env, jprimary);
                if (!(*env)->ExceptionCheck(env) && act) {
                    rc = bp_write_typed_reply(env, out, act) ? STATUS_OK : STATUS_FAILED_TRANSACTION;
                    (*env)->PopLocalFrame(env, NULL);
                    bp_release_env(did_attach);
                    return rc;
                }
                if ((*env)->ExceptionCheck(env)) bp_log_clear_exc(env, "pm findGuestActivityInfo");
            } else if (bp_jstring_equals(env, pkg, node->host_pkg)) {
                rc = forward_and_patch_typed(env, node, code, in, start_pos, out, PM_PATCH_ACT);
                (*env)->PopLocalFrame(env, NULL);
                bp_release_env(did_attach);
                return rc;
            }
        }
    } else if (scode > 0 && scode == node->tx_get_provider) {
        jstring pkg = NULL, cls = NULL;
        if (read_component_name(env, in, start_pos, &pkg, &cls)) {
            if (bp_jstring_equals(env, pkg, node->guest_pkg)
                    || bp_jstring_equals(env, pkg, node->host_pkg)) {
                jobject prov = (*env)->CallStaticObjectMethod(
                    env, g_bp_jni.guest_pm_compat_cls, g_bp_jni.find_guest_prov_info,
                    node->guest_info, cls);
                if (!(*env)->ExceptionCheck(env) && prov) {
                    rc = bp_write_typed_reply(env, out, prov) ? STATUS_OK : STATUS_FAILED_TRANSACTION;
                    (*env)->PopLocalFrame(env, NULL);
                    bp_release_env(did_attach);
                    return rc;
                }
                if ((*env)->ExceptionCheck(env)) bp_log_clear_exc(env, "pm findGuestProviderInfo");
            }
        }
    } else if (scode > 0 && scode == node->tx_get_installer) {
        jstring target = read_target_pkg(env, in, start_pos, 0);
        if (target && bp_jstring_equals(env, target, node->guest_pkg)) {
            rc = bp_write_string_reply(env, out, PM_INSTALLER_PKG)
                    ? STATUS_OK : STATUS_FAILED_TRANSACTION;
            (*env)->PopLocalFrame(env, NULL);
            bp_release_env(did_attach);
            return rc;
        }
    } else if (scode > 0 && scode == node->tx_get_uid) {
        jstring target = read_target_pkg(env, in, start_pos, 0);
        if (target && bp_jstring_equals(env, target, node->guest_pkg)) {
            rc = bp_write_int_reply(env, out, (jint)getuid())
                    ? STATUS_OK : STATUS_FAILED_TRANSACTION;
            (*env)->PopLocalFrame(env, NULL);
            bp_release_env(did_attach);
            return rc;
        }
    } else if (scode > 0 && scode == node->tx_check_perm) {
        if (rewrite_check_permission(env, node, code, in, start_pos, out, &rc)) {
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
        jobject guest_info, jstring primary_activity, jintArray tx_codes) {
    (void)clazz;
    bp_ensure_vm(env);
    if (!real_binder || !guest_pkg || !host_pkg || !guest_info || !tx_codes || !bp_init_jni(env)) {
        return NULL;
    }
    if ((*env)->GetArrayLength(env, tx_codes) < PM_TX_COUNT) return NULL;

    pthread_mutex_lock(&g_bp_lock);
    if (g_pm_node && g_pm_node->proxy) {
        jobject existing = AIBinder_toJavaBinder(env, g_pm_node->proxy);
        pthread_mutex_unlock(&g_bp_lock);
        return existing;
    }
    pthread_mutex_unlock(&g_bp_lock);

    jint codes[PM_TX_COUNT];
    (*env)->GetIntArrayRegion(env, tx_codes, 0, PM_TX_COUNT, codes);
    if ((*env)->ExceptionCheck(env)) {
        bp_log_clear_exc(env, "wrapPackageManager tx_codes");
        return NULL;
    }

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
    node->tx_get_pkg = codes[PM_TX_GET_PKG];
    node->tx_get_pkg_versioned = codes[PM_TX_GET_PKG_VERSIONED];
    node->tx_get_app = codes[PM_TX_GET_APP];
    node->tx_get_act = codes[PM_TX_GET_ACT];
    node->tx_get_installer = codes[PM_TX_GET_INSTALLER];
    node->tx_get_uid = codes[PM_TX_GET_UID];
    node->tx_check_perm = codes[PM_TX_CHECK_PERM];
    node->tx_get_provider = codes[PM_TX_GET_PROVIDER];
    bp_copy_jstring(env, guest_pkg, node->guest_pkg, sizeof(node->guest_pkg));
    bp_copy_jstring(env, host_pkg, node->host_pkg, sizeof(node->host_pkg));
    bp_copy_jstring(env, primary_activity, node->primary_activity, sizeof(node->primary_activity));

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
