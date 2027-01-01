// SPDX-License-Identifier: GPL-3.0-or-later
// Unified native libbinder_ndk AIBinder proxy engine, registry, and
// Android 10-16 (including API 36 'SYST' UTF-8 token) AParcel bridge.
// Ported from sanbuff-cpp vdesk_binder_node.c, vdesk_rebind.c, vdesk_servicemanager.c.

#include "sandbox_binder_internal.h"

#include <android/binder_ibinder_jni.h>
#include <android/log.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PARCEL_BRIDGE_MAGIC ((int32_t)0x58524432)

typedef struct {
    char iface[128];
    int32_t code;
    SbPreHookFn fn;
} SbPreHookEntry;

typedef struct {
    char iface[128];
    int32_t code;
    SbPostHookFn fn;
} SbPostHookEntry;

typedef struct {
    char iface[128];
    int32_t code;
    char sig[512];
} SbTxSigEntry;

SB_HIDDEN pthread_mutex_t g_sb_lock = PTHREAD_MUTEX_INITIALIZER;

static JavaVM *g_vm;
static int g_bridge_verified;
static char g_guest_pkg[256];
static char g_host_pkg[256] = "com.xrdroid.venture";
static jobject g_host_token;
static AIBinder_Class *g_vtoken_cls;
static SbBinderNode g_nodes[SB_MAX_NODES];
static SbPreHookEntry g_pre_hooks[SB_MAX_HOOKS];
static size_t g_pre_hook_count;
static SbPostHookEntry g_post_hooks[SB_MAX_HOOKS];
static size_t g_post_hook_count;
static SbTxSigEntry g_tx_sigs[SB_MAX_SIGS];
static size_t g_tx_sig_count;
static int g_hooks_installed;

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved) {
    (void)reserved;
    g_vm = vm;
    return JNI_VERSION_1_6;
}

SB_HIDDEN void sb_log_clear_exc(JNIEnv *env, const char *where) {
    if (!(*env)->ExceptionCheck(env)) return;
    jthrowable exc = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    if (exc) {
        jclass obj_cls = (*env)->FindClass(env, "java/lang/Object");
        jmethodID to_str = obj_cls ? (*env)->GetMethodID(env, obj_cls, "toString",
                                                         "()Ljava/lang/String;") : NULL;
        jstring msg = to_str ? (jstring)(*env)->CallObjectMethod(env, exc, to_str) : NULL;
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        const char *utf = msg ? (*env)->GetStringUTFChars(env, msg, NULL) : NULL;
        __android_log_print(ANDROID_LOG_WARN, SB_TAG, "AIBinder JNI exc in %s: %s",
                            where, utf ? utf : "<unknown>");
        if (utf) (*env)->ReleaseStringUTFChars(env, msg, utf);
        if (msg) (*env)->DeleteLocalRef(env, msg);
        if (obj_cls) (*env)->DeleteLocalRef(env, obj_cls);
        (*env)->DeleteLocalRef(env, exc);
    }
}

SB_HIDDEN JNIEnv *sb_acquire_env(int *did_attach) {
    *did_attach = 0;
    if (!g_vm) return NULL;
    JNIEnv *env = NULL;
    jint st = (*g_vm)->GetEnv(g_vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_OK) return env;
    if (st == JNI_EDETACHED && (*g_vm)->AttachCurrentThread(g_vm, &env, NULL) == JNI_OK) {
        *did_attach = 1;
        return env;
    }
    return NULL;
}

SB_HIDDEN void sb_release_env(int did_attach) {
    if (did_attach && g_vm) (*g_vm)->DetachCurrentThread(g_vm);
}

SB_HIDDEN const char *sb_guest_pkg(void) { return g_guest_pkg; }
SB_HIDDEN const char *sb_host_pkg(void) { return g_host_pkg; }

SB_HIDDEN void sb_set_packages(const char *guest_pkg, const char *host_pkg) {
    pthread_mutex_lock(&g_sb_lock);
    if (guest_pkg) {
        strncpy(g_guest_pkg, guest_pkg, sizeof(g_guest_pkg) - 1);
        g_guest_pkg[sizeof(g_guest_pkg) - 1] = '\0';
    }
    if (host_pkg && host_pkg[0]) {
        strncpy(g_host_pkg, host_pkg, sizeof(g_host_pkg) - 1);
        g_host_pkg[sizeof(g_host_pkg) - 1] = '\0';
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN void sb_set_host_token(JNIEnv *env, jobject token) {
    pthread_mutex_lock(&g_sb_lock);
    if (g_host_token) {
        (*env)->DeleteGlobalRef(env, g_host_token);
        g_host_token = NULL;
    }
    if (token) g_host_token = (*env)->NewGlobalRef(env, token);
    pthread_mutex_unlock(&g_sb_lock);
}

// The transaction's JNI local frame owns the returned reference. Keep the
// original root token stable even when another window is in the foreground.
SB_HIDDEN jobject sb_get_host_token(JNIEnv *env, jobject guest) {
    if (guest && g_sb_jni.lc_host_token) {
        jobject host = (*env)->CallStaticObjectMethod(env, g_sb_jni.lifecycle_cls,
                                                    g_sb_jni.lc_host_token, guest);
        if ((*env)->ExceptionCheck(env)) sb_log_clear_exc(env, "hostTokenFor");
        else if (host) return host;
    }
    pthread_mutex_lock(&g_sb_lock);
    jobject fallback = g_host_token ? (*env)->NewLocalRef(env, g_host_token) : NULL;
    pthread_mutex_unlock(&g_sb_lock);
    return fallback;
}

SB_HIDDEN int sb_is_virtual_token(JNIEnv *env, jobject token) {
    if (!token || !g_sb_jni.ready || !g_sb_jni.lc_is_virtual_token) return 0;
    jboolean r = (*env)->CallStaticBooleanMethod(env, g_sb_jni.lifecycle_cls,
                                                 g_sb_jni.lc_is_virtual_token, token);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "lc_is_virtual_token");
        return 0;
    }
    return r ? 1 : 0;
}

SB_HIDDEN binder_status_t sb_transact_and_copy(JNIEnv *env, const char *iface, AIBinder *remote,
                                               transaction_code_t code, AParcel **fwd, AParcel *out) {
    int has_reply = (out != NULL && sb_aparcel_native_ptr(out) != 0);
    AParcel *remote_reply = NULL;
    binder_status_t rc = AIBinder_transact(remote, code, fwd, &remote_reply,
                                           has_reply ? 0 : FLAG_ONEWAY);
    if (rc == STATUS_OK && has_reply && remote_reply) {
        if (!sb_copy_reply(env, remote_reply, out)) {
            __android_log_print(ANDROID_LOG_WARN, SB_TAG, "%s tx=%u reply copy failed", iface, code);
            rc = STATUS_FAILED_TRANSACTION;
        }
    }
    if (remote_reply) AParcel_delete(remote_reply);
    return rc;
}

SB_HIDDEN void sb_register_pre_hook(const char *iface, int32_t code, SbPreHookFn fn) {
    if (!iface || code <= 0 || !fn) return;
    pthread_mutex_lock(&g_sb_lock);
    for (size_t i = 0; i < g_pre_hook_count; ++i) {
        if (g_pre_hooks[i].code == code && strcmp(g_pre_hooks[i].iface, iface) == 0) {
            g_pre_hooks[i].fn = fn;
            pthread_mutex_unlock(&g_sb_lock);
            return;
        }
    }
    if (g_pre_hook_count < SB_MAX_HOOKS) {
        SbPreHookEntry *e = &g_pre_hooks[g_pre_hook_count++];
        strncpy(e->iface, iface, sizeof(e->iface) - 1);
        e->code = code;
        e->fn = fn;
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN void sb_register_post_hook(const char *iface, int32_t code, SbPostHookFn fn) {
    if (!iface || code <= 0 || !fn) return;
    pthread_mutex_lock(&g_sb_lock);
    for (size_t i = 0; i < g_post_hook_count; ++i) {
        if (g_post_hooks[i].code == code && strcmp(g_post_hooks[i].iface, iface) == 0) {
            g_post_hooks[i].fn = fn;
            pthread_mutex_unlock(&g_sb_lock);
            return;
        }
    }
    if (g_post_hook_count < SB_MAX_HOOKS) {
        SbPostHookEntry *e = &g_post_hooks[g_post_hook_count++];
        strncpy(e->iface, iface, sizeof(e->iface) - 1);
        e->code = code;
        e->fn = fn;
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN void sb_register_tx_sig(const char *iface, int32_t code, const char *sig) {
    if (!iface || code <= 0 || !sig || !sig[0]) return;
    pthread_mutex_lock(&g_sb_lock);
    for (size_t i = 0; i < g_tx_sig_count; ++i) {
        if (g_tx_sigs[i].code == code && strcmp(g_tx_sigs[i].iface, iface) == 0) {
            strncpy(g_tx_sigs[i].sig, sig, sizeof(g_tx_sigs[i].sig) - 1);
            pthread_mutex_unlock(&g_sb_lock);
            return;
        }
    }
    if (g_tx_sig_count < SB_MAX_SIGS) {
        SbTxSigEntry *e = &g_tx_sigs[g_tx_sig_count++];
        strncpy(e->iface, iface, sizeof(e->iface) - 1);
        e->code = code;
        strncpy(e->sig, sig, sizeof(e->sig) - 1);
    } else {
        static int s_warned;
        if (!s_warned) {
            s_warned = 1;
            __android_log_print(ANDROID_LOG_WARN, SB_TAG,
                                "SB_MAX_SIGS (%d) reached; dropping %s tx=%d",
                                SB_MAX_SIGS, iface, code);
        }
    }
    pthread_mutex_unlock(&g_sb_lock);
}

SB_HIDDEN const char *sb_lookup_tx_sig(const char *iface, int32_t code) {
    if (!iface || code <= 0) return NULL;
    for (size_t i = 0; i < g_tx_sig_count; ++i) {
        if (g_tx_sigs[i].code == code && strcmp(g_tx_sigs[i].iface, iface) == 0) {
            return g_tx_sigs[i].sig;
        }
    }
    return NULL;
}

static SbPreHookFn find_pre_hook(const char *iface, int32_t code) {
    for (size_t i = 0; i < g_pre_hook_count; ++i) {
        if (g_pre_hooks[i].code == code && strcmp(g_pre_hooks[i].iface, iface) == 0) {
            return g_pre_hooks[i].fn;
        }
    }
    return NULL;
}

static SbPostHookFn find_post_hook(const char *iface, int32_t code) {
    for (size_t i = 0; i < g_post_hook_count; ++i) {
        if (g_post_hooks[i].code == code && strcmp(g_post_hooks[i].iface, iface) == 0) {
            return g_post_hooks[i].fn;
        }
    }
    return NULL;
}

static void *sb_on_create(void *args) { return args; }
static void sb_on_destroy(void *user_data) { (void)user_data; }

static binder_status_t sb_remote_on_transact(AIBinder *b, transaction_code_t c,
                                             const AParcel *in, AParcel *out) {
    (void)b; (void)c; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

static binder_status_t sb_node_on_transact(AIBinder *binder, transaction_code_t code,
                                           const AParcel *in, AParcel *out) {
    SbBinderNode *node = (SbBinderNode *)AIBinder_getUserData(binder);
    if (!node || !node->remote) return STATUS_FAILED_TRANSACTION;
    if (code == SB_TX_INTERFACE) {
        AParcel_writeString(out, node->iface_desc, (int32_t)strlen(node->iface_desc));
        return STATUS_OK;
    }
    if (code == SB_TX_DUMP) return STATUS_OK;
    if (code == SB_TX_SHELL_CMD) return STATUS_UNKNOWN_ERROR;

    int did_attach = 0;
    JNIEnv *env = sb_acquire_env(&did_attach);
    if (!env) return STATUS_FAILED_TRANSACTION;
    if ((*env)->PushLocalFrame(env, 48) < 0) {
        sb_log_clear_exc(env, "sb PushLocalFrame");
        sb_release_env(did_attach);
        return STATUS_NO_MEMORY;
    }

    int32_t start_pos = AParcel_getDataPosition(in);
    AParcel *fwd = NULL;
    binder_status_t rc = STATUS_OK;
    SbPreHookFn pre = find_pre_hook(node->iface_desc, (int32_t)code);
    SbPostHookFn post = find_post_hook(node->iface_desc, (int32_t)code);

    if (pre) {
        AParcel *pre_fwd = NULL;
        if (AIBinder_prepareTransaction(node->remote, &pre_fwd) == STATUS_OK && pre_fwd) {
            int prc = pre(env, node, code, in, start_pos, pre_fwd, out);
            if (prc == 1) {
                AParcel_delete(pre_fwd);
                (*env)->PopLocalFrame(env, NULL);
                sb_release_env(did_attach);
                return STATUS_OK;
            } else if (prc == 2) {
                fwd = pre_fwd;
            } else if (prc < 0) {
                AParcel_delete(pre_fwd);
                (*env)->PopLocalFrame(env, NULL);
                sb_release_env(did_attach);
                return (binder_status_t)prc;
            } else {
                AParcel_delete(pre_fwd);
                AParcel_setDataPosition(in, start_pos);
            }
        }
    }

    if (!fwd && node->is_provider) {
        AParcel *cp_fwd = NULL;
        if (AIBinder_prepareTransaction(node->remote, &cp_fwd) == STATUS_OK && cp_fwd) {
            if (sb_rewrite_leading_attr_or_pkg(env, node, code, in, start_pos, cp_fwd, out)) {
                fwd = cp_fwd;
            } else {
                AParcel_delete(cp_fwd);
                AParcel_setDataPosition(in, start_pos);
            }
        }
    }

    if (!fwd) {
        const char *sig = sb_lookup_tx_sig(node->iface_desc, (int32_t)code);
        if (sig && (strstr(sig, "String;") || strstr(sig, "AttributionSource") ||
                    strstr(sig, "Landroid/os/IBinder;"))) {
            AParcel *rw_fwd = NULL;
            if (AIBinder_prepareTransaction(node->remote, &rw_fwd) == STATUS_OK && rw_fwd) {
                if (sb_rewrite_request_by_sig(env, node, code, sig, in, start_pos, rw_fwd)) {
                    fwd = rw_fwd;
                } else {
                    AParcel_delete(rw_fwd);
                    AParcel_setDataPosition(in, start_pos);
                }
            }
        }
    }

    if (!fwd) {
        rc = AIBinder_prepareTransaction(node->remote, &fwd);
        if (rc != STATUS_OK || !fwd) {
            (*env)->PopLocalFrame(env, NULL);
            sb_release_env(did_attach);
            return rc == STATUS_OK ? STATUS_FAILED_TRANSACTION : rc;
        }
        if (!sb_copy_tail(env, in, start_pos, fwd)) {
            AParcel_delete(fwd);
            (*env)->PopLocalFrame(env, NULL);
            sb_release_env(did_attach);
            return STATUS_FAILED_TRANSACTION;
        }
    }

    if (!post) {
        rc = sb_transact_and_copy(env, node->iface_desc, node->remote, code, &fwd, out);
    } else {
        int has_reply = (out != NULL && sb_aparcel_native_ptr(out) != 0);
        AParcel *remote_reply = NULL;
        rc = AIBinder_transact(node->remote, code, &fwd, &remote_reply,
                               has_reply ? 0 : FLAG_ONEWAY);
        if (rc == STATUS_OK && has_reply && remote_reply) {
            int handled = post(env, node, code, in, start_pos, remote_reply, out);
            if (handled < 0) {
                rc = STATUS_FAILED_TRANSACTION;
            } else if (handled == 0 && !sb_copy_reply(env, remote_reply, out)) {
                rc = STATUS_FAILED_TRANSACTION;
            }
        }
        if (remote_reply) AParcel_delete(remote_reply);
    }

    (*env)->PopLocalFrame(env, NULL);
    sb_release_env(did_attach);
    return rc;
}

static int verify_aparcel_bridge(JNIEnv *env, AIBinder *remote) {
    pthread_mutex_lock(&g_sb_lock);
    if (g_bridge_verified) {
        int ok = g_bridge_verified > 0;
        pthread_mutex_unlock(&g_sb_lock);
        return ok;
    }
    pthread_mutex_unlock(&g_sb_lock);

    AParcel *probe = NULL;
    binder_status_t st = AIBinder_prepareTransaction(remote, &probe);
    if (st != STATUS_OK || !probe) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder parcel bridge prepare failed: %d", st);
        pthread_mutex_lock(&g_sb_lock);
        g_bridge_verified = -1;
        pthread_mutex_unlock(&g_sb_lock);
        return 0;
    }
    int32_t pos = AParcel_getDataPosition(probe);
    st = AParcel_writeInt32(probe, PARCEL_BRIDGE_MAGIC);
    jint val = 0;
    int exc = 0;
    if (st == STATUS_OK) {
        jlong saved = 0;
        jobject jp = sb_wrap_parcel(env, probe, &saved);
        if (jp) {
            (*env)->CallVoidMethod(env, jp, g_sb_jni.parcel_set_data_pos, (jint)pos);
            val = (*env)->CallIntMethod(env, jp, g_sb_jni.parcel_read_int);
            exc = (*env)->ExceptionCheck(env);
            if (exc) (*env)->ExceptionClear(env);
            sb_unwrap_parcel(env, jp, saved);
        }
    }
    AParcel_delete(probe);
    int ok = (st == STATUS_OK && !exc && val == PARCEL_BRIDGE_MAGIC);
    pthread_mutex_lock(&g_sb_lock);
    g_bridge_verified = ok ? 1 : -1;
    pthread_mutex_unlock(&g_sb_lock);
    if (ok) {
        __android_log_print(ANDROID_LOG_INFO, SB_TAG, "AIBinder parcel bridge self-test OK");
    } else {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder parcel bridge self-test FAILED (st=%d exc=%d val=0x%x)",
                            st, exc, (unsigned int)val);
    }
    return ok;
}

SB_HIDDEN SbBinderNode *sb_wrap_binder_node(JNIEnv *env, const char *svc_name,
                                            const char *iface_desc, AIBinder *remote,
                                            int is_provider) {
    if (!remote || !iface_desc || !sb_init_jni(env)) {
        return NULL;
    }
    pthread_mutex_lock(&g_sb_lock);
    AIBinder_Class *existing_remote_cls = NULL;
    AIBinder_Class *existing_proxy_cls = NULL;
    SbBinderNode *slot = NULL;
    for (size_t i = 0; i < SB_MAX_NODES; ++i) {
        if (g_nodes[i].in_use) {
            if (g_nodes[i].proxy && g_nodes[i].remote == remote &&
                strcmp(g_nodes[i].iface_desc, iface_desc) == 0) {
                SbBinderNode *hit = &g_nodes[i];
                pthread_mutex_unlock(&g_sb_lock);
                return hit;
            }
            if (!existing_remote_cls && g_nodes[i].remote_cls && g_nodes[i].proxy_cls &&
                strcmp(g_nodes[i].iface_desc, iface_desc) == 0) {
                existing_remote_cls = g_nodes[i].remote_cls;
                existing_proxy_cls = g_nodes[i].proxy_cls;
            }
        } else if (!g_nodes[i].reserved && !slot) {
            slot = &g_nodes[i];
        }
    }
    if (!slot) {
        pthread_mutex_unlock(&g_sb_lock);
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG, "AIBinder node table full for %s", iface_desc);
        return NULL;
    }
    memset(slot, 0, sizeof(*slot));
    slot->reserved = 1;
    slot->is_provider = is_provider;
    strncpy(slot->svc_name, svc_name ? svc_name : "", sizeof(slot->svc_name) - 1);
    strncpy(slot->iface_desc, iface_desc, sizeof(slot->iface_desc) - 1);
    pthread_mutex_unlock(&g_sb_lock);

    AIBinder_Class *remote_cls = existing_remote_cls
        ? existing_remote_cls
        : AIBinder_Class_define(slot->iface_desc, sb_on_create, sb_on_destroy, sb_remote_on_transact);
    AIBinder_Class *proxy_cls = existing_proxy_cls
        ? existing_proxy_cls
        : AIBinder_Class_define(slot->iface_desc, sb_on_create, sb_on_destroy, sb_node_on_transact);
    if (!remote_cls || !proxy_cls || !AIBinder_associateClass(remote, remote_cls)) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder_associateClass failed for %s (svc=%s)",
                            iface_desc, svc_name ? svc_name : "");
        pthread_mutex_lock(&g_sb_lock);
        slot->reserved = 0;
        pthread_mutex_unlock(&g_sb_lock);
        return NULL;
    }
    if (!verify_aparcel_bridge(env, remote)) {
        pthread_mutex_lock(&g_sb_lock);
        slot->reserved = 0;
        pthread_mutex_unlock(&g_sb_lock);
        return NULL;
    }
    AIBinder_incStrong(remote);
    AIBinder *proxy = AIBinder_new(proxy_cls, slot);
    if (!proxy) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG,
                            "AIBinder_new proxy failed for %s", iface_desc);
        AIBinder_decStrong(remote);
        pthread_mutex_lock(&g_sb_lock);
        slot->reserved = 0;
        pthread_mutex_unlock(&g_sb_lock);
        return NULL;
    }
    pthread_mutex_lock(&g_sb_lock);
    slot->remote_cls = remote_cls;
    slot->proxy_cls = proxy_cls;
    slot->remote = remote;
    slot->proxy = proxy;
    slot->in_use = 1;
    slot->reserved = 0;
    pthread_mutex_unlock(&g_sb_lock);
    return slot;
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeInit(
        JNIEnv *env, jclass clazz, jstring guest_pkg, jstring host_pkg) {
    (void)clazz;
    if (!g_vm) (*env)->GetJavaVM(env, &g_vm);
    const char *gp = guest_pkg ? (*env)->GetStringUTFChars(env, guest_pkg, NULL) : NULL;
    const char *hp = host_pkg ? (*env)->GetStringUTFChars(env, host_pkg, NULL) : NULL;
    sb_set_packages(gp, hp);
    if (gp) (*env)->ReleaseStringUTFChars(env, guest_pkg, gp);
    if (hp) (*env)->ReleaseStringUTFChars(env, host_pkg, hp);
    sb_init_jni(env);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeSetHostToken(
        JNIEnv *env, jclass clazz, jobject token) {
    (void)clazz;
    sb_set_host_token(env, token);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeRegisterTxSig(
        JNIEnv *env, jclass clazz, jstring iface, jint code, jstring sig) {
    (void)clazz;
    const char *ic = iface ? (*env)->GetStringUTFChars(env, iface, NULL) : NULL;
    const char *sc = sig ? (*env)->GetStringUTFChars(env, sig, NULL) : NULL;
    if (ic && sc) sb_register_tx_sig(ic, (int32_t)code, sc);
    if (ic) (*env)->ReleaseStringUTFChars(env, iface, ic);
    if (sc) (*env)->ReleaseStringUTFChars(env, sig, sc);
}

JNIEXPORT void JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeInstallHooks(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    if (!sb_init_jni(env)) return;
    pthread_mutex_lock(&g_sb_lock);
    int already = g_hooks_installed;
    g_hooks_installed = 1;
    pthread_mutex_unlock(&g_sb_lock);
    if (already) return;
    sb_install_pm_hooks(env);
    sb_install_window_session_hooks(env);
    sb_install_activity_hooks(env);
    sb_install_broadcast_hooks(env);
    sb_install_provider_hooks(env);
    sb_install_service_hooks(env);
    sb_install_pending_intent_hooks(env);
}

JNIEXPORT jobject JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeWrapService(
        JNIEnv *env, jclass clazz, jstring svc_name, jstring iface_desc,
        jobject real_binder, jboolean is_provider) {
    (void)clazz;
    if (!real_binder || !iface_desc) return NULL;
    if (!g_vm) (*env)->GetJavaVM(env, &g_vm);
    AIBinder *remote = AIBinder_fromJavaBinder(env, real_binder);
    if (!remote) return NULL;
    const char *sn = svc_name ? (*env)->GetStringUTFChars(env, svc_name, NULL) : NULL;
    const char *id = (*env)->GetStringUTFChars(env, iface_desc, NULL);
    SbBinderNode *node = id ? sb_wrap_binder_node(env, sn, id, remote, is_provider ? 1 : 0) : NULL;
    if (sn) (*env)->ReleaseStringUTFChars(env, svc_name, sn);
    if (id) (*env)->ReleaseStringUTFChars(env, iface_desc, id);
    AIBinder_decStrong(remote);
    if (!node || !node->proxy) return NULL;
    return AIBinder_toJavaBinder(env, node->proxy);
}

static void *vtoken_on_create(void *args) {
    return args;
}

static void vtoken_on_destroy(void *user_data) {
    (void)user_data;
}

static binder_status_t vtoken_on_transact(AIBinder *binder, transaction_code_t code,
                                          const AParcel *in, AParcel *out) {
    (void)binder; (void)code; (void)in; (void)out;
    return STATUS_UNKNOWN_TRANSACTION;
}

JNIEXPORT jobject JNICALL Java_com_xrdroid_sandbox_SandboxBinderBridge_nativeNewVirtualToken(
        JNIEnv *env, jclass clazz) {
    (void)clazz;
    pthread_mutex_lock(&g_sb_lock);
    if (!g_vtoken_cls) {
        g_vtoken_cls = AIBinder_Class_define("xrdroid.virtual.ActivityToken",
                                             vtoken_on_create, vtoken_on_destroy,
                                             vtoken_on_transact);
    }
    AIBinder_Class *cls = g_vtoken_cls;
    pthread_mutex_unlock(&g_sb_lock);
    if (!cls) return NULL;
    AIBinder *b = AIBinder_new(cls, NULL);
    if (!b) return NULL;
    jobject jb = AIBinder_toJavaBinder(env, b);
    AIBinder_decStrong(b);
    return jb;
}
