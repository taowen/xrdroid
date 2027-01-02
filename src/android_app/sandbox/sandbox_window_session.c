// SPDX-License-Identifier: GPL-3.0-or-later
// Native AIBinder pre-hooks for android.view.IWindowSession.
// Rewrites guest LayoutParams.packageName -> hostPkg, virtual Activity
// LayoutParams.token -> StubActivity's real VR WindowToken (mToken), and
// mTitle / accessibilityTitle so PICO OS attaches the guest VR surface
// directly inside StubActivity's pvr.app.type=vr container.
// Ported from sanbuff-cpp vdesk_window_session.c.

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <string.h>

#define WS_IFACE "android.view.IWindowSession"
#define WS_STUB  "android/view/IWindowSession$Stub"

static int sig_has_seq(const char *sig) {
    if (!sig || sig[0] != '(') return 0;
    const char *semi = strchr(sig, ';');
    return semi && semi[1] == 'I';
}

static int is_ident_char(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
}

// Port of sanbuff-cpp vdesk_window_session.c FUN_002d18b8: rewrites
// "<guestPkg>/<activity>" and bounded package tokens in window titles.
static jstring replace_pkg_in_title(JNIEnv *env, jstring jstr, int *changed) {
    if (changed) *changed = 0;
    const char *pkg = sb_guest_pkg();
    const char *host = sb_host_pkg();
    if (!jstr || !pkg[0] || !host[0]) return jstr;
    const char *src = (*env)->GetStringUTFChars(env, jstr, NULL);
    if (!src) return jstr;
    if (!strstr(src, pkg)) {
        (*env)->ReleaseStringUTFChars(env, jstr, src);
        return jstr;
    }
    size_t pkg_len = strlen(pkg);
    size_t host_len = strlen(host);
    char out[512];
    size_t oi = 0;
    const char *p = src;
    int updated = 0;
    while (*p != '\0' && oi + 1 < sizeof(out)) {
        int match = (strncmp(p, pkg, pkg_len) == 0);
        if (match && p != src && is_ident_char((unsigned char)p[-1])) match = 0;
        if (match) {
            char next = p[pkg_len];
            if (next != '\0' && next != '/' && next != ':' && next != ' ' && next != '\t') {
                match = 0;
            }
        }
        if (match) {
            size_t n = (host_len < sizeof(out) - 1 - oi) ? host_len : (sizeof(out) - 1 - oi);
            memcpy(out + oi, host, n);
            oi += n;
            p += pkg_len;
            updated = 1;
        } else {
            out[oi++] = *p++;
        }
    }
    out[oi] = '\0';
    (*env)->ReleaseStringUTFChars(env, jstr, src);
    if (!updated) return jstr;
    jstring jnew = (*env)->NewStringUTF(env, out);
    if (jnew && changed) *changed = 1;
    return jnew ? jnew : jstr;
}

static int rewrite_title_field(JNIEnv *env, jobject lp, jfieldID fid) {
    if (!fid) return 0;
    jobject cs = (*env)->GetObjectField(env, lp, fid);
    if (!cs) { (*env)->ExceptionClear(env); return 0; }
    jclass cs_cls = (*env)->GetObjectClass(env, cs);
    jmethodID to_str = cs_cls ? (*env)->GetMethodID(env, cs_cls, "toString", "()Ljava/lang/String;") : NULL;
    jstring js = to_str ? (jstring)(*env)->CallObjectMethod(env, cs, to_str) : NULL;
    if (cs_cls) (*env)->DeleteLocalRef(env, cs_cls);
    (*env)->DeleteLocalRef(env, cs);
    if ((*env)->ExceptionCheck(env) || !js) {
        (*env)->ExceptionClear(env);
        return 0;
    }
    int changed = 0;
    jstring replaced = replace_pkg_in_title(env, js, &changed);
    if (changed && replaced) {
        (*env)->SetObjectField(env, lp, fid, replaced);
        (*env)->ExceptionClear(env);
    }
    if (replaced && replaced != js) (*env)->DeleteLocalRef(env, replaced);
    (*env)->DeleteLocalRef(env, js);
    return changed;
}

static int ws_on_add_or_relayout(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                                 const AParcel *in, int32_t sp, AParcel *fwd, AParcel *out) {
    (void)node; (void)out;
    if (!g_sb_jni.lp_creator || !g_sb_jni.lp_pkg_name || !sb_guest_pkg()[0]) return 0;
    const char *sig = sb_lookup_tx_sig(WS_IFACE, (int32_t)code);
    int has_seq = sig_has_seq(sig);

    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    if (!jin) return 0;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);

    jobject win_binder = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    jint seq = has_seq ? (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int) : 0;
    jobject lp = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                          g_sb_jni.lp_creator);
    jint after_lp = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    if ((*env)->ExceptionCheck(env) || !lp) {
        (*env)->ExceptionClear(env);
        if (win_binder) (*env)->DeleteLocalRef(env, win_binder);
        sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }

    int modified = 0;
    jstring pkg = (jstring)(*env)->GetObjectField(env, lp, g_sb_jni.lp_pkg_name);
    if (pkg && sb_jstring_equals(env, pkg, sb_guest_pkg())) {
        jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
        (*env)->SetObjectField(env, lp, g_sb_jni.lp_pkg_name, jhost);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        modified = 1;
    }
    if (pkg) (*env)->DeleteLocalRef(env, pkg);

    if (g_sb_jni.lp_token) {
        jobject tok = (*env)->GetObjectField(env, lp, g_sb_jni.lp_token);
        if (tok && sb_is_virtual_token(env, tok)) {
            jobject host_tok = sb_get_host_token(env, tok);
            if (host_tok) {
                (*env)->SetObjectField(env, lp, g_sb_jni.lp_token, host_tok);
                modified = 1;
            }
        }
        if (tok) (*env)->DeleteLocalRef(env, tok);
    }

    if (g_sb_jni.lp_type && g_sb_jni.lp_spatial_info && g_sb_jni.spatial_info_pkg) {
        jint win_type = (*env)->GetIntField(env, lp, g_sb_jni.lp_type);
        if (win_type == 2030 || win_type == 2037) {
            jobject sinfo = (*env)->GetObjectField(env, lp, g_sb_jni.lp_spatial_info);
            if (sinfo) {
                jstring jguest = (*env)->NewStringUTF(env, sb_guest_pkg());
                if (jguest) {
                    (*env)->SetObjectField(env, sinfo, g_sb_jni.spatial_info_pkg, jguest);
                    (*env)->DeleteLocalRef(env, jguest);
                    modified = 1;
                }
                (*env)->DeleteLocalRef(env, sinfo);
            }
            (*env)->ExceptionClear(env);
        }
    }

    modified |= rewrite_title_field(env, lp, g_sb_jni.lp_title);
    modified |= rewrite_title_field(env, lp, g_sb_jni.lp_a11y_title);

    int ok = 0;
    if (modified) {
        jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
        if (jfwd) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, win_binder);
            if (has_seq) (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_int, seq);
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, lp, (jint)0);
            if (in_size > after_lp) {
                (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                       jin, after_lp, (jint)(in_size - after_lp));
            }
            ok = !(*env)->ExceptionCheck(env);
            if (!ok) sb_log_clear_exc(env, "ws_on_add_or_relayout");
            sb_unwrap_parcel(env, jfwd, fwd_saved);
        }
    }

    (*env)->DeleteLocalRef(env, lp);
    if (win_binder) (*env)->DeleteLocalRef(env, win_binder);
    sb_unwrap_parcel(env, jin, in_saved);
    return ok ? 2 : 0;
}

SB_HIDDEN void sb_install_window_session_hooks(JNIEnv *env) {
    static const char *const k_methods[] = {
        "TRANSACTION_addToDisplay",
        "TRANSACTION_addToDisplayAsUser",
        "TRANSACTION_addToDisplayWithoutInputChannel",
        "TRANSACTION_relayout",
        "TRANSACTION_relayoutAsync",
    };
    int hooked = 0;
    for (size_t i = 0; i < sizeof(k_methods) / sizeof(k_methods[0]); ++i) {
        jint code = sb_resolve_tx(env, WS_STUB, k_methods[i]);
        if (code > 0) {
            sb_register_pre_hook(WS_IFACE, code, ws_on_add_or_relayout);
            ++hooked;
        }
    }
    __android_log_print(ANDROID_LOG_INFO, SB_TAG,
                        "Installed native AIBinder IWindowSession hooks (%d tx)", hooked);
}
