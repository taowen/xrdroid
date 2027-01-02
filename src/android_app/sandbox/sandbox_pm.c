// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder pre-hooks for android.content.pm.IPackageManager.
// Serves full guest PackageInfo (including signing certificates), ApplicationInfo,
// ActivityInfo, ProviderInfo, ServiceInfo, ReceiverInfo, ResolveInfo,
// InstallSourceInfo ("com.oculus.ocms"), installer name, UID, and checkPermission.
// Host package queries pass straight through untouched!

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <ctype.h>
#include <string.h>
#include <unistd.h>

#define PM_IFACE "android.content.pm.IPackageManager"
#define PM_STUB  "android/content/pm/IPackageManager$Stub"
#define PM_INSTALLER "com.oculus.ocms"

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

static int jstring_matches(JNIEnv *env, jstring s, int (*predicate)(const char *)) {
    if (!s) return 0;
    const char *u = (*env)->GetStringUTFChars(env, s, NULL);
    if (!u) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return 0;
    }
    int matched = predicate(u);
    (*env)->ReleaseStringUTFChars(env, s, u);
    return matched;
}

static int jstring_is_gate_package(JNIEnv *env, jstring s) {
    return jstring_matches(env, s, sb_is_gate_package);
}

static int jstring_is_gate_authority(JNIEnv *env, jstring s) {
    return jstring_matches(env, s, sb_is_gate_authority);
}

// Inspects a PM reply carrying an exception code followed by one optional
// Parcelable: returns 1 when the call threw or yielded no object. creator is
// the Parcelable.Creator used to read the object, or NULL to only check the
// parcelable presence flag.
static int reply_missing_parcelable(JNIEnv *env, const AParcel *reply, jobject creator) {
    jlong saved = 0;
    jobject jrep = sb_wrap_parcel(env, reply, &saved);
    if (!jrep) return 1;
    (*env)->CallVoidMethod(env, jrep, g_sb_jni.parcel_set_data_pos, (jint)0);
    jint ex = (*env)->CallIntMethod(env, jrep, g_sb_jni.parcel_read_int);
    int missing = 1;
    if (!(*env)->ExceptionCheck(env) && ex == 0) {
        if (creator) {
            jobject obj = (*env)->CallObjectMethod(env, jrep, g_sb_jni.parcel_read_typed_object,
                                                   creator);
            if (!(*env)->ExceptionCheck(env) && obj) {
                missing = 0;
                (*env)->DeleteLocalRef(env, obj);
            }
        } else {
            jint present = (*env)->CallIntMethod(env, jrep, g_sb_jni.parcel_read_int);
            if (!(*env)->ExceptionCheck(env) && present != 0) missing = 0;
        }
    }
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jrep, saved);
    return missing;
}

static int pm_post_gate_package(JNIEnv *env, const AParcel *in, int32_t start_pos,
                                const AParcel *remote_reply, AParcel *out, int versioned, int app) {
    jstring pkg = read_pkg_arg(env, in, start_pos, versioned);
    if (!jstring_is_gate_package(env, pkg)) {
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
        return 0;
    }
    // A real companion app installed on the device answers first and keeps its
    // own data; the gate stub only fills in when the lookup failed.
    if (!reply_missing_parcelable(env, remote_reply, NULL)) {
        (*env)->DeleteLocalRef(env, pkg);
        return 0;
    }
    jmethodID mid = app ? g_sb_jni.gate_app_info : g_sb_jni.gate_pkg_info;
    jobject obj = (mid && g_sb_jni.gate_cls)
        ? (*env)->CallStaticObjectMethod(env, g_sb_jni.gate_cls, mid, pkg) : NULL;
    int handled = 0;
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, app ? "gate applicationInfo" : "gate packageInfo");
    } else if (obj) {
        handled = sb_write_typed_reply(env, out, obj) ? 1 : -1;
        (*env)->DeleteLocalRef(env, obj);
    }
    (*env)->DeleteLocalRef(env, pkg);
    return handled;
}

static int pm_post_get_pkg_info(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp,
                                const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c;
    return pm_post_gate_package(env, in, sp, remote_reply, out, 0, 0);
}

static int pm_post_get_pkg_info_ver(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp,
                                    const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c;
    return pm_post_gate_package(env, in, sp, remote_reply, out, 1, 0);
}

static int pm_post_get_app_info(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp,
                                const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c;
    return pm_post_gate_package(env, in, sp, remote_reply, out, 0, 1);
}

static int pm_post_resolve_provider(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp,
                                    const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c;
    jstring authority = read_pkg_arg(env, in, sp, 0);
    if (!jstring_is_gate_authority(env, authority)) {
        if (authority) (*env)->DeleteLocalRef(env, authority);
        return 0;
    }
    int need_gate = !g_sb_jni.prov_info_creator ||
                    reply_missing_parcelable(env, remote_reply, g_sb_jni.prov_info_creator);
    int handled = 0;
    if (need_gate && g_sb_jni.gate_cls && g_sb_jni.gate_prov_info) {
        jobject info = (*env)->CallStaticObjectMethod(env, g_sb_jni.gate_cls,
                                                      g_sb_jni.gate_prov_info, authority);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "gate resolveContentProvider");
        } else if (info) {
            handled = sb_write_typed_reply(env, out, info) ? 1 : -1;
            (*env)->DeleteLocalRef(env, info);
        }
    }
    (*env)->DeleteLocalRef(env, authority);
    return handled;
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
    if (!pkg) return 0;
    int is_guest = sb_jstring_equals(env, pkg, sb_guest_pkg());
    (*env)->DeleteLocalRef(env, pkg);
    if (!is_guest) return 0;
    jobject pi = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                g_sb_jni.ps_get_pkg_info, (jlong)0);
    if ((*env)->ExceptionCheck(env) || !pi) {
        sb_log_clear_exc(env, "ps_get_pkg_info");
        return 0;
    }
    int ok = sb_write_typed_reply(env, out, pi);
    (*env)->DeleteLocalRef(env, pi);
    return ok ? 1 : -1;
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
    if (!pkg) return 0;
    int is_guest = sb_jstring_equals(env, pkg, sb_guest_pkg());
    (*env)->DeleteLocalRef(env, pkg);
    if (!is_guest) return 0;
    jobject ai = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                g_sb_jni.ps_get_app_info, (jlong)0);
    if ((*env)->ExceptionCheck(env) || !ai) {
        sb_log_clear_exc(env, "ps_get_app_info");
        return 0;
    }
    int ok = sb_write_typed_reply(env, out, ai);
    (*env)->DeleteLocalRef(env, ai);
    return ok ? 1 : -1;
}

static int pm_on_get_component(JNIEnv *env, const AParcel *in, int32_t start_pos,
                               AParcel *out, jmethodID lookup_mid) {
    if (!lookup_mid) return 0;
    jstring pkg = NULL, cls = NULL;
    if (!read_component_arg(env, in, start_pos, &pkg, &cls)) return 0;
    int is_guest = sb_jstring_equals(env, pkg, sb_guest_pkg());
    (*env)->DeleteLocalRef(env, pkg);
    if (!is_guest) {
        (*env)->DeleteLocalRef(env, cls);
        return 0;
    }
    jobject info = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls, lookup_mid, cls);
    (*env)->DeleteLocalRef(env, cls);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm component lookup");
        return 0;
    }
    if (!info) return 0;
    int ok = sb_write_typed_reply(env, out, info);
    (*env)->DeleteLocalRef(env, info);
    return ok ? 1 : -1;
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
    if (!pkg) return 0;
    int is_guest = sb_jstring_equals(env, pkg, sb_guest_pkg());
    (*env)->DeleteLocalRef(env, pkg);
    if (!is_guest) return 0;
    return sb_write_string_reply(env, out, PM_INSTALLER) ? 1 : -1;
}

static int pm_on_get_install_source(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.ps_make_install_source) return 0;
    jstring pkg = read_pkg_arg(env, in, sp, 0);
    if (!pkg) return 0;
    int is_guest = sb_jstring_equals(env, pkg, sb_guest_pkg());
    (*env)->DeleteLocalRef(env, pkg);
    if (!is_guest) return 0;
    jobject isi = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                 g_sb_jni.ps_make_install_source);
    if ((*env)->ExceptionCheck(env) || !isi) {
        sb_log_clear_exc(env, "makeInstallSourceInfo");
        return 0;
    }
    int ok = sb_write_typed_reply(env, out, isi);
    (*env)->DeleteLocalRef(env, isi);
    return ok ? 1 : -1;
}

static int pm_on_get_uid(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                         const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jstring pkg = read_pkg_arg(env, in, sp, 0);
    if (!pkg) return 0;
    int matched = sb_jstring_equals(env, pkg, sb_guest_pkg()) ||
                  jstring_is_gate_package(env, pkg);
    (*env)->DeleteLocalRef(env, pkg);
    return matched ? (sb_write_int_reply(out, (int32_t)getuid()) ? 1 : -1) : 0;
}

static int read_leading_uid(const AParcel *in, int32_t sp, int32_t *out_uid) {
    AParcel_setDataPosition(in, sp);
    int32_t uid = -1;
    int ok = (AParcel_readInt32(in, &uid) == STATUS_OK);
    AParcel_setDataPosition(in, sp);
    if (ok && out_uid) *out_uid = uid;
    return ok;
}

static int pm_on_get_packages_for_uid(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                      const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    int32_t uid = -1;
    if (!read_leading_uid(in, sp, &uid) || uid != (int32_t)getuid() || !sb_guest_pkg()[0]) return 0;
    return sb_write_string_array_reply(env, out, sb_guest_pkg()) ? 1 : -1;
}

static int pm_on_get_name_for_uid(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                  const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    int32_t uid = -1;
    if (!read_leading_uid(in, sp, &uid) || uid != (int32_t)getuid() || !sb_guest_pkg()[0]) return 0;
    return sb_write_string_reply(env, out, sb_guest_pkg()) ? 1 : -1;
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

static int pm_on_intent_lookup(JNIEnv *env, const AParcel *in, int32_t sp, AParcel *out,
                               jmethodID mid, const char *tag) {
    if (!g_sb_jni.intent_creator || !mid) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject intent = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                              g_sb_jni.intent_creator);
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!intent) return 0;
    jobject result = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls, mid, intent);
    (*env)->DeleteLocalRef(env, intent);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, tag);
        return 0;
    }
    if (!result) return 0;
    int ok = sb_write_typed_reply(env, out, result);
    (*env)->DeleteLocalRef(env, result);
    return ok ? 1 : -1;
}

static int pm_on_resolve_intent(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_intent_lookup(env, in, sp, out, g_sb_jni.ps_resolve_intent, "pm_on_resolve_intent");
}

static int pm_on_query_intent_acts(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_intent_lookup(env, in, sp, out, g_sb_jni.ps_query_intent_acts, "pm_on_query_intent_acts");
}

static int pm_on_resolve_provider(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                  const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.ps_find_prov_by_auth) return 0;
    jstring authority = read_pkg_arg(env, in, sp, 0);
    if (!authority) return 0;
    jobject info = (*env)->CallStaticObjectMethod(env, g_sb_jni.pkg_store_cls,
                                                  g_sb_jni.ps_find_prov_by_auth, authority);
    (*env)->DeleteLocalRef(env, authority);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm_on_resolve_provider");
        return 0;
    }
    if (!info) return 0;
    int ok = sb_write_typed_reply(env, out, info);
    (*env)->DeleteLocalRef(env, info);
    return ok ? 1 : -1;
}

static int pm_on_resolve_service(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                 const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_intent_lookup(env, in, sp, out, g_sb_jni.ps_resolve_service, "pm_on_resolve_service");
}

static int pm_on_query_intent_svcs(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_intent_lookup(env, in, sp, out, g_sb_jni.ps_query_intent_svcs, "pm_on_query_intent_svcs");
}

static int pm_on_query_intent_rcvs(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_intent_lookup(env, in, sp, out, g_sb_jni.ps_query_intent_rcvs, "pm_on_query_intent_rcvs");
}

static int pm_on_query_intent_provs(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    return pm_on_intent_lookup(env, in, sp, out, g_sb_jni.ps_query_intent_provs, "pm_on_query_intent_provs");
}

static int is_guest_or_host_pkg(JNIEnv *env, jstring pkg, int *is_guest) {
    if (is_guest) *is_guest = 0;
    if (!pkg) return 0;
    if (sb_jstring_equals(env, pkg, sb_guest_pkg())) {
        if (is_guest) *is_guest = 1;
        return 1;
    }
    return sb_jstring_equals(env, pkg, sb_host_pkg());
}

static int pm_write_bool_array_reply(JNIEnv *env, AParcel *out, jsize len) {
    if (!out || !sb_aparcel_native_ptr(out) || !g_sb_jni.parcel_write_bool_arr) return 0;
    jbooleanArray arr = (*env)->NewBooleanArray(env, len);
    if (!arr) { (*env)->ExceptionClear(env); return 0; }
    if (len > 0) {
        jboolean tr = JNI_TRUE;
        for (jsize i = 0; i < len; ++i) {
            (*env)->SetBooleanArrayRegion(env, arr, i, 1, &tr);
        }
    }
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    int ok = 0;
    if (jout) {
        (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
        (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_bool_arr, arr);
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) sb_log_clear_exc(env, "pm_write_bool_array_reply");
        sb_unwrap_parcel(env, jout, saved);
        AParcel_setDataPosition(out, 0);
    }
    (*env)->DeleteLocalRef(env, arr);
    return ok;
}

static int pm_on_can_package_query(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                   const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c;
    if (!g_sb_jni.parcel_create_str_arr || !g_sb_jni.parcel_write_str_arr) return 0;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    jstring src = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    if ((*env)->ExceptionCheck(env) || !src) {
        (*env)->ExceptionClear(env);
        if (src) (*env)->DeleteLocalRef(env, src);
        sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }
    jint pos_after_src = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    int src_is_guest = 0;
    int src_self = is_guest_or_host_pkg(env, src, &src_is_guest);

    // Android 14-16: canPackageQuery(String src, String[] targets, int userId) -> boolean[].
    jobjectArray targets = (jobjectArray)(*env)->CallObjectMethod(
        env, jin, g_sb_jni.parcel_create_str_arr);
    if (!(*env)->ExceptionCheck(env) && targets) {
        jint after_targets = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
        jsize len = (*env)->GetArrayLength(env, targets);
        int all_self = src_self;
        int any_guest = src_is_guest;
        for (jsize i = 0; i < len; ++i) {
            jstring t = (jstring)(*env)->GetObjectArrayElement(env, targets, i);
            int t_guest = 0;
            int t_self = is_guest_or_host_pkg(env, t, &t_guest);
            if (!t_self) all_self = 0;
            if (t_guest) any_guest = 1;
            if (t) (*env)->DeleteLocalRef(env, t);
        }
        if (all_self) {
            (*env)->DeleteLocalRef(env, targets);
            (*env)->DeleteLocalRef(env, src);
            sb_unwrap_parcel(env, jin, in_saved);
            return pm_write_bool_array_reply(env, out, len) ? 1 : -1;
        }
        int rewritten = 0;
        if (any_guest) {
            jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
            jobject jfwd = jhost ? sb_wrap_parcel(env, fwd, &fwd_saved) : NULL;
            if (jfwd) {
                (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string,
                                       src_is_guest ? jhost : src);
                for (jsize i = 0; i < len; ++i) {
                    jstring t = (jstring)(*env)->GetObjectArrayElement(env, targets, i);
                    if (t && sb_jstring_equals(env, t, sb_guest_pkg())) {
                        (*env)->SetObjectArrayElement(env, targets, i, jhost);
                    }
                    if (t) (*env)->DeleteLocalRef(env, t);
                }
                (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_str_arr, targets);
                if (in_size > after_targets) {
                    (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                           jin, after_targets, (jint)(in_size - after_targets));
                }
                rewritten = !(*env)->ExceptionCheck(env);
                if (!rewritten) sb_log_clear_exc(env, "pm_on_can_package_query arr");
                sb_unwrap_parcel(env, jfwd, fwd_saved);
            }
            if (jhost) (*env)->DeleteLocalRef(env, jhost);
        }
        (*env)->DeleteLocalRef(env, targets);
        (*env)->DeleteLocalRef(env, src);
        sb_unwrap_parcel(env, jin, in_saved);
        return rewritten ? 2 : 0;
    }
    (*env)->ExceptionClear(env);
    if (targets) (*env)->DeleteLocalRef(env, targets);

    // Fallback: canPackageQuery(String src, String target, int userId) -> boolean.
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, pos_after_src);
    jstring target = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
    if (!(*env)->ExceptionCheck(env) && target) {
        int tgt_is_guest = 0;
        int tgt_self = is_guest_or_host_pkg(env, target, &tgt_is_guest);
        (*env)->DeleteLocalRef(env, target);
        (*env)->DeleteLocalRef(env, src);
        sb_unwrap_parcel(env, jin, in_saved);
        if (src_self && tgt_self) {
            return sb_write_bool_reply(env, out, 1) ? 1 : -1;
        }
        return 0;
    }
    (*env)->ExceptionClear(env);
    if (target) (*env)->DeleteLocalRef(env, target);
    (*env)->DeleteLocalRef(env, src);
    sb_unwrap_parcel(env, jin, in_saved);
    return 0;
}

static int pm_on_set_comp_state(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.cn_creator || !g_sb_jni.ps_set_comp_state) return 0;
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject cn = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                          g_sb_jni.cn_creator);
    jint new_state = 0;
    jstring pkg = NULL, cls = NULL;
    int valid = 0;
    if (!(*env)->ExceptionCheck(env) && cn) {
        pkg = (jstring)(*env)->CallObjectMethod(env, cn, g_sb_jni.cn_get_pkg);
        cls = (jstring)(*env)->CallObjectMethod(env, cn, g_sb_jni.cn_get_cls);
        new_state = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        valid = !(*env)->ExceptionCheck(env) && pkg && cls;
        (*env)->DeleteLocalRef(env, cn);
    }
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jin, saved);
    if (!valid || !sb_jstring_equals(env, pkg, sb_guest_pkg())) {
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
        if (cls) (*env)->DeleteLocalRef(env, cls);
        return 0;
    }
    jboolean ok = (*env)->CallStaticBooleanMethod(env, g_sb_jni.pkg_store_cls,
                                                  g_sb_jni.ps_set_comp_state, cls, new_state);
    (*env)->DeleteLocalRef(env, pkg);
    (*env)->DeleteLocalRef(env, cls);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm_on_set_comp_state");
        return 0;
    }
    return ok ? (sb_write_empty_ok_reply(out) ? 1 : -1) : 0;
}

static int pm_on_get_comp_state(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    if (!g_sb_jni.ps_get_comp_state) return 0;
    jstring pkg = NULL, cls = NULL;
    if (!read_component_arg(env, in, sp, &pkg, &cls)) return 0;
    if (!sb_jstring_equals(env, pkg, sb_guest_pkg())) {
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
        if (cls) (*env)->DeleteLocalRef(env, cls);
        return 0;
    }
    jint state = (*env)->CallStaticIntMethod(env, g_sb_jni.pkg_store_cls,
                                             g_sb_jni.ps_get_comp_state, cls);
    (*env)->DeleteLocalRef(env, pkg);
    (*env)->DeleteLocalRef(env, cls);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "pm_on_get_comp_state");
        return 0;
    }
    if (state < 0) return 0;
    return sb_write_int_reply(out, (int32_t)state) ? 1 : -1;
}

static int pm_post_get_pkg_installer(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                     const AParcel *in, int32_t sp,
                                     const AParcel *remote_reply, AParcel *out) {
    (void)n; (void)c; (void)in; (void)sp;
    if (!g_sb_jni.bb_wrap_service) return 0;
    jlong saved = 0;
    jobject jrep = sb_wrap_parcel(env, remote_reply, &saved);
    if (!jrep) return 0;
    (*env)->CallVoidMethod(env, jrep, g_sb_jni.parcel_set_data_pos, (jint)0);
    jint ex = (*env)->CallIntMethod(env, jrep, g_sb_jni.parcel_read_int);
    jobject real_b = (!(*env)->ExceptionCheck(env) && ex == 0)
        ? (*env)->CallObjectMethod(env, jrep, g_sb_jni.parcel_read_strong_binder)
        : NULL;
    (*env)->ExceptionClear(env);
    sb_unwrap_parcel(env, jrep, saved);
    if (!real_b) return 0;

    int handled = 0;
    jstring jsvc = (*env)->NewStringUTF(env, "package_installer");
    jstring jiface = (*env)->NewStringUTF(env, "android.content.pm.IPackageInstaller");
    jobject wrapped = (*env)->CallStaticObjectMethod(
        env, g_sb_jni.binder_bridge_cls, g_sb_jni.bb_wrap_service, jsvc, jiface, real_b);
    if (jsvc) (*env)->DeleteLocalRef(env, jsvc);
    if (jiface) (*env)->DeleteLocalRef(env, jiface);
    if (!(*env)->ExceptionCheck(env) && wrapped) {
        jlong out_saved = 0;
        AParcel_setDataPosition(out, 0);
        jobject jout = sb_wrap_parcel(env, out, &out_saved);
        if (jout) {
            (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
            (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_strong_binder, wrapped);
            handled = !(*env)->ExceptionCheck(env);
            sb_unwrap_parcel(env, jout, out_saved);
            AParcel_setDataPosition(out, 0);
        }
        (*env)->DeleteLocalRef(env, wrapped);
    }
    (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, real_b);
    return handled;
}

static int pm_on_has_system_feature(JNIEnv *env, SbBinderNode *n, transaction_code_t c,
                                    const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)n; (void)c; (void)fwd;
    jstring feat = read_pkg_arg(env, in, sp, 0);
    if (!feat) return 0;
    const char *utf = (*env)->GetStringUTFChars(env, feat, NULL);
    int handled = 0;
    if (utf) {
        if (strcmp(utf, "oculus.software.vr.app.hybrid") == 0) {
            handled = sb_write_bool_reply(env, out, 1) ? 1 : -1;
        }
        (*env)->ReleaseStringUTFChars(env, feat, utf);
    } else if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, feat);
    return handled;
}

SB_HIDDEN void sb_install_pm_hooks(JNIEnv *env) {
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_hasSystemFeature"), pm_on_has_system_feature);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInfo"), pm_on_get_pkg_info);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInfoVersioned"), pm_on_get_pkg_info_ver);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getApplicationInfo"), pm_on_get_app_info);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getActivityInfo"), pm_on_get_act);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getProviderInfo"), pm_on_get_prov);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getServiceInfo"), pm_on_get_svc);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getReceiverInfo"), pm_on_get_rcv);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_resolveContentProvider"), pm_on_resolve_provider);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getInstallerPackageName"), pm_on_get_installer);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getInstallSourceInfo"), pm_on_get_install_source);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackageUid"), pm_on_get_uid);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackagesForUid"), pm_on_get_packages_for_uid);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getNameForUid"), pm_on_get_name_for_uid);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_checkPermission"), pm_on_check_perm);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_resolveIntent"), pm_on_resolve_intent);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_queryIntentActivities"), pm_on_query_intent_acts);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_resolveService"), pm_on_resolve_service);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_queryIntentServices"), pm_on_query_intent_svcs);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_queryIntentReceivers"), pm_on_query_intent_rcvs);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_queryIntentContentProviders"), pm_on_query_intent_provs);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_canPackageQuery"), pm_on_can_package_query);
    jint tx_cpq_arr = sb_resolve_tx(env, PM_STUB, "TRANSACTION_canPackageQueries");
    if (tx_cpq_arr > 0) sb_register_pre_hook(PM_IFACE, tx_cpq_arr, pm_on_can_package_query);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_setComponentEnabledSetting"), pm_on_set_comp_state);
    sb_register_pre_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getComponentEnabledSetting"), pm_on_get_comp_state);
    sb_register_post_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInfo"), pm_post_get_pkg_info);
    sb_register_post_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInfoVersioned"), pm_post_get_pkg_info_ver);
    sb_register_post_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getApplicationInfo"), pm_post_get_app_info);
    sb_register_post_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_resolveContentProvider"), pm_post_resolve_provider);
    sb_register_post_hook(PM_IFACE, sb_resolve_tx(env, PM_STUB, "TRANSACTION_getPackageInstaller"), pm_post_get_pkg_installer);
    __android_log_print(ANDROID_LOG_INFO, SB_TAG, "Installed native AIBinder IPackageManager hooks");
}
