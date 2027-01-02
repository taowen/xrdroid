// SPDX-License-Identifier: GPL-3.0-or-later
// JNI class/method/field cache, AParcel <-> android.os.Parcel bridge, reply
// writers, and package/AttributionSource string helpers for the native
// AIBinder proxy engine. Split out of sandbox_binder_core.c.

#include "sandbox_binder_internal.h"

#include <android/log.h>
#include <string.h>
#include <unistd.h>

SB_HIDDEN SbJniCache g_sb_jni;

static jobject load_creator(JNIEnv *env, const char *cls_name) {
    jclass local = (*env)->FindClass(env, cls_name);
    if (!local) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    jfieldID fid = (*env)->GetStaticFieldID(env, local, "CREATOR",
                                            "Landroid/os/Parcelable$Creator;");
    jobject global = NULL;
    if (fid) {
        jobject creator = (*env)->GetStaticObjectField(env, local, fid);
        if (creator) {
            global = (*env)->NewGlobalRef(env, creator);
            (*env)->DeleteLocalRef(env, creator);
        }
    }
    (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, local);
    return global;
}

static jclass load_global_class(JNIEnv *env, const char *name) {
    jclass local = (*env)->FindClass(env, name);
    if (!local) {
        (*env)->ExceptionClear(env);
        return NULL;
    }
    jclass g = (jclass)(*env)->NewGlobalRef(env, local);
    (*env)->DeleteLocalRef(env, local);
    return g;
}

static jmethodID find_static_method(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!cls) return NULL;
    jmethodID m = (*env)->GetStaticMethodID(env, cls, name, sig);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return m;
}

static jmethodID find_method(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!cls) return NULL;
    jmethodID m = (*env)->GetMethodID(env, cls, name, sig);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return m;
}

static jfieldID find_field(JNIEnv *env, jclass cls, const char *name, const char *sig) {
    if (!cls) return NULL;
    jfieldID f = (*env)->GetFieldID(env, cls, name, sig);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    return f;
}

SB_HIDDEN int sb_init_jni(JNIEnv *env) {
    pthread_mutex_lock(&g_sb_lock);
    if (g_sb_jni.ready || g_sb_jni.failed) {
        int ok = g_sb_jni.ready;
        pthread_mutex_unlock(&g_sb_lock);
        return ok;
    }

    g_sb_jni.parcel_cls = load_global_class(env, "android/os/Parcel");
    g_sb_jni.pkg_store_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxPackageStore");
    g_sb_jni.broadcasts_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxBroadcasts");
    g_sb_jni.lifecycle_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxLifecycle");
    g_sb_jni.stack_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxActivityStack");
    g_sb_jni.permissions_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxPermissions");
    g_sb_jni.services_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxServices");
    g_sb_jni.pending_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxPendingIntents");
    g_sb_jni.binder_bridge_cls = load_global_class(env, "com/xrdroid/sandbox/SandboxBinderBridge");
    g_sb_jni.intent_cls = load_global_class(env, "android/content/Intent");
    g_sb_jni.uri_cls = load_global_class(env, "android/net/Uri");
    g_sb_jni.lp_cls = load_global_class(env, "android/view/WindowManager$LayoutParams");
    g_sb_jni.attr_src_cls = load_global_class(env, "android/content/AttributionSource");
    g_sb_jni.attr_state_cls = load_global_class(env, "android/content/AttributionSourceState");
    g_sb_jni.comp_name_cls = load_global_class(env, "android/content/ComponentName");
    g_sb_jni.ver_pkg_cls = load_global_class(env, "android/content/pm/VersionedPackage");
    g_sb_jni.gate_cls = load_global_class(env, "com/xrdroid/sandbox/VrmooGateStub");

    if (!g_sb_jni.parcel_cls || !g_sb_jni.pkg_store_cls || !g_sb_jni.lifecycle_cls ||
        !g_sb_jni.stack_cls || !g_sb_jni.binder_bridge_cls) {
        __android_log_print(ANDROID_LOG_ERROR, SB_TAG, "sb_init_jni core classes missing");
        g_sb_jni.failed = 1;
        pthread_mutex_unlock(&g_sb_lock);
        return 0;
    }

    jclass p = g_sb_jni.parcel_cls;
    g_sb_jni.parcel_obtain = find_static_method(env, p, "obtain", "()Landroid/os/Parcel;");
    g_sb_jni.parcel_recycle = find_method(env, p, "recycle", "()V");
    g_sb_jni.parcel_data_pos = find_method(env, p, "dataPosition", "()I");
    g_sb_jni.parcel_set_data_pos = find_method(env, p, "setDataPosition", "(I)V");
    g_sb_jni.parcel_data_size = find_method(env, p, "dataSize", "()I");
    g_sb_jni.parcel_append_from = find_method(env, p, "appendFrom", "(Landroid/os/Parcel;II)V");
    g_sb_jni.parcel_read_int = find_method(env, p, "readInt", "()I");
    g_sb_jni.parcel_write_int = find_method(env, p, "writeInt", "(I)V");
    g_sb_jni.parcel_read_long = find_method(env, p, "readLong", "()J");
    g_sb_jni.parcel_write_long = find_method(env, p, "writeLong", "(J)V");
    g_sb_jni.parcel_read_float = find_method(env, p, "readFloat", "()F");
    g_sb_jni.parcel_write_float = find_method(env, p, "writeFloat", "(F)V");
    g_sb_jni.parcel_read_double = find_method(env, p, "readDouble", "()D");
    g_sb_jni.parcel_write_double = find_method(env, p, "writeDouble", "(D)V");
    g_sb_jni.parcel_read_bool = find_method(env, p, "readBoolean", "()Z");
    g_sb_jni.parcel_write_bool = find_method(env, p, "writeBoolean", "(Z)V");
    g_sb_jni.parcel_read_byte = find_method(env, p, "readByte", "()B");
    g_sb_jni.parcel_write_byte = find_method(env, p, "writeByte", "(B)V");
    g_sb_jni.parcel_read_string = find_method(env, p, "readString", "()Ljava/lang/String;");
    g_sb_jni.parcel_write_string = find_method(env, p, "writeString", "(Ljava/lang/String;)V");
    g_sb_jni.parcel_read_strong_binder = find_method(env, p, "readStrongBinder", "()Landroid/os/IBinder;");
    g_sb_jni.parcel_write_strong_binder = find_method(env, p, "writeStrongBinder", "(Landroid/os/IBinder;)V");
    g_sb_jni.parcel_read_typed_object = find_method(env, p, "readTypedObject",
                                                    "(Landroid/os/Parcelable$Creator;)Ljava/lang/Object;");
    g_sb_jni.parcel_write_typed_object = find_method(env, p, "writeTypedObject",
                                                     "(Landroid/os/Parcelable;I)V");
    g_sb_jni.parcel_create_typed_arr = find_method(
        env, p, "createTypedArray", "(Landroid/os/Parcelable$Creator;)[Ljava/lang/Object;");
    g_sb_jni.parcel_create_str_arr = find_method(env, p, "createStringArray", "()[Ljava/lang/String;");
    g_sb_jni.parcel_write_str_arr = find_method(env, p, "writeStringArray", "([Ljava/lang/String;)V");
    g_sb_jni.parcel_write_bool_arr = find_method(env, p, "writeBooleanArray", "([Z)V");
    g_sb_jni.parcel_write_no_exception = find_method(env, p, "writeNoException", "()V");
    g_sb_jni.parcel_native_ptr = find_field(env, p, "mNativePtr", "J");

    g_sb_jni.intent_creator = load_creator(env, "android/content/Intent");
    g_sb_jni.uri_creator = load_creator(env, "android/net/Uri");
    g_sb_jni.bundle_creator = load_creator(env, "android/os/Bundle");
    g_sb_jni.lp_creator = load_creator(env, "android/view/WindowManager$LayoutParams");
    g_sb_jni.cn_creator = load_creator(env, "android/content/ComponentName");
    g_sb_jni.vp_creator = load_creator(env, "android/content/pm/VersionedPackage");
    g_sb_jni.attr_state_creator = load_creator(env, "android/content/AttributionSourceState");
    g_sb_jni.cp_holder_creator = load_creator(env, "android/app/ContentProviderHolder");
    g_sb_jni.prov_info_creator = load_creator(env, "android/content/pm/ProviderInfo");

    g_sb_jni.cn_get_pkg = find_method(env, g_sb_jni.comp_name_cls, "getPackageName", "()Ljava/lang/String;");
    g_sb_jni.cn_get_cls = find_method(env, g_sb_jni.comp_name_cls, "getClassName", "()Ljava/lang/String;");
    g_sb_jni.vp_get_name = find_method(env, g_sb_jni.ver_pkg_cls, "getPackageName", "()Ljava/lang/String;");
    g_sb_jni.attr_m_state = find_field(env, g_sb_jni.attr_src_cls,
                                       "mAttributionSourceState",
                                       "Landroid/content/AttributionSourceState;");
    g_sb_jni.attr_state_pkg = find_field(env, g_sb_jni.attr_state_cls, "packageName", "Ljava/lang/String;");
    g_sb_jni.attr_state_tag = find_field(env, g_sb_jni.attr_state_cls, "attributionTag", "Ljava/lang/String;");
    g_sb_jni.attr_state_uid = find_field(env, g_sb_jni.attr_state_cls, "uid", "I");
    g_sb_jni.attr_state_pid = find_field(env, g_sb_jni.attr_state_cls, "pid", "I");
    g_sb_jni.attr_state_next = find_field(env, g_sb_jni.attr_state_cls, "next",
                                          "[Landroid/content/AttributionSourceState;");
    g_sb_jni.lp_pkg_name = find_field(env, g_sb_jni.lp_cls, "packageName", "Ljava/lang/String;");
    g_sb_jni.lp_token = find_field(env, g_sb_jni.lp_cls, "token", "Landroid/os/IBinder;");
    g_sb_jni.lp_title = find_field(env, g_sb_jni.lp_cls, "mTitle", "Ljava/lang/CharSequence;");
    g_sb_jni.lp_a11y_title = find_field(env, g_sb_jni.lp_cls, "accessibilityTitle", "Ljava/lang/CharSequence;");
    g_sb_jni.lp_type = find_field(env, g_sb_jni.lp_cls, "type", "I");
    g_sb_jni.lp_spatial_info = find_field(env, g_sb_jni.lp_cls, "spatialContainerInfo",
                                          "Lcom/spatial/app/SpatialContainerInfo;");
    jclass sci_cls = load_global_class(env, "com/spatial/app/SpatialContainerInfo");
    if (sci_cls) {
        g_sb_jni.spatial_info_pkg = find_field(env, sci_cls, "packageName", "Ljava/lang/String;");
        (*env)->DeleteGlobalRef(env, sci_cls);
    }
    jclass cph_cls = load_global_class(env, "android/app/ContentProviderHolder");
    if (cph_cls) {
        g_sb_jni.cp_holder_provider = find_field(env, cph_cls, "provider",
                                                 "Landroid/content/IContentProvider;");
        (*env)->DeleteGlobalRef(env, cph_cls);
    }
    g_sb_jni.intent_get_action = find_method(env, g_sb_jni.intent_cls, "getAction", "()Ljava/lang/String;");
    g_sb_jni.intent_get_component = find_method(env, g_sb_jni.intent_cls, "getComponent",
                                                "()Landroid/content/ComponentName;");
    g_sb_jni.intent_get_pkg = find_method(env, g_sb_jni.intent_cls, "getPackage", "()Ljava/lang/String;");
    g_sb_jni.intent_set_pkg = find_method(env, g_sb_jni.intent_cls, "setPackage",
                                          "(Ljava/lang/String;)Landroid/content/Intent;");
    g_sb_jni.intent_get_data_str = find_method(env, g_sb_jni.intent_cls, "getDataString", "()Ljava/lang/String;");
    g_sb_jni.intent_set_data = find_method(env, g_sb_jni.intent_cls, "setData",
                                           "(Landroid/net/Uri;)Landroid/content/Intent;");
    g_sb_jni.intent_get_str_array_extra = find_method(env, g_sb_jni.intent_cls, "getStringArrayExtra",
                                                      "(Ljava/lang/String;)[Ljava/lang/String;");
    g_sb_jni.uri_parse = find_static_method(env, g_sb_jni.uri_cls, "parse",
                                            "(Ljava/lang/String;)Landroid/net/Uri;");

    jclass ps = g_sb_jni.pkg_store_cls;
    g_sb_jni.ps_get_pkg_info = find_static_method(env, ps, "getPackageInfo",
                                                  "(J)Landroid/content/pm/PackageInfo;");
    g_sb_jni.ps_get_app_info = find_static_method(env, ps, "getApplicationInfo",
                                                  "(J)Landroid/content/pm/ApplicationInfo;");
    g_sb_jni.ps_find_act_info = find_static_method(env, ps, "findActivityInfo",
                                                   "(Ljava/lang/String;)Landroid/content/pm/ActivityInfo;");
    g_sb_jni.ps_find_prov_info = find_static_method(env, ps, "findProviderInfo",
                                                    "(Ljava/lang/String;)Landroid/content/pm/ProviderInfo;");
    g_sb_jni.ps_find_prov_by_auth = find_static_method(env, ps, "findProviderByAuthority",
                                                       "(Ljava/lang/String;)Landroid/content/pm/ProviderInfo;");
    g_sb_jni.ps_find_svc_info = find_static_method(env, ps, "findServiceInfo",
                                                   "(Ljava/lang/String;)Landroid/content/pm/ServiceInfo;");
    g_sb_jni.ps_find_rcv_info = find_static_method(env, ps, "findReceiverInfo",
                                                   "(Ljava/lang/String;)Landroid/content/pm/ActivityInfo;");
    g_sb_jni.ps_resolve_intent = find_static_method(env, ps, "resolveIntent",
                                                    "(Landroid/content/Intent;)Landroid/content/pm/ResolveInfo;");
    g_sb_jni.ps_query_intent_acts = find_static_method(env, ps, "queryIntentActivities",
                                                       "(Landroid/content/Intent;)Ljava/lang/Object;");
    g_sb_jni.ps_resolve_service = find_static_method(env, ps, "resolveService",
                                                     "(Landroid/content/Intent;)Landroid/content/pm/ResolveInfo;");
    g_sb_jni.ps_query_intent_svcs = find_static_method(env, ps, "queryIntentServices",
                                                       "(Landroid/content/Intent;)Ljava/lang/Object;");
    g_sb_jni.ps_query_intent_rcvs = find_static_method(env, ps, "queryIntentReceivers",
                                                       "(Landroid/content/Intent;)Ljava/lang/Object;");
    g_sb_jni.ps_query_intent_provs = find_static_method(env, ps, "queryIntentContentProviders",
                                                        "(Landroid/content/Intent;)Ljava/lang/Object;");
    if (g_sb_jni.broadcasts_cls) {
        jclass bc = g_sb_jni.broadcasts_cls;
        g_sb_jni.bc_dispatch_static = find_static_method(
            env, bc, "dispatchStaticBroadcast",
            "(Landroid/content/Intent;Landroid/os/IBinder;ILjava/lang/String;Landroid/os/Bundle;Z)Z");
        g_sb_jni.bc_finish_receiver = find_static_method(
            env, bc, "onFinishReceiver",
            "(Landroid/os/IBinder;ILjava/lang/String;Landroid/os/Bundle;Z)Z");
    }
    g_sb_jni.ps_set_comp_state = find_static_method(env, ps, "setComponentEnabledSetting",
                                                    "(Ljava/lang/String;I)Z");
    g_sb_jni.ps_get_comp_state = find_static_method(env, ps, "getComponentEnabledSetting",
                                                    "(Ljava/lang/String;)I");
    g_sb_jni.ps_publish_providers = find_static_method(env, ps, "publishProviders",
                                                       "(Ljava/util/List;)V");
    g_sb_jni.ps_get_published_prov = find_static_method(env, ps, "getPublishedProvider",
                                                        "(Ljava/lang/String;)Ljava/lang/Object;");
    g_sb_jni.ps_reg_observer = find_static_method(env, ps, "registerLocalObserver",
                                                  "(Landroid/net/Uri;ZLandroid/os/IBinder;)Z");
    g_sb_jni.ps_unreg_observer = find_static_method(env, ps, "unregisterLocalObserver",
                                                    "(Landroid/os/IBinder;)Z");
    g_sb_jni.ps_notify_observers = find_static_method(
        env, ps, "notifyLocalObservers",
        "([Landroid/net/Uri;Landroid/os/IBinder;ZII)Z");
    g_sb_jni.ps_make_install_source = find_static_method(env, ps, "makeInstallSourceInfo",
                                                         "()Landroid/os/Parcelable;");

    jclass st = g_sb_jni.stack_cls;
    g_sb_jni.st_host_token = find_static_method(env, st, "hostTokenFor",
            "(Landroid/os/IBinder;)Landroid/os/IBinder;");
    g_sb_jni.st_is_virtual_token = find_static_method(env, st, "isVirtualToken",
                                                      "(Landroid/os/IBinder;)Z");
    g_sb_jni.st_is_root_token = find_static_method(env, st, "isRootVirtualToken",
                                                   "(Landroid/os/IBinder;)Z");
    g_sb_jni.st_is_top_token = find_static_method(env, st, "isTopVirtualToken",
                                                  "(Landroid/os/IBinder;)Z");
    g_sb_jni.st_calling_pkg = find_static_method(env, st, "callingPackageForToken",
                                                 "(Landroid/os/IBinder;)Ljava/lang/String;");
    g_sb_jni.st_calling_activity = find_static_method(env, st, "callingActivityForToken",
                                                      "(Landroid/os/IBinder;)Landroid/content/ComponentName;");
    g_sb_jni.st_activity_class = find_static_method(env, st, "activityClassForToken",
                                                    "(Landroid/os/IBinder;)Landroid/content/ComponentName;");
    g_sb_jni.st_mark_stopped = find_static_method(env, st, "markStopped",
                                                  "(Landroid/os/IBinder;)Z");
    if (g_sb_jni.permissions_cls) {
        g_sb_jni.perm_request = find_static_method(
            env, g_sb_jni.permissions_cls, "requestFromBinder",
            "([Ljava/lang/String;Landroid/os/IBinder;Ljava/lang/String;I)I");
    }

    jclass lc = g_sb_jni.lifecycle_cls;
    g_sb_jni.lc_finish_affinity = find_static_method(env, lc, "finishAffinityFromBinder",
                                                     "(Landroid/os/IBinder;)Z");
    g_sb_jni.lc_finish_sub_activity = find_static_method(
        env, lc, "finishSubActivityFromBinder",
        "(Landroid/os/IBinder;Ljava/lang/String;I)Z");
    g_sb_jni.lc_launch_activity = find_static_method(
        env, lc, "launchFromBinder",
        "(Landroid/content/Intent;Landroid/os/IBinder;Ljava/lang/String;I)I");
    g_sb_jni.lc_finish_activity = find_static_method(
        env, lc, "finishFromBinder", "(Landroid/os/IBinder;ILandroid/content/Intent;)Z");
    g_sb_jni.lc_back_pressed = find_static_method(
        env, lc, "onBackPressedFromBinder", "(Landroid/os/IBinder;Landroid/os/IBinder;)Z");
    g_sb_jni.lc_activity_destroyed = find_static_method(
        env, lc, "onDestroyedFromBinder", "(Landroid/os/IBinder;)Z");

    if (g_sb_jni.services_cls) {
        jclass sv = g_sb_jni.services_cls;
        g_sb_jni.svc_start = find_static_method(
            env, sv, "startService", "(Landroid/content/Intent;)Landroid/content/ComponentName;");
        g_sb_jni.svc_stop = find_static_method(
            env, sv, "stopService", "(Landroid/content/Intent;)I");
        g_sb_jni.svc_stop_token = find_static_method(
            env, sv, "stopServiceToken", "(Landroid/os/IBinder;I)I");
        g_sb_jni.svc_bind = find_static_method(
            env, sv, "bindService", "(Landroid/content/Intent;Landroid/os/IBinder;)I");
        g_sb_jni.svc_prepare_remote_bind = find_static_method(
            env, sv, "prepareRemoteBind",
            "(Landroid/content/Intent;Landroid/os/IBinder;Ljava/lang/String;)[Ljava/lang/Object;");
        g_sb_jni.svc_unbind = find_static_method(
            env, sv, "unbindService", "(Landroid/os/IBinder;)Z");
        g_sb_jni.svc_remote_connection = find_static_method(
            env, sv, "remoteServiceConnection", "(Landroid/os/IBinder;Z)Landroid/os/IBinder;");
        g_sb_jni.svc_is_local_token = find_static_method(
            env, sv, "isLocalServiceToken", "(Landroid/os/IBinder;)Z");
    }

    if (g_sb_jni.pending_cls) {
        jclass pi = g_sb_jni.pending_cls;
        g_sb_jni.pi_should_intercept = find_static_method(
            env, pi, "shouldIntercept", "(ILjava/lang/String;[Landroid/content/Intent;)Z");
        g_sb_jni.pi_get_sender = find_static_method(
            env, pi, "getIntentSender",
            "(ILjava/lang/String;I[Landroid/content/Intent;I)Landroid/os/IBinder;");
        g_sb_jni.pi_cancel_sender = find_static_method(
            env, pi, "cancelIntentSender", "(Landroid/os/IBinder;)Z");
        g_sb_jni.pi_is_local_sender = find_static_method(
            env, pi, "isLocalSender", "(Landroid/os/IBinder;)Z");
        g_sb_jni.pi_get_info = find_static_method(
            env, pi, "getInfoForSender", "(Landroid/os/IBinder;)I");
        g_sb_jni.pi_send_sender = find_static_method(
            env, pi, "sendIntentSender",
            "(Landroid/os/IBinder;ILandroid/content/Intent;Landroid/os/IBinder;Landroid/os/IBinder;Ljava/lang/String;I)I");
    }

    g_sb_jni.bb_wrap_provider = find_static_method(
        env, g_sb_jni.binder_bridge_cls, "wrapProviderBinder",
        "(Landroid/os/IBinder;Ljava/lang/String;)Landroid/os/IBinder;");
    g_sb_jni.bb_wrap_service = find_static_method(
        env, g_sb_jni.binder_bridge_cls, "wrapServiceBinder",
        "(Ljava/lang/String;Ljava/lang/String;Landroid/os/IBinder;)Landroid/os/IBinder;");

    if (g_sb_jni.gate_cls) {
        g_sb_jni.gate_pkg_info = find_static_method(
            env, g_sb_jni.gate_cls, "packageInfoForNative",
            "(Ljava/lang/String;)Landroid/content/pm/PackageInfo;");
        g_sb_jni.gate_app_info = find_static_method(
            env, g_sb_jni.gate_cls, "applicationInfoForNative",
            "(Ljava/lang/String;)Landroid/content/pm/ApplicationInfo;");
        g_sb_jni.gate_prov_info = find_static_method(
            env, g_sb_jni.gate_cls, "providerInfoForNative",
            "(Ljava/lang/String;)Landroid/content/pm/ProviderInfo;");
        g_sb_jni.gate_provider_binder = find_static_method(
            env, g_sb_jni.gate_cls, "providerBinderForNative",
            "(Ljava/lang/String;)Landroid/os/IBinder;");
    }

    if (!g_sb_jni.parcel_obtain || !g_sb_jni.parcel_native_ptr || !g_sb_jni.parcel_append_from) {
        g_sb_jni.failed = 1;
        pthread_mutex_unlock(&g_sb_lock);
        return 0;
    }

    g_sb_jni.ready = 1;
    pthread_mutex_unlock(&g_sb_lock);
    return 1;
}

SB_HIDDEN jlong sb_aparcel_native_ptr(const AParcel *p) {
    jlong ptr = 0;
    if (p) memcpy(&ptr, (const char *)p + sizeof(void *), sizeof(ptr));
    return ptr;
}

SB_HIDDEN jobject sb_wrap_parcel(JNIEnv *env, const AParcel *p, jlong *saved_ptr) {
    jlong native = sb_aparcel_native_ptr(p);
    if (!native) return NULL;
    jobject jparcel = (*env)->CallStaticObjectMethod(env, g_sb_jni.parcel_cls, g_sb_jni.parcel_obtain);
    if ((*env)->ExceptionCheck(env) || !jparcel) {
        sb_log_clear_exc(env, "sb_wrap_parcel");
        return NULL;
    }
    *saved_ptr = (*env)->GetLongField(env, jparcel, g_sb_jni.parcel_native_ptr);
    (*env)->SetLongField(env, jparcel, g_sb_jni.parcel_native_ptr, native);
    return jparcel;
}

SB_HIDDEN void sb_unwrap_parcel(JNIEnv *env, jobject jparcel, jlong saved_ptr) {
    if (!jparcel) return;
    (*env)->SetLongField(env, jparcel, g_sb_jni.parcel_native_ptr, saved_ptr);
    (*env)->CallVoidMethod(env, jparcel, g_sb_jni.parcel_recycle);
    sb_log_clear_exc(env, "sb_unwrap_parcel");
    (*env)->DeleteLocalRef(env, jparcel);
}

SB_HIDDEN int sb_copy_tail(JNIEnv *env, const AParcel *in, int32_t from_pos, AParcel *fwd) {
    jlong in_saved = 0, fwd_saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &in_saved);
    jobject jfwd = sb_wrap_parcel(env, fwd, &fwd_saved);
    int ok = 0;
    if (jin && jfwd) {
        jint in_size = (*env)->CallIntMethod(env, jin, g_sb_jni.parcel_data_size);
        if (in_size > from_pos) {
            (*env)->CallVoidMethod(env, jfwd, g_sb_jni.parcel_append_from,
                                   jin, (jint)from_pos, (jint)(in_size - from_pos));
        }
        ok = !(*env)->ExceptionCheck(env);
        if (!ok) sb_log_clear_exc(env, "sb_copy_tail");
    }
    if (jfwd) sb_unwrap_parcel(env, jfwd, fwd_saved);
    if (jin) sb_unwrap_parcel(env, jin, in_saved);
    return ok;
}

SB_HIDDEN int sb_copy_reply(JNIEnv *env, const AParcel *remote_reply, AParcel *out) {
    if (!out || !sb_aparcel_native_ptr(out)) return 1;
    AParcel_setDataPosition(out, 0);
    int ok = sb_copy_tail(env, remote_reply, 0, out);
    if (ok) AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_typed_reply(JNIEnv *env, AParcel *out, jobject obj) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_typed_object, obj, (jint)1);
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_typed_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_string_reply(JNIEnv *env, AParcel *out, const char *value) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    jstring js = value ? (*env)->NewStringUTF(env, value) : NULL;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_string, js);
    if (js) (*env)->DeleteLocalRef(env, js);
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_string_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_string_array_reply(JNIEnv *env, AParcel *out, const char *single) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_int, single ? (jint)1 : (jint)0);
    if (single) {
        jstring js = (*env)->NewStringUTF(env, single);
        (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_string, js);
        if (js) (*env)->DeleteLocalRef(env, js);
    }
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_string_array_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_int_reply(AParcel *out, int32_t value) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    int ok = AParcel_writeInt32(out, 0) == STATUS_OK &&
             AParcel_writeInt32(out, value) == STATUS_OK;
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_bool_reply(JNIEnv *env, AParcel *out, int value) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_bool, value ? JNI_TRUE : JNI_FALSE);
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_bool_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_binder_reply(JNIEnv *env, AParcel *out, jobject binder) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    jlong saved = 0;
    jobject jout = sb_wrap_parcel(env, out, &saved);
    if (!jout) return 0;
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_no_exception);
    (*env)->CallVoidMethod(env, jout, g_sb_jni.parcel_write_strong_binder, binder);
    int ok = !(*env)->ExceptionCheck(env);
    if (!ok) sb_log_clear_exc(env, "sb_write_binder_reply");
    sb_unwrap_parcel(env, jout, saved);
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_empty_ok_reply(AParcel *out) {
    if (!out || !sb_aparcel_native_ptr(out)) return 0;
    AParcel_setDataPosition(out, 0);
    int ok = AParcel_writeInt32(out, 0) == STATUS_OK;
    AParcel_setDataPosition(out, 0);
    return ok;
}

SB_HIDDEN int sb_write_optional_empty_ok(AParcel *out) {
    if (out && sb_aparcel_native_ptr(out)) {
        return sb_write_empty_ok_reply(out) ? 1 : -1;
    }
    return 1;
}

SB_HIDDEN jobject sb_read_leading_binder(JNIEnv *env, const AParcel *in, int32_t sp) {
    return sb_read_binder_prefix(env, in, sp, NULL);
}

SB_HIDDEN jobject sb_read_binder_prefix(JNIEnv *env, const AParcel *in, int32_t sp, int32_t *tail) {
    jlong saved = 0;
    jobject jin = sb_wrap_parcel(env, in, &saved);
    if (!jin) return NULL;
    (*env)->CallVoidMethod(env, jin, g_sb_jni.parcel_set_data_pos, (jint)sp);
    jobject binder = (*env)->CallObjectMethod(env, jin, g_sb_jni.parcel_read_strong_binder);
    (*env)->ExceptionClear(env);
    if (tail) *tail = AParcel_getDataPosition(in);
    sb_unwrap_parcel(env, jin, saved);
    AParcel_setDataPosition(in, sp);
    return binder;
}

SB_HIDDEN jint sb_resolve_tx(JNIEnv *env, const char *stub, const char *field) {
    jclass cls = (*env)->FindClass(env, stub);
    if (!cls) { (*env)->ExceptionClear(env); return -1; }
    jfieldID fid = (*env)->GetStaticFieldID(env, cls, field, "I");
    jint v = fid ? (*env)->GetStaticIntField(env, cls, fid) : -1;
    (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, cls);
    return v;
}

SB_HIDDEN int sb_jstring_equals(JNIEnv *env, jstring s, const char *utf8) {
    if (!s || !utf8) return 0;
    const char *c = (*env)->GetStringUTFChars(env, s, NULL);
    if (!c) return 0;
    int eq = (strcmp(c, utf8) == 0);
    (*env)->ReleaseStringUTFChars(env, s, c);
    return eq;
}

SB_HIDDEN jstring sb_replace_pkg_in_jstring(JNIEnv *env, jstring s, int *changed) {
    if (changed) *changed = 0;
    const char *guest_pkg = sb_guest_pkg();
    const char *host_pkg = sb_host_pkg();
    if (!s || !guest_pkg[0]) return s;
    const char *src = (*env)->GetStringUTFChars(env, s, NULL);
    if (!src) return s;
    if (strcmp(src, guest_pkg) == 0) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        if (changed) *changed = 1;
        return (*env)->NewStringUTF(env, host_pkg);
    }
    const char *hit = strstr(src, guest_pkg);
    if (!hit) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        return s;
    }
    // Avoid rewriting component paths like com.foo.bar/.MainActivity? Keep guest class names
    // intact only when the caller explicitly handles Intent/ComponentName; for generic strings
    // only replace exact package or "package:<pkg>" / "<pkg>:" prefixes.
    size_t g_len = strlen(guest_pkg);
    char after = hit[g_len];
    int exact_or_prefix = (hit == src && (after == '\0' || after == ':' || after == ' '))
                       || (strncmp(src, "package:", 8) == 0 && strcmp(src + 8, guest_pkg) == 0);
    if (!exact_or_prefix) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        return s;
    }
    size_t h_len = strlen(host_pkg);
    size_t src_len = strlen(src);
    char out[512];
    size_t pre = (size_t)(hit - src);
    size_t tail = src_len - pre - g_len;
    if (pre + h_len + tail >= sizeof(out)) {
        (*env)->ReleaseStringUTFChars(env, s, src);
        return s;
    }
    memcpy(out, src, pre);
    memcpy(out + pre, host_pkg, h_len);
    memcpy(out + pre + h_len, hit + g_len, tail + 1);
    (*env)->ReleaseStringUTFChars(env, s, src);
    if (changed) *changed = 1;
    return (*env)->NewStringUTF(env, out);
}

static int rewrite_attr_state_depth(JNIEnv *env, jobject state, int depth) {
    if (!state || !g_sb_jni.attr_state_pkg || depth > 4) return 0;
    const char *guest_pkg = sb_guest_pkg();
    const char *host_pkg = sb_host_pkg();
    int modified = 0;
    jstring pkg = (jstring)(*env)->GetObjectField(env, state, g_sb_jni.attr_state_pkg);
    if (pkg && sb_jstring_equals(env, pkg, guest_pkg)) {
        jstring jhost = (*env)->NewStringUTF(env, host_pkg);
        (*env)->SetObjectField(env, state, g_sb_jni.attr_state_pkg, jhost);
        if (jhost) (*env)->DeleteLocalRef(env, jhost);
        if (g_sb_jni.attr_state_tag) {
            (*env)->SetObjectField(env, state, g_sb_jni.attr_state_tag, NULL);
        }
        if (g_sb_jni.attr_state_uid) {
            (*env)->SetIntField(env, state, g_sb_jni.attr_state_uid, (jint)getuid());
        }
        if (g_sb_jni.attr_state_pid) {
            (*env)->SetIntField(env, state, g_sb_jni.attr_state_pid, (jint)getpid());
        }
        modified = 1;
    }
    if (pkg) (*env)->DeleteLocalRef(env, pkg);
    if (g_sb_jni.attr_state_next) {
        jobjectArray next = (jobjectArray)(*env)->GetObjectField(env, state, g_sb_jni.attr_state_next);
        if (next) {
            jsize n = (*env)->GetArrayLength(env, next);
            for (jsize i = 0; i < n; ++i) {
                jobject child = (*env)->GetObjectArrayElement(env, next, i);
                if (child) {
                    modified |= rewrite_attr_state_depth(env, child, depth + 1);
                    (*env)->DeleteLocalRef(env, child);
                }
            }
            (*env)->DeleteLocalRef(env, next);
        }
    }
    return modified;
}

SB_HIDDEN int sb_rewrite_attr_source_obj(JNIEnv *env, jobject obj, int is_state) {
    if (!obj || !g_sb_jni.attr_state_pkg) return 0;
    jobject state = is_state ? obj
        : (g_sb_jni.attr_m_state ? (*env)->GetObjectField(env, obj, g_sb_jni.attr_m_state) : NULL);
    if (!state) return 0;
    int modified = rewrite_attr_state_depth(env, state, 0);
    if (!is_state) (*env)->DeleteLocalRef(env, state);
    if ((*env)->ExceptionCheck(env)) sb_log_clear_exc(env, "sb_rewrite_attr_source_obj");
    return modified;
}

SB_HIDDEN int sb_is_gate_package(const char *name) {
    return name && (strcmp(name, "com.pipi.pico520") == 0 ||
                    strcmp(name, "com.pipi.pipi520x") == 0);
}

SB_HIDDEN int sb_is_gate_authority(const char *name) {
    return name && (strcmp(name, "com.pipi.pico520.provider") == 0 ||
                    strcmp(name, "com.pipi.pipi520x.provider") == 0);
}

static jobject gate_call(JNIEnv *env, jmethodID method, jstring argument) {
    if (!g_sb_jni.gate_cls || !method) return NULL;
    jobject result = (*env)->CallStaticObjectMethod(env, g_sb_jni.gate_cls, method, argument);
    if ((*env)->ExceptionCheck(env)) {
        sb_log_clear_exc(env, "VrmooGateStub");
        return NULL;
    }
    return result;
}

static jobject content_provider_proxy(JNIEnv *env, jobject binder) {
    jclass native_cls = (*env)->FindClass(env, "android/content/ContentProviderNative");
    if (!native_cls) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return NULL;
    }
    jmethodID as_iface = (*env)->GetStaticMethodID(
        env, native_cls, "asInterface", "(Landroid/os/IBinder;)Landroid/content/IContentProvider;");
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        as_iface = NULL;
    }
    jobject provider = NULL;
    if (as_iface) {
        provider = (*env)->CallStaticObjectMethod(env, native_cls, as_iface, binder);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "gate asInterface");
            provider = NULL;
        }
    }
    (*env)->DeleteLocalRef(env, native_cls);
    return provider;
}

static jobject new_gate_holder(JNIEnv *env, jobject info, jobject provider) {
    jclass holder_cls = (*env)->FindClass(env, "android/app/ContentProviderHolder");
    if (!holder_cls) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return NULL;
    }
    jobject holder = NULL;
    jmethodID ctor = (*env)->GetMethodID(env, holder_cls, "<init>",
                                         "(Landroid/content/pm/ProviderInfo;)V");
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        ctor = NULL;
    }
    if (ctor) {
        holder = (*env)->NewObject(env, holder_cls, ctor, info);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "gate holder ctor");
            holder = NULL;
        }
    }
    if (!holder) {
        // Some ROMs hide the constructor; allocate and fill the fields.
        holder = (*env)->AllocObject(env, holder_cls);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            holder = NULL;
        }
        if (holder) {
            jfieldID info_fid = (*env)->GetFieldID(env, holder_cls, "info",
                                                   "Landroid/content/pm/ProviderInfo;");
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                info_fid = NULL;
            }
            if (info_fid) (*env)->SetObjectField(env, holder, info_fid, info);
        }
    }
    if (holder) {
        (*env)->SetObjectField(env, holder, g_sb_jni.cp_holder_provider, provider);
        // The system server has no provider record for this synthetic holder,
        // so its `connection` is null. Mark it as not needing release, otherwise
        // ActivityThread calls IActivityManager.refContentProvider(null, ...)
        // and the NPE thrown back into the guest rejects the lookup.
        jfieldID no_release = (*env)->GetFieldID(env, holder_cls, "noReleaseNeeded", "Z");
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            no_release = NULL;
        }
        if (no_release) (*env)->SetBooleanField(env, holder, no_release, JNI_TRUE);
        if ((*env)->ExceptionCheck(env)) {
            sb_log_clear_exc(env, "gate holder fields");
            (*env)->DeleteLocalRef(env, holder);
            holder = NULL;
        }
    }
    (*env)->DeleteLocalRef(env, holder_cls);
    return holder;
}

// Builds an android.app.ContentProviderHolder for the virtual vip_status
// provider of a Pipi companion authority, wired to a real local
// IContentProvider binder created by VrmooGateStub.
SB_HIDDEN jobject sb_gate_provider_holder(JNIEnv *env, const char *authority) {
    if (!env || !sb_is_gate_authority(authority) || !g_sb_jni.gate_prov_info ||
        !g_sb_jni.gate_provider_binder || !g_sb_jni.cp_holder_provider)
        return NULL;
    jstring ja = (*env)->NewStringUTF(env, authority);
    if (!ja) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return NULL;
    }
    jobject info = gate_call(env, g_sb_jni.gate_prov_info, ja);
    jobject binder = gate_call(env, g_sb_jni.gate_provider_binder, ja);
    (*env)->DeleteLocalRef(env, ja);
    jobject holder = NULL;
    if (info && binder) {
        jobject provider = content_provider_proxy(env, binder);
        if (provider) {
            holder = new_gate_holder(env, info, provider);
            (*env)->DeleteLocalRef(env, provider);
        }
    }
    if (info) (*env)->DeleteLocalRef(env, info);
    if (binder) (*env)->DeleteLocalRef(env, binder);
    return holder;
}
