// SPDX-License-Identifier: GPL-3.0-or-later
// Shared internals for the Sanbuff-faithful native AIBinder proxy engine,
// signature-driven AParcel rewriter, and Android 16 / PICO OS compat shims.
#pragma once

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <jni.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SB_TAG "XRdroid"
#define SB_HIDDEN __attribute__((visibility("hidden")))
#define SB_MAX_NODES 128
#define SB_MAX_HOOKS 256
#define SB_MAX_SIGS 4096
#define SB_TX_INTERFACE 0x5f4e5446u /* '_NTF' / INTERFACE_TRANSACTION */
#define SB_TX_DUMP      0x5f444d50u /* '_DMP' / DUMP_TRANSACTION */
#define SB_TX_SHELL_CMD 0x5f434d44u /* '_CMD' / SHELL_COMMAND_TRANSACTION */

typedef struct SbBinderNode SbBinderNode;

// Returns:
//   1 = handled locally (reply written to out)
//   2 = rewritten request written to fwd; core should transact & run post-hook
//   0 = not handled; continue to generic signature rewriter / passthrough
//  <0 = binder error status code
typedef int (*SbPreHookFn)(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                           const AParcel *in, int32_t start_pos, AParcel *fwd, AParcel *out);

// Returns:
//   1 = reply rewritten into out
//   0 = copy remote_reply into out unchanged
typedef int (*SbPostHookFn)(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                            const AParcel *in, int32_t start_pos,
                            const AParcel *remote_reply, AParcel *out);

struct SbBinderNode {
    char svc_name[64];
    char iface_desc[128];
    AIBinder *remote;
    AIBinder *proxy;
    AIBinder_Class *remote_cls;
    AIBinder_Class *proxy_cls;
    int is_provider;
    int reserved;
    int in_use;
};

typedef struct {
    int ready;
    int failed;
    jclass parcel_cls;
    jclass pkg_store_cls;
    jclass broadcasts_cls;
    jclass lifecycle_cls;
    jclass stack_cls;
    jclass permissions_cls;
    jclass services_cls;
    jclass pending_cls;
    jclass binder_bridge_cls;
    jclass intent_cls;
    jclass uri_cls;
    jclass lp_cls;
    jclass attr_src_cls;
    jclass attr_state_cls;
    jclass comp_name_cls;
    jclass ver_pkg_cls;
    jclass gate_cls;

    jmethodID parcel_obtain;
    jmethodID parcel_recycle;
    jmethodID parcel_data_pos;
    jmethodID parcel_set_data_pos;
    jmethodID parcel_data_size;
    jmethodID parcel_append_from;
    jmethodID parcel_read_int;
    jmethodID parcel_write_int;
    jmethodID parcel_read_long;
    jmethodID parcel_write_long;
    jmethodID parcel_read_float;
    jmethodID parcel_write_float;
    jmethodID parcel_read_double;
    jmethodID parcel_write_double;
    jmethodID parcel_read_bool;
    jmethodID parcel_write_bool;
    jmethodID parcel_read_byte;
    jmethodID parcel_write_byte;
    jmethodID parcel_read_string;
    jmethodID parcel_write_string;
    jmethodID parcel_read_strong_binder;
    jmethodID parcel_write_strong_binder;
    jmethodID parcel_read_typed_object;
    jmethodID parcel_write_typed_object;
    jmethodID parcel_create_typed_arr;
    jmethodID parcel_create_str_arr;
    jmethodID parcel_write_str_arr;
    jmethodID parcel_write_bool_arr;
    jmethodID parcel_write_no_exception;
    jfieldID parcel_native_ptr;

    jobject intent_creator;
    jobject uri_creator;
    jobject bundle_creator;
    jobject lp_creator;
    jobject cn_creator;
    jobject vp_creator;
    jobject attr_state_creator;
    jobject cp_holder_creator;
    jobject prov_info_creator;

    jmethodID cn_get_pkg;
    jmethodID cn_get_cls;
    jmethodID vp_get_name;
    jfieldID attr_m_state;
    jfieldID attr_state_pkg;
    jfieldID attr_state_tag;
    jfieldID attr_state_uid;
    jfieldID attr_state_pid;
    jfieldID attr_state_next;
    jfieldID lp_pkg_name;
    jfieldID lp_token;
    jfieldID lp_title;
    jfieldID lp_a11y_title;
    jfieldID lp_type;
    jfieldID lp_spatial_info;
    jfieldID spatial_info_pkg;
    jfieldID cp_holder_provider;
    jmethodID intent_get_action;
    jmethodID intent_get_component;
    jmethodID intent_get_pkg;
    jmethodID intent_set_pkg;
    jmethodID intent_get_data_str;
    jmethodID intent_set_data;
    jmethodID intent_get_str_array_extra;
    jmethodID uri_parse;

    jmethodID ps_get_pkg_info;
    jmethodID ps_get_app_info;
    jmethodID ps_find_act_info;
    jmethodID ps_find_prov_info;
    jmethodID ps_find_prov_by_auth;
    jmethodID ps_find_svc_info;
    jmethodID ps_find_rcv_info;
    jmethodID ps_resolve_intent;
    jmethodID ps_query_intent_acts;
    jmethodID ps_resolve_service;
    jmethodID ps_query_intent_svcs;
    jmethodID ps_query_intent_rcvs;
    jmethodID ps_query_intent_provs;
    jmethodID ps_set_comp_state;
    jmethodID ps_get_comp_state;
    jmethodID ps_publish_providers;
    jmethodID ps_get_published_prov;
    jmethodID ps_reg_observer;
    jmethodID ps_unreg_observer;
    jmethodID ps_notify_observers;
    jmethodID ps_make_install_source;
    jmethodID bc_dispatch_static;
    jmethodID bc_finish_receiver;

    jmethodID st_host_token;
    jmethodID st_is_virtual_token;
    jmethodID st_is_root_token;
    jmethodID st_is_top_token;
    jmethodID st_calling_pkg;
    jmethodID st_calling_activity;
    jmethodID st_activity_class;
    jmethodID st_mark_stopped;
    jmethodID perm_request;
    jmethodID lc_finish_affinity;
    jmethodID lc_finish_sub_activity;
    jmethodID lc_launch_activity;
    jmethodID lc_finish_activity;
    jmethodID lc_back_pressed;
    jmethodID lc_activity_destroyed;
    jmethodID pi_should_intercept;
    jmethodID pi_get_sender;
    jmethodID pi_cancel_sender;
    jmethodID pi_is_local_sender;
    jmethodID pi_get_info;
    jmethodID pi_send_sender;
    jmethodID svc_start;
    jmethodID svc_stop;
    jmethodID svc_stop_token;
    jmethodID svc_bind;
    jmethodID svc_prepare_remote_bind;
    jmethodID svc_unbind;
    jmethodID svc_remote_connection;
    jmethodID svc_is_local_token;
    jmethodID bb_wrap_provider;
    jmethodID bb_wrap_service;

    // com.xrdroid.sandbox.VrmooGateStub (VR companion-package gate stub).
    jmethodID gate_pkg_info;
    jmethodID gate_app_info;
    jmethodID gate_prov_info;
    jmethodID gate_provider_binder;
} SbJniCache;

extern SB_HIDDEN pthread_mutex_t g_sb_lock;
extern SB_HIDDEN SbJniCache g_sb_jni;

SB_HIDDEN void sb_log_clear_exc(JNIEnv *env, const char *where);
SB_HIDDEN JNIEnv *sb_acquire_env(int *did_attach);
SB_HIDDEN void sb_release_env(int did_attach);
SB_HIDDEN int sb_init_jni(JNIEnv *env);

SB_HIDDEN const char *sb_guest_pkg(void);
SB_HIDDEN const char *sb_host_pkg(void);
SB_HIDDEN void sb_set_packages(const char *guest_pkg, const char *host_pkg);
SB_HIDDEN void sb_set_host_token(JNIEnv *env, jobject token);
SB_HIDDEN jobject sb_get_host_token(JNIEnv *env, jobject guest);
SB_HIDDEN int sb_is_virtual_token(JNIEnv *env, jobject token);

SB_HIDDEN jlong sb_aparcel_native_ptr(const AParcel *p);
SB_HIDDEN jobject sb_wrap_parcel(JNIEnv *env, const AParcel *p, jlong *saved_ptr);
SB_HIDDEN void sb_unwrap_parcel(JNIEnv *env, jobject jparcel, jlong saved_ptr);
SB_HIDDEN int sb_copy_reply(JNIEnv *env, const AParcel *remote_reply, AParcel *out);
SB_HIDDEN int sb_copy_tail(JNIEnv *env, const AParcel *in, int32_t from_pos, AParcel *fwd);
SB_HIDDEN int sb_write_typed_reply(JNIEnv *env, AParcel *out, jobject obj);
SB_HIDDEN int sb_write_string_reply(JNIEnv *env, AParcel *out, const char *value);
SB_HIDDEN int sb_write_string_array_reply(JNIEnv *env, AParcel *out, const char *single);
SB_HIDDEN int sb_write_int_reply(AParcel *out, int32_t value);
SB_HIDDEN int sb_write_bool_reply(JNIEnv *env, AParcel *out, int value);
SB_HIDDEN int sb_write_binder_reply(JNIEnv *env, AParcel *out, jobject binder);
SB_HIDDEN int sb_write_empty_ok_reply(AParcel *out);
SB_HIDDEN int sb_write_optional_empty_ok(AParcel *out);
SB_HIDDEN jobject sb_read_leading_binder(JNIEnv *env, const AParcel *in, int32_t sp);
SB_HIDDEN jobject sb_read_binder_prefix(JNIEnv *env, const AParcel *in, int32_t sp, int32_t *tail);
SB_HIDDEN jint sb_resolve_tx(JNIEnv *env, const char *stub, const char *field);
SB_HIDDEN int sb_jstring_equals(JNIEnv *env, jstring s, const char *utf8);
SB_HIDDEN int sb_is_gate_package(const char *name);
SB_HIDDEN int sb_is_gate_authority(const char *name);
SB_HIDDEN jobject sb_gate_provider_holder(JNIEnv *env, const char *authority);
SB_HIDDEN jstring sb_replace_pkg_in_jstring(JNIEnv *env, jstring s, int *changed);
SB_HIDDEN int sb_rewrite_attr_source_obj(JNIEnv *env, jobject attr_or_state, int is_state);
SB_HIDDEN binder_status_t sb_transact_and_copy(JNIEnv *env, const char *iface, AIBinder *remote,
                                               transaction_code_t code, AParcel **fwd, AParcel *out);

SB_HIDDEN void sb_register_pre_hook(const char *iface, int32_t code, SbPreHookFn fn);
SB_HIDDEN void sb_register_post_hook(const char *iface, int32_t code, SbPostHookFn fn);
SB_HIDDEN void sb_register_tx_sig(const char *iface, int32_t code, const char *sig);
SB_HIDDEN const char *sb_lookup_tx_sig(const char *iface, int32_t code);
SB_HIDDEN SbBinderNode *sb_wrap_binder_node(JNIEnv *env, const char *svc_name,
                                            const char *iface_desc, AIBinder *remote,
                                            int is_provider);

// Generic signature-driven request rewriter + AttributionSource/pkg helper.
SB_HIDDEN int sb_rewrite_request_by_sig(JNIEnv *env, SbBinderNode *node, transaction_code_t code,
                                        const char *sig, const AParcel *in, int32_t start_pos,
                                        AParcel *fwd);
SB_HIDDEN int sb_rewrite_leading_attr_or_pkg(JNIEnv *env, SbBinderNode *node,
                                             transaction_code_t code, const AParcel *in,
                                             int32_t start_pos, AParcel *fwd, AParcel *out);

// Subsystem hook installers (invoked once after signatures are registered).
SB_HIDDEN void sb_install_pm_hooks(JNIEnv *env);
SB_HIDDEN void sb_install_window_session_hooks(JNIEnv *env);
SB_HIDDEN void sb_install_activity_hooks(JNIEnv *env);
SB_HIDDEN void sb_install_broadcast_hooks(JNIEnv *env);
SB_HIDDEN void sb_install_provider_hooks(JNIEnv *env);
SB_HIDDEN void sb_install_service_hooks(JNIEnv *env);
SB_HIDDEN void sb_install_pending_intent_hooks(JNIEnv *env);
