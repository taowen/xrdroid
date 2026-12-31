// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder pre-hooks for android.content.pm.IPackageManager.
// Serves full guest PackageInfo (including signing certificates), ApplicationInfo,
// ActivityInfo, ProviderInfo, ServiceInfo, ReceiverInfo, ResolveInfo,
// InstallSourceInfo ("com.oculus.ocms"), installer name, UID, and checkPermission.
// Host package queries pass straight through untouched!

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <string.h>
#include <unistd.h>

#define PM_IFACE "android.content.pm.IPackageManager"
#define PM_STUB  "android/content/pm/IPackageManager$Stub"
#define PM_INSTALLER "com.oculus.ocms"

static jint resolve_tx(JNIEnv *env, const char *stub, const char *field) {
    jclass cls = (*env)->FindClass(env, stub);
    if (!cls) { (*env)->ExceptionClear(env); return -1; }
    jfieldID fid = (*env)->GetStaticFieldID(env, cls, field, "I");
    jint v = fid ? (*env)->GetStaticIntField(env, cls, fid) : -1;
    (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, cls);
    return v;
}

static jstring read_pkg_arg(JNIEnv *env, const AParcel *in, int32_t start_pos, int versioned) {
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return NULL;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
    jstring pkg = NULL;
    if (versioned && g_sb_jni.vp_creator && g_sb_jni.vp_get_name) {
        jobject vp = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.vp_creator);
        if (!(*env)->ExceptionCheck(env) && vp) {
            pkg = (jstring)(*env)->CallObjectMethod(env, vp, g_sb_jni.vp_get_name);
            (*env)->DeleteLocalRef(env, vp);
        }
    } else {
        pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    }
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    AParcel_setDataPosition(in, start_pos);
    return pkg;
}

static int read_component_arg(JNIEnv *env, const AParcel *in, int32_t start_pos,
                              jstring *out_pkg, jstring *out_cls) {
    *out_pkg = NULL;
    *out_cls = NULL;
    if (!g_sb_jni.cn_creator) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
    jobject cn = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                          g_sb_jni.cn_creator);
    int ok = 0;
    if (!(*env)->ExceptionCheck(env) && cn) {
        *out_pkg = (jstring)(*env)->CallObjectMethod(env, cn, g_sb_jni.cn_get_pkg);
        *out_cls = (jstring)(*env)->CallObjectMethod(env, cn, g_sb_jni.cn_get_cls);
        ok = !(*env)->ExceptionCheck(env) && *out_pkg && *out_cls;
        (*env)->DeleteLocalRef(env, cn);
    }
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    AParcel_setDataPosition(in, start_pos);
    return ok;
}

static int pm_get_pkg_info_common(JNIEnv *env, const AParcel *in, int32_t start_pos,
                                  AParcel *out, int versioned) {
    jstring pkg = read_pkg_arg(env, in, start_pos, versioned);
    if (!pkg || !sb_jstring_equals(env, pkg, sb_guest_pkg())) return 0;
    jobject pi = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                g_sb_jni.ps_get_pkg_info, (jlong)0);
    if ((*env)->ExceptionCheck(env) || !pi) {
        sb_log_clear_exc(env, "ps_get_pkg_info");
        return 0;
    }
    return sb_write_typed_reply(env, out, pi) ? 1 : -1;
}

static int pm_on_get_pkg_info(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                              const AParcel *in, int32_t start_pos, AParcel *fwd, AParcel *out) {
    (void)node; (void)code; (void)fwd;
    return pm_get_pkg_info_common(env, in, start_pos, out, 0);
}

static int pm_on_get_pkg_info_ver(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                                  const AParcel *in, int32_t start_pos, AParcel *fwd, AParcel *out) {
    (void)node; (void)code; (void)fwd;
    return pm_get_pkg_info_common(env, in, start_pos, out, 1);
}

static int pm_on_get_app_info(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                              const AParcel *in, int32_t start_pos, AParcel *fwd, AParcel *out) {
    (void)node; (void)code; (void)fwd;
    jstring pkg = read_pkg_arg(env, in, start_pos, 0);
    if (!pkg || !sb_jstring_equals(env, pkg, sb_guest_pkg())) return 0;
    jobject ai = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                g_sb_jni.ps_get_app_info, (jlong)0);
    if ((*env)->ExceptionCheck(env) || !ai) {
        sb_log_clear_exc(env, "ps_get_app_info");
        return 0;
    }
    return sb_write_typed_reply(env, out, ai) ? 1 : -1;
}

static int pm_on_get_component(JNIEnv *env, const AParcel *in, int32_t start_pos,
                               AParcel *out, jmethodID lookup_mid) {
    if (!lookup_mid) return 0;
    jstring pkg = NULL, cls = NULL;
    if (!read_component_arg(env, in, start_pos, &pkg, &cls)) return 0;
    if (!sb_jstring_equals(env, pkg, sb_guest_pkg())) return 0;
    jobject info = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls, lookup_mid, cls);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm component lookup");
        return 0;
    }
    if (!info) return 0;
    return sb_write_typed_reply(env, out, info) ? 1 : -1;
}

static int pm_on_get_act(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                         const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_get_component(env, in, sp, out, g_sb_jni.ps_find_act_info);
}

static int pm_on_get_prov(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                          const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_get_component(env, in, sp, out, g_sb_jni.ps_find_prov_info);
}

static int pm_on_get_svc(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                         const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_get_component(env, in, sp, out, g_sb_jni.ps_find_svc_info);
}

static int pm_on_get_rcv(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                         const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_get_component(env, in, sp, out, g_sb_jni.ps_find_rcv_info);
}

static int pm_on_get_installer(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                               const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jstring pkg = read_pkg_arg(env, in, sp, 0);
    if (!pkg || !sb_jstring_equals(env, pkg, sb_guest_pkg())) return 0;
    return sb_write_string_reply(env, out, PM_INSTALLER) ? 1 : -1;
}

static int pm_on_get_install_source(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.ps_make_install_source) return 0;
    jstring pkg = read_pkg_arg(env, in, sp, 0);
    if (!pkg || !sb_jstring_equals(env, pkg, sb_guest_pkg())) return 0;
    jobject isi = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                 g_sb_jni.ps_make_install_source);
    if ((*env)->ExceptionCheck(env) || !isi) {
        sb_log_clear_exc(env, "makeInstallSourceInfo");
        return 0;
    }
    return sb_write_typed_reply(env, out, isi) ? 1 : -1;
}

static int pm_on_get_uid(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                         const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jstring pkg = read_pkg_arg(env, in, sp, 0);
    if (!pkg || !sb_jstring_equals(env, pkg, sb_guest_pkg())) return 0;
    return sb_write_int_reply(out, (int32_t)getuid()) ? 1 : -1;
}

static int pm_on_check_perm(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                            const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)out;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jstring perm = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    jint after = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    jint size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    if ((*env)->ExceptionCheck(env) || !pkg || !sb_jstring_equals(env, pkg, sb_guest_pkg())) {
        (*env)->ExceptionClear(env);
        sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }
    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jfwd) {
        jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, perm);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, jhost);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (size > after) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                   jin, after, (jint)(size - after));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) sb_log_clear_exc(env, "pm_on_check_perm");
        sb_unwrap_parcel(env, jfwd, fwd_saved);
    }
    sb_unwrap_parcel(env, jin, in_saved);
    return ok ? 2 : 0;
}

static int pm_on_resolve_intent(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.intent_creator || !g_sb_jni.ps_resolve_intent) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!intent) return 0;
    jobject ri = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                g_sb_jni.ps_resolve_intent, intent);
    (*env)->DeleteLocalRef(env, intent);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm_on_resolve_intent");
        return 0;
    }
    if (!ri) return 0;
    return sb_write_typed_reply(env, out, ri) ? 1 : -1;
}

static int pm_on_query_intent_acts(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.intent_creator || !g_sb_jni.ps_query_intent_acts) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!intent) return 0;
    jobject slice = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                   g_sb_jni.ps_query_intent_acts, intent);
    (*env)->DeleteLocalRef(env, intent);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm_on_query_intent_acts");
        return 0;
    }
    if (!slice) return 0;
    return sb_write_typed_reply(env, out, slice) ? 1 : -1;
}

SB_HIDDEN void sb_install_pm_hooks(JNIEnv *env) {
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInfo"), pm_on_get_pkg_info);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInfoVersioned"), pm_on_get_pkg_info_ver);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getApplicationInfo"), pm_on_get_app_info);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getActivityInfo"), pm_on_get_act);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getProviderInfo"), pm_on_get_prov);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getServiceInfo"), pm_on_get_svc);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getReceiverInfo"), pm_on_get_rcv);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getInstallerPackageName"), pm_on_get_installer);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getInstallSourceInfo"), pm_on_get_install_source);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_getPackageUid"), pm_on_get_uid);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_checkPermission"), pm_on_check_perm);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_resolveIntent"), pm_on_resolve_intent);
    sb_register_pre_hook(PM_IFACE, resolve_tx(env, PM_STUB, "TRANSACTION_queryIntentActivities"), pm_on_query_intent_acts);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder IPackageManager hooks");
}
