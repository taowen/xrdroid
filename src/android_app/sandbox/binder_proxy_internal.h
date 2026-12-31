// SPDX-License-Identifier: GPL-3.0-or-later
// Shared internals for the native libbinder_ndk proxy layer.
#pragma once

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <jni.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#define BP_TAG "XRdroid"
#define BP_PARCELABLE_WRITE_RETURN_VALUE 1
#define BP_HIDDEN __attribute__((visibility("hidden")))

typedef struct {
    int ready;
    int failed;
    jclass parcel_cls;
    jmethodID parcel_obtain;
    jmethodID parcel_recycle;
    jmethodID parcel_data_pos;
    jmethodID parcel_set_data_pos;
    jmethodID parcel_data_size;
    jmethodID parcel_append_from;
    jmethodID parcel_read_int;
    jmethodID parcel_write_int;
    jmethodID parcel_read_string;
    jmethodID parcel_write_string;
    jmethodID parcel_read_strong_binder;
    jmethodID parcel_write_strong_binder;
    jmethodID parcel_read_typed_object;
    jmethodID parcel_write_typed_object;
    jmethodID parcel_write_no_exception;
    jfieldID parcel_native_ptr;

    jobject intent_creator;
    jobject pkg_info_creator;
    jobject app_info_creator;
    jobject act_info_creator;
    jobject component_name_creator;
    jmethodID component_name_get_pkg;
    jmethodID component_name_get_cls;
    jobject versioned_pkg_creator;
    jmethodID versioned_pkg_get_name;
    jfieldID pkg_info_app_info;

    jclass guest_activity_cls;
    jmethodID route_intent;
    jclass guest_pm_compat_cls;
    jmethodID patch_host_pkg_info;
    jmethodID patch_host_app_info;
    jmethodID patch_host_act_info;
    jmethodID find_guest_act_info;
    jmethodID find_guest_prov_info;
} BpJniCache;

extern BP_HIDDEN pthread_mutex_t g_bp_lock;
extern BP_HIDDEN BpJniCache g_bp_jni;

BP_HIDDEN void bp_ensure_vm(JNIEnv *env);
BP_HIDDEN int bp_init_jni(JNIEnv *env);
BP_HIDDEN JNIEnv *bp_acquire_env(int *did_attach);
BP_HIDDEN void bp_release_env(int did_attach);
BP_HIDDEN void bp_log_clear_exc(JNIEnv *env, const char *where);

BP_HIDDEN jlong bp_aparcel_native_ptr(const AParcel *p);
BP_HIDDEN jobject bp_wrap_parcel(JNIEnv *env, const AParcel *p, jlong *saved_ptr);
BP_HIDDEN void bp_unwrap_parcel(JNIEnv *env, jobject jparcel, jlong saved_ptr);

BP_HIDDEN int bp_jstring_equals(JNIEnv *env, jstring jstr, const char *cstr);
BP_HIDDEN void bp_copy_jstring(JNIEnv *env, jstring jstr, char *dst, size_t cap);

BP_HIDDEN int bp_copy_reply(JNIEnv *env, const AParcel *src, AParcel *dst);
BP_HIDDEN int bp_write_typed_reply(JNIEnv *env, AParcel *out, jobject obj);
BP_HIDDEN int bp_write_string_reply(JNIEnv *env, AParcel *out, const char *value);
BP_HIDDEN int bp_write_int_reply(JNIEnv *env, AParcel *out, jint value);
BP_HIDDEN binder_status_t bp_transact_and_copy(JNIEnv *env, const char *iface, AIBinder *remote,
                                               transaction_code_t code, AParcel **fwd,
                                               AParcel *out);
BP_HIDDEN binder_status_t bp_forward_tail(JNIEnv *env, const char *iface, AIBinder *remote,
                                          transaction_code_t code, const AParcel *in,
                                          int32_t start_pos, AParcel *out);

BP_HIDDEN AIBinder *bp_prepare_remote(JNIEnv *env, jobject real_binder, const char *iface,
                                      AIBinder_Class **out_remote_cls);
BP_HIDDEN AIBinder *bp_create_proxy(const char *iface, AIBinder_Class_onTransact on_transact,
                                    void *user_data, AIBinder_Class **out_proxy_cls);
