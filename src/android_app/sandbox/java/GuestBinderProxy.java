// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.pm.PackageInfo;
import android.os.IBinder;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.Map;

/**
 * Bridge to the native libbinder_ndk proxy layer (binder_proxy.c).
 * Wrapping the real IBinder keeps framework singletons as genuine *$Stub$Proxy
 * instances instead of Java java.lang.reflect.Proxy objects.
 */
final class GuestBinderProxy {
    private static final String TAG = "XRdroid";

    private GuestBinderProxy() {}

    static final int PM_TX_GET_PKG = 0;
    static final int PM_TX_GET_PKG_VERSIONED = 1;
    static final int PM_TX_GET_APP = 2;
    static final int PM_TX_GET_ACT = 3;
    static final int PM_TX_GET_INSTALLER = 4;
    static final int PM_TX_GET_UID = 5;
    static final int PM_TX_CHECK_PERM = 6;
    static final int PM_TX_GET_PROVIDER = 7;

    static final int APPOPS_TX_CHECK_OP = 0;
    static final int APPOPS_TX_CHECK_OP_RAW = 1;
    static final int APPOPS_TX_NOTE_OP = 2;
    static final int APPOPS_TX_CHECK_PKG = 3;
    static final int APPOPS_TX_START_OP = 4;
    static final int APPOPS_TX_FINISH_OP = 5;

    static native IBinder wrapActivityTaskManager(IBinder realBinder, String guestPkg, String hostPkg,
                                                    int txStartActivity, int txStartActivityAsUser);

    static native IBinder wrapPackageManager(IBinder realBinder, String guestPkg, String hostPkg,
                                             PackageInfo guestInfo, String primaryActivity,
                                             int[] txCodes);

    static native IBinder wrapAppOps(IBinder realBinder, String guestPkg, String hostPkg,
                                     int[] txCodes);

    static int[] resolvePackageManagerTxCodes() {
        String pmStub = "android.content.pm.IPackageManager$Stub";
        int txUid = resolveTransactionCode(pmStub, "getPackageUid");
        if (txUid <= 0) txUid = resolveTransactionCode(pmStub, "getPackageUidAsUser");
        return new int[]{
            resolveTransactionCode(pmStub, "getPackageInfo"),
            resolveTransactionCode(pmStub, "getPackageInfoVersioned"),
            resolveTransactionCode(pmStub, "getApplicationInfo"),
            resolveTransactionCode(pmStub, "getActivityInfo"),
            resolveTransactionCode(pmStub, "getInstallerPackageName"),
            txUid,
            resolveTransactionCode(pmStub, "checkPermission"),
            resolveTransactionCode(pmStub, "getProviderInfo"),
        };
    }

    static int[] resolveAppOpsTxCodes() {
        String stub = "com.android.internal.app.IAppOpsService$Stub";
        return new int[]{
            resolveTransactionCode(stub, "checkOperation"),
            resolveTransactionCode(stub, "checkOperationRaw"),
            resolveTransactionCode(stub, "noteOperation"),
            resolveTransactionCode(stub, "checkPackage"),
            resolveTransactionCode(stub, "startOperation"),
            resolveTransactionCode(stub, "finishOperation"),
        };
    }

    @SuppressWarnings("unchecked")
    static void cacheServiceBinder(String serviceName, IBinder proxyBinder) {
        if (serviceName == null || proxyBinder == null) return;
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            Field sCacheField = sm.getDeclaredField("sCache");
            sCacheField.setAccessible(true);
            Object cache = sCacheField.get(null);
            if (cache instanceof Map) {
                ((Map<String, IBinder>) cache).put(serviceName, proxyBinder);
            }
        } catch (Throwable t) {
            Log.w(TAG, "Cannot update ServiceManager.sCache[" + serviceName + "]: " + t.getMessage());
        }
    }

    static int resolveTransactionCode(String stubClassName, String methodName) {
        try {
            Class<?> stub = Class.forName(stubClassName);
            try {
                Field f = stub.getDeclaredField("TRANSACTION_" + methodName);
                f.setAccessible(true);
                return f.getInt(null);
            } catch (Throwable ignored) {
            }
            try {
                Method getName = stub.getDeclaredMethod("getDefaultTransactionName", int.class);
                getName.setAccessible(true);
                for (int code = 1; code <= 300; ++code) {
                    Object name = getName.invoke(null, Integer.valueOf(code));
                    if (methodName.equals(name)) return code;
                }
            } catch (Throwable ignored) {
            }
        } catch (Throwable t) {
            Log.w(TAG, "Cannot inspect stub " + stubClassName + ": " + t.getMessage());
        }
        Log.w(TAG, "Could not resolve transaction code " + stubClassName + "." + methodName);
        return -1;
    }

    static Object asInterface(String stubClassName, IBinder binder) {
        if (binder == null) return null;
        try {
            Class<?> stub = Class.forName(stubClassName);
            Method asInterface = stub.getMethod("asInterface", IBinder.class);
            return asInterface.invoke(null, binder);
        } catch (Throwable t) {
            Log.w(TAG, "asInterface failed for " + stubClassName + ": " + t.getMessage());
            return null;
        }
    }
}
