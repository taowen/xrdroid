// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.pm.PackageInfo;
import android.os.IBinder;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Bridge to the native libbinder_ndk proxy layer (binder_proxy.c).
 * Wrapping the real IBinder keeps framework singletons as genuine *$Stub$Proxy
 * instances instead of Java java.lang.reflect.Proxy objects.
 */
final class GuestBinderProxy {
    private static final String TAG = "XRdroid";

    private GuestBinderProxy() {}

    static native IBinder wrapActivityTaskManager(IBinder realBinder, String guestPkg, String hostPkg,
                                                    int txStartActivity, int txStartActivityAsUser);

    static native IBinder wrapPackageManager(IBinder realBinder, String guestPkg, String hostPkg,
                                             PackageInfo guestInfo, int txGetPackageInfo,
                                             int txGetPackageInfoVersioned, int txGetApplicationInfo);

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
