// SPDX-License-Identifier: GPL-3.0-or-later
// Generic signature-driven AParcel request rewriter & ContentProvider
// AttributionSource/callingPackage rewriter.
// Ported from sanbuff-cpp vdesk_binder_dispatch.c, vdesk_parcel_rewriter.c,
// and vdesk_attr_source.c.

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <stdio.h>
#include <string.h>

static const char *next_sig_token(const char *cursor, char *out, size_t cap) {
    if (!cursor || *cursor == '\0' || *cursor == ')') return NULL;
    const char *start = cursor;
    if (*cursor == '[') {
        while (*cursor == '[') ++cursor;
        if (*cursor == 'L') {
            while (*cursor && *cursor != ';') ++cursor;
            if (*cursor == ';') ++cursor;
        } else if (*cursor) {
            ++cursor;
        }
    } else if (*cursor == 'L') {
        while (*cursor && *cursor != ';') ++cursor;
        if (*cursor == ';') ++cursor;
    } else {
        ++cursor;
    }
    size_t len = (size_t)(cursor - start);
    if (len >= cap) len = cap - 1;
    memcpy(out, start, len);
    out[len] = '\0';
    return cursor;
}

// PICO OS treats VirtualDisplays without an "ns_" prefix as separate spatial
// panels; prefix guest VirtualDisplayConfig.mName so offscreen XR view surfaces
// (e.g. YouTube VR's DirectAndroidViewVirtualWindow) stay non-spatial.
static void rewrite_virtual_display_config(JNIEnv *env, jobject obj, int *modified) {
    jclass vd_cls = (*env)->GetObjectClass(env, obj);
    jfieldID name_fid = vd_cls ? (*env)->GetFieldID(env, vd_cls, "mName", "Ljava/lang/String;") : NULL;
    if (name_fid) {
        jstring jname = (jstring)(*env)->GetObjectField(env, obj, name_fid);
        if (jname) {
            const char *utf = (*env)->GetStringUTFChars(env, jname, NULL);
            if (utf) {
                int already = (utf[0] == 'n' || utf[0] == 'N') &&
                              (utf[1] == 's' || utf[1] == 'S') &&
                              utf[2] == '_';
                if (!already) {
                    char buf[256];
                    snprintf(buf, sizeof(buf), "ns_%s", utf);
                    jstring jnew = (*env)->NewStringUTF(env, buf);
                    if (jnew) {
                        (*env)->SetObjectField(env, obj, name_fid, jnew);
                        (*env)->DeleteLocalRef(env, jnew);
                        if (modified) *modified = 1;
                    }
                }
                (*env)->ReleaseStringUTFChars(env, jname, utf);
            }
            (*env)->DeleteLocalRef(env, jname);
        }
    }
    if (vd_cls) (*env)->DeleteLocalRef(env, vd_cls);
    (*env)->ExceptionClear(env);
}

static int rewrite_one_field(JNIEnv *env, jobject jin, jobject jfwd, const char *tok, int *modified) {
    if (strcmp(tok, "[Ljava/lang/String;") == 0) {
        if (!g_sb_jni.parcel_create_str_arr || !g_sb_jni.parcel_write_str_arr) return 0;
        jint pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
        jobjectArray arr = (jobjectArray)(*env)->CallObjectMethod(
            env, jin, g_sb_jni.parcel_create_str_arr);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, pos);
            return 0;
        }
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_str_arr, arr);
        int werr = (*env)->ExceptionCheck(env);
        if (werr) (*env)->ExceptionClear(env);
        if (arr) (*env)->DeleteLocalRef(env, arr);
        return werr ? -1 : 1;
    }
    if (strcmp(tok, "Ljava/lang/String;") == 0 || strcmp(tok, "Ljava/lang/CharSequence;") == 0) {
        // CharSequence wire format is polymorphic; stop structured rewriting and
        // copy the tail verbatim so leading package/token rewrites are kept.
        if (strcmp(tok, "Ljava/lang/CharSequence;") == 0) return 0;
        jstring s = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "rw readString");
            return -1;
        }
        int ch = 0;
        jstring out_s = s ? sb_replace_pkg_in_jstring(env, s, &ch) : NULL;
        if (ch && modified) *modified = 1;
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, out_s);
        if (out_s && out_s != s) (*env)->DeleteLocalRef(env, out_s);
        if (s) (*env)->DeleteLocalRef(env, s);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "Landroid/content/AttributionSource;") == 0 ||
        strcmp(tok, "Landroid/content/AttributionSourceState;") == 0) {
        if (!g_sb_jni.attr_state_creator || !g_sb_jni.attr_state_cls) return -1;
        jint pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
        // Android 16 throws SecurityException if AttributionSource.CREATOR runs outside a
        // Java Binder transaction; AttributionSourceState is wire-identical and plain AIDL.
        jobject obj = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                               g_sb_jni.attr_state_creator);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, pos);
            return -1;
        }
        if (obj && sb_rewrite_attr_source_obj(env, obj, 1) && modified) *modified = 1;
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, obj, (jint)0);
        if (obj) (*env)->DeleteLocalRef(env, obj);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "Landroid/os/IBinder;") == 0) {
        jobject b = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "rw readStrongBinder");
            return -1;
        }
        jobject out_b = b;
        if (b && sb_is_virtual_token(env, b)) {
            jobject host_tok = sb_get_host_token(env, b);
            if (host_tok) {
                out_b = host_tok;
                if (modified) *modified = 1;
            }
        }
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_strong_binder, out_b);
        if (b) (*env)->DeleteLocalRef(env, b);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "I") == 0 || strcmp(tok, "S") == 0 || strcmp(tok, "C") == 0) {
        jint v = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_int, v);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "J") == 0) {
        jlong v = (*env)->CallLongMethod(env, jin, g_sb_jni.parcel_read_long);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_long, v);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "Z") == 0) {
        jboolean v = (*env)->CallBooleanMethod(env, jin, g_sb_jni.parcel_read_bool);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_bool, v);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "B") == 0) {
        jbyte v = (*env)->CallByteMethod(env, jin, g_sb_jni.parcel_read_byte);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_byte, v);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "F") == 0) {
        jfloat v = (*env)->CallFloatMethod(env, jin, g_sb_jni.parcel_read_float);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_float, v);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    if (strcmp(tok, "D") == 0) {
        jdouble v = (*env)->CallDoubleMethod(env, jin, g_sb_jni.parcel_read_double);
        (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_double, v);
        return (*env)->ExceptionCheck(env) ? -1 : 1;
    }
    // Generic Parcelable passthrough via static CREATOR so subsequent String /
    // AttributionSource arguments (e.g. IConnectivityManager.getNetworkCapabilities)
    // still get rewritten cleanly.
    if (tok[0] == 'L') {
        size_t len = strlen(tok);
        if (len > 2 && tok[len - 1] == ';') {
            char cls_name[160];
            size_t n = len - 2;
            if (n >= sizeof(cls_name)) n = sizeof(cls_name) - 1;
            memcpy(cls_name, tok + 1, n);
            cls_name[n] = '\0';
            jclass pcls = (*env)->FindClass(env, cls_name);
            if (!pcls) {
                (*env)->ExceptionClear(env);
                return 0;
            }
            jfieldID cfid = (*env)->GetStaticFieldID(env, pcls, "CREATOR",
                                                     "Landroid/os/Parcelable$Creator;");
            jobject creator = cfid ? (*env)->GetStaticObjectField(env, pcls, cfid) : NULL;
            (*env)->ExceptionClear(env);
            (*env)->DeleteLocalRef(env, pcls);
            if (!creator) return 0;

            jint pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
            jobject obj = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                                   creator);
            int err = (*env)->ExceptionCheck(env);
            if (err) {
                (*env)->ExceptionClear(env);
                (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, pos);
                (*env)->DeleteLocalRef(env, creator);
                return 0;
            }
            if (obj && strcmp(tok, "Landroid/hardware/display/VirtualDisplayConfig;") == 0) {
                rewrite_virtual_display_config(env, obj, modified);
            }
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, obj, (jint)0);
            int werr = (*env)->ExceptionCheck(env);
            if (werr) (*env)->ExceptionClear(env);
            if (obj) (*env)->DeleteLocalRef(env, obj);
            (*env)->DeleteLocalRef(env, creator);
            return werr ? -1 : 1;
        }
    }
    // Complex/unknown object type: stop structured rewriting and append the tail verbatim.
    return 0;
}

SB_HIDDEN int sb_rewrite_request_by_sig(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                                        const char *sig, const AParcel *in, int32_t start_pos,
                                        AParcel *fwd) {
    (void)node; (void)code;
    if (!sig || !sb_guest_pkg()[0]) return 0;
    const char *cursor = (*sig == '(') ? sig + 1 : sig;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    if (!jin || !jfwd) {
        if (jfwd) sb_unwrap_parcel(env, jfwd, fwd_saved);
        if (jin) sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }

    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    char tok[160];
    int modified = 0;
    int tail_pos = start_pos;
    int ok = 1;

    while ((cursor = next_sig_token(cursor, tok, sizeof(tok))) != NULL) {
        jint before = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
        int rc = rewrite_one_field(env, jin, jfwd, tok, &modified);
        if (rc == 0) {
            tail_pos = before;
            break;
        }
        if (rc < 0) {
            ok = 0;
            break;
        }
        tail_pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
    }

    if (ok && modified) {
        if (in_size > tail_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                   jin, (jint)tail_pos, (jint)(in_size - tail_pos));
        }
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "sb_rewrite_request_by_sig tail");
            ok = 0;
        }
    } else {
        ok = 0;
    }

    sb_unwrap_parcel(env, jfwd, fwd_saved);
    sb_unwrap_parcel(env, jin, in_saved);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return ok;
}

// Rewrites leading AttributionSource / AttributionSourceState / callingPackage
// String on IContentProvider transactions (query/insert/update/delete/call/openFile...).
SB_HIDDEN int sb_rewrite_leading_attr_or_pkg(JNIEnv *env, SbBinderNode *node,
                                             transaction_code_t code, const AParcel *in,
                                             int32_t start_pos, AParcel *fwd, AParcel *out) {
    (void)node; (void)code; (void)out;
    if (!sb_guest_pkg()[0]) return 0;
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    if (!jin || !jfwd) {
        if (jfwd) sb_unwrap_parcel(env, jfwd, fwd_saved);
        if (jin) sb_unwrap_parcel(env, jin, in_saved);
        return 0;
    }

    jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
    int ok = 0;
    int32_t after_pos = start_pos;

    // 1a) Android 12+ AttributionSource (typed object: nonNull=1 followed by AttributionSourceState).
    // Use AttributionSourceState directly: Android 16 rejects AttributionSource.CREATOR outside a
    // Java Binder transaction, while AttributionSourceState is wire-identical plain AIDL.
    if (g_sb_jni.attr_state_creator) {
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
        jint first_int = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_read_int);
        if (!(*env)->ExceptionCheck(env) && first_int == 1) {
            (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
            jobject state = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_typed_object,
                                                     g_sb_jni.attr_state_creator);
            if (!(*env)->ExceptionCheck(env) && state) {
                if (sb_rewrite_attr_source_obj(env, state, 1)) {
                    after_pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
                    (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_typed_object, state, (jint)0);
                    ok = !(*env)->ExceptionCheck(env);
                }
                (*env)->DeleteLocalRef(env, state);
            } else {
                (*env)->ExceptionClear(env);
            }
        } else {
            (*env)->ExceptionClear(env);
        }
    }

    // 1b) Direct (untyped) AttributionSourceState.writeToParcel (ContentProviderProxy.call/query...).
    if (!ok && g_sb_jni.attr_state_creator && g_sb_jni.attr_state_cls) {
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
        jclass c_cls = (*env)->GetObjectClass(env, g_sb_jni.attr_state_creator);
        jmethodID create_m = c_cls ? (*env)->GetMethodID(env, c_cls, "createFromParcel",
                                                         "(Landroid/os/Parcel;)Ljava/lang/Object;") : NULL;
        jmethodID write_m = (*env)->GetMethodID(env, g_sb_jni.attr_state_cls, "writeToParcel",
                                                "(Landroid/os/Parcel;I)V");
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (create_m && write_m) {
            jobject state = (*env)->CallObjectMethod(env, g_sb_jni.attr_state_creator, create_m, jin);
            if (!(*env)->ExceptionCheck(env) && state) {
                if (sb_rewrite_attr_source_obj(env, state, 1)) {
                    after_pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
                    (*env)->CallVoidMethod(env, state, write_m, jfwd, (jint)0);
                    ok = !(*env)->ExceptionCheck(env);
                    if (!ok) sb_log_clear_exc(env, "cp state writeToParcel");
                }
                (*env)->DeleteLocalRef(env, state);
            } else {
                (*env)->ExceptionClear(env);
            }
        }
        if (c_cls) (*env)->DeleteLocalRef(env, c_cls);
    }

    // 2) Legacy String16 callingPackage fallback.
    if (!ok) {
        (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)start_pos);
        jstring pkg = (jstring)(*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_string);
        if (!(*env)->ExceptionCheck(env) && pkg && sb_jstring_equals(env, pkg, sb_guest_pkg())) {
            after_pos = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_pos);
            jstring jhost = (*env)->NewStringUTF(env, sb_host_pkg());
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_write_string, jhost);
            if (jhost) (*env)->DeleteLocalRef(env, jhost);
            ok = !(*env)->ExceptionCheck(env);
        } else {
            (*env)->ExceptionClear(env);
        }
        if (pkg) (*env)->DeleteLocalRef(env, pkg);
    }

    if (ok) {
        if (in_size > after_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                   jin, (jint)after_pos, (jint)(in_size - after_pos));
        }
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "sb_rewrite_leading_attr_or_pkg tail");
            ok = 0;
        }
    }

    sb_unwrap_parcel(env, jfwd, fwd_saved);
    sb_unwrap_parcel(env, jin, in_saved);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return ok;
}
