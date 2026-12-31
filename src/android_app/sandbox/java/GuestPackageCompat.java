// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Process;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * Port of sanbuff-cpp's native AIBinder PackageManager shim for the single-APK
 * sandbox (vdesk_compat_pm.c). ActivityThread.sPackageManager and
 * ApplicationPackageManager.mPM stay genuine IPackageManager$Stub$Proxy
 * instances while host queries expose the guest's version/meta-data and guest
 * package queries return the guest archive's PackageInfo/ApplicationInfo.
 */
final class GuestPackageCompat {
    private static final String TAG = "XRdroid";
    private static final String PM_STUB = "android.content.pm.IPackageManager$Stub";
    private static boolean installed;

    private GuestPackageCompat() {}

    static synchronized void install(Context app, File guestApk, PackageInfo parsedInfo) {
        if (installed || app == null || guestApk == null) return;
        try {
            String hostPkg = app.getPackageName();
            PackageManager pm = app.getPackageManager();
            int flags = PackageManager.GET_META_DATA | PackageManager.GET_ACTIVITIES
                    | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                    | PackageManager.GET_PROVIDERS | PackageManager.GET_PERMISSIONS
                    | PackageManager.GET_CONFIGURATIONS;
            PackageInfo archive = pm.getPackageArchiveInfo(guestApk.getPath(), flags);
            PackageInfo guestInfo = archive != null ? archive : parsedInfo;
            if (guestInfo == null || guestInfo.packageName == null || guestInfo.applicationInfo == null) return;
            String guestPkg = guestInfo.packageName;
            String apkPath = guestApk.getPath();
            String libDir = guestApk.getParent();
            String dataDir = new File(app.getApplicationInfo().dataDir,
                    "virtual/default/" + guestPkg).getPath();

            guestInfo.applicationInfo.sourceDir = apkPath;
            guestInfo.applicationInfo.publicSourceDir = apkPath;
            guestInfo.applicationInfo.nativeLibraryDir = libDir;
            guestInfo.applicationInfo.dataDir = dataDir;
            guestInfo.applicationInfo.uid = Process.myUid();

            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Field sPmField = atCls.getDeclaredField("sPackageManager");
            sPmField.setAccessible(true);
            Object origPm = sPmField.get(null);
            if (!(origPm instanceof IInterface)) return;
            IBinder realBinder = ((IInterface) origPm).asBinder();
            if (realBinder == null) return;

            int txGetPkg = GuestBinderProxy.resolveTransactionCode(PM_STUB, "getPackageInfo");
            int txGetPkgVer = GuestBinderProxy.resolveTransactionCode(PM_STUB, "getPackageInfoVersioned");
            int txGetApp = GuestBinderProxy.resolveTransactionCode(PM_STUB, "getApplicationInfo");

            IBinder proxyBinder = GuestBinderProxy.wrapPackageManager(
                    realBinder, guestPkg, hostPkg, guestInfo, txGetPkg, txGetPkgVer, txGetApp);
            Object stubProxy = GuestBinderProxy.asInterface(PM_STUB, proxyBinder);
            if (stubProxy == null || java.lang.reflect.Proxy.isProxyClass(stubProxy.getClass())) {
                Log.w(TAG, "GuestPackageCompat AIBinder proxy rejected: "
                        + (stubProxy == null ? "null" : stubProxy.getClass().getName()));
                return;
            }

            sPmField.set(null, stubProxy);
            try {
                Field mPmField = findField(pm.getClass(), "mPM");
                if (mPmField != null) mPmField.set(pm, stubProxy);
            } catch (Throwable ignored) {
            }
            disableCache("disablePackageInfoCache");
            disableCache("disableApplicationInfoCache");
            disableCache("clearPackageNameCache");
            installed = true;
            Log.i(TAG, "GuestPackageCompat AIBinder proxy installed for " + guestPkg
                    + " v" + guestInfo.versionName + " (" + stubProxy.getClass().getName()
                    + ", txPkg=" + txGetPkg + ", txPkgVer=" + txGetPkgVer
                    + ", txApp=" + txGetApp + ")");
        } catch (Throwable t) {
            Log.w(TAG, "GuestPackageCompat unavailable: " + t.getMessage());
        }
    }

    // Invoked from native binder_proxy.c after forwarding host getPackageInfo*.
    @SuppressWarnings("deprecation")
    static void patchHostPackageInfo(PackageInfo host, PackageInfo guest) {
        if (guest.versionName != null) host.versionName = guest.versionName;
        host.versionCode = guest.versionCode;
        host.setLongVersionCode(guest.getLongVersionCode());
        if (host.applicationInfo != null && guest.applicationInfo != null
                && guest.applicationInfo.metaData != null) {
            Bundle merged = new Bundle();
            if (host.applicationInfo.metaData != null) merged.putAll(host.applicationInfo.metaData);
            merged.putAll(guest.applicationInfo.metaData);
            host.applicationInfo.metaData = merged;
        }
    }

    private static void disableCache(String methodName) {
        try {
            Method m = PackageManager.class.getDeclaredMethod(methodName);
            m.setAccessible(true);
            m.invoke(null);
        } catch (Throwable ignored) {
        }
    }

    private static Field findField(Class<?> cls, String name) {
        for (Class<?> c = cls; c != null; c = c.getSuperclass()) {
            try {
                Field f = c.getDeclaredField(name);
                f.setAccessible(true);
                return f;
            } catch (NoSuchFieldException ignored) {
            }
        }
        return null;
    }
}
