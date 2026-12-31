// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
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
    private static final String APPOPS_STUB = "com.android.internal.app.IAppOpsService$Stub";
    private static boolean installed;

    private GuestPackageCompat() {}

    static synchronized void install(Context app, File guestApk, PackageInfo parsedInfo) {
        install(app, guestApk, parsedInfo, null);
    }

    static synchronized void install(Context app, File guestApk, PackageInfo parsedInfo,
                                     String primaryActivity) {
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
            if (guestInfo.activities != null) {
                for (ActivityInfo info : guestInfo.activities) {
                    if (info != null) info.applicationInfo = guestInfo.applicationInfo;
                }
            }
            if (guestInfo.providers != null) {
                for (ProviderInfo info : guestInfo.providers) {
                    if (info != null) info.applicationInfo = guestInfo.applicationInfo;
                }
            }

            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Field sPmField = atCls.getDeclaredField("sPackageManager");
            sPmField.setAccessible(true);
            Object origPm = sPmField.get(null);
            if (!(origPm instanceof IInterface)) return;
            IBinder realBinder = ((IInterface) origPm).asBinder();
            if (realBinder == null) return;

            int[] txCodes = GuestBinderProxy.resolvePackageManagerTxCodes();
            IBinder proxyBinder = GuestBinderProxy.wrapPackageManager(
                    realBinder, guestPkg, hostPkg, guestInfo, primaryActivity, txCodes);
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
            GuestBinderProxy.cacheServiceBinder("package", proxyBinder);
            disableCache("disablePackageInfoCache");
            disableCache("disableApplicationInfoCache");
            disableCache("clearPackageNameCache");
            installed = true;
            Log.i(TAG, "GuestPackageCompat AIBinder proxy installed for " + guestPkg
                    + " v" + guestInfo.versionName + " (" + stubProxy.getClass().getName()
                    + ", txPkg=" + txCodes[GuestBinderProxy.PM_TX_GET_PKG]
                    + ", txPkgVer=" + txCodes[GuestBinderProxy.PM_TX_GET_PKG_VERSIONED]
                    + ", txApp=" + txCodes[GuestBinderProxy.PM_TX_GET_APP]
                    + ", txAct=" + txCodes[GuestBinderProxy.PM_TX_GET_ACT]
                    + ", txInst=" + txCodes[GuestBinderProxy.PM_TX_GET_INSTALLER]
                    + ", txUid=" + txCodes[GuestBinderProxy.PM_TX_GET_UID]
                    + ", txPerm=" + txCodes[GuestBinderProxy.PM_TX_CHECK_PERM]
                    + ", txProv=" + txCodes[GuestBinderProxy.PM_TX_GET_PROVIDER] + ")");
            installAppOpsProxy(app, guestPkg, hostPkg);
        } catch (Throwable t) {
            Log.w(TAG, "GuestPackageCompat unavailable: " + t.getMessage());
        }
    }

    private static void installAppOpsProxy(Context app, String guestPkg, String hostPkg) {
        try {
            IBinder realBinder = null;
            Object appOps = app.getSystemService(Context.APP_OPS_SERVICE);
            Field serviceField = appOps != null ? findField(appOps.getClass(), "mService") : null;
            try {
                Class<?> sm = Class.forName("android.os.ServiceManager");
                Object b = sm.getMethod("getService", String.class).invoke(null, "appops");
                if (b instanceof IBinder) realBinder = (IBinder) b;
            } catch (Throwable ignored) {
            }
            if (realBinder == null && serviceField != null) {
                Object svc = serviceField.get(appOps);
                if (svc instanceof IInterface) realBinder = ((IInterface) svc).asBinder();
            }
            if (realBinder == null) return;

            int[] txCodes = GuestBinderProxy.resolveAppOpsTxCodes();
            IBinder proxyBinder = GuestBinderProxy.wrapAppOps(realBinder, guestPkg, hostPkg, txCodes);
            Object stubProxy = GuestBinderProxy.asInterface(APPOPS_STUB, proxyBinder);
            if (stubProxy == null || java.lang.reflect.Proxy.isProxyClass(stubProxy.getClass())) {
                Log.w(TAG, "GuestPackageCompat IAppOpsService proxy rejected: "
                        + (stubProxy == null ? "null" : stubProxy.getClass().getName()));
                return;
            }
            GuestBinderProxy.cacheServiceBinder("appops", proxyBinder);
            if (serviceField != null) {
                serviceField.set(appOps, stubProxy);
            }
            Log.i(TAG, "GuestPackageCompat IAppOpsService AIBinder proxy installed for " + guestPkg
                    + " (" + stubProxy.getClass().getName()
                    + ", txCheck=" + txCodes[GuestBinderProxy.APPOPS_TX_CHECK_OP]
                    + ", txRaw=" + txCodes[GuestBinderProxy.APPOPS_TX_CHECK_OP_RAW]
                    + ", txNote=" + txCodes[GuestBinderProxy.APPOPS_TX_NOTE_OP]
                    + ", txPkg=" + txCodes[GuestBinderProxy.APPOPS_TX_CHECK_PKG]
                    + ", txStart=" + txCodes[GuestBinderProxy.APPOPS_TX_START_OP]
                    + ", txFinish=" + txCodes[GuestBinderProxy.APPOPS_TX_FINISH_OP] + ")");
        } catch (Throwable t) {
            Log.w(TAG, "GuestPackageCompat IAppOpsService unavailable: " + t.getMessage());
        }
    }

    // Invoked from native binder_proxy_pm.c after forwarding host getPackageInfo*.
    @SuppressWarnings("deprecation")
    static void patchHostPackageInfo(PackageInfo host, PackageInfo guest) {
        if (guest.versionName != null) host.versionName = guest.versionName;
        host.versionCode = guest.versionCode;
        host.setLongVersionCode(guest.getLongVersionCode());
        patchHostApplicationInfo(host.applicationInfo, guest);
    }

    // Invoked from native binder_proxy_pm.c after forwarding host getApplicationInfo.
    static void patchHostApplicationInfo(ApplicationInfo host, PackageInfo guest) {
        if (host != null && guest != null && guest.applicationInfo != null
                && guest.applicationInfo.metaData != null) {
            Bundle merged = new Bundle();
            if (host.metaData != null) merged.putAll(host.metaData);
            merged.putAll(guest.applicationInfo.metaData);
            host.metaData = merged;
        }
    }

    // Invoked from native binder_proxy_pm.c after forwarding host getActivityInfo.
    static void patchHostActivityInfo(ActivityInfo host, PackageInfo guest, String primaryActivity) {
        if (host == null || guest == null) return;
        if (!StubActivity.class.getName().equals(host.name) && !GuestActivity.isStub(host.name)) return;
        String pvrType = host.metaData != null ? host.metaData.getString("pvr.app.type") : null;
        String libName = host.metaData != null ? host.metaData.getString("android.app.lib_name") : null;
        ActivityInfo guestAct = findGuestActivityInfo(guest, primaryActivity, host.name);
        if (guestAct != null && guestAct.metaData != null) {
            Bundle merged = new Bundle();
            if (host.metaData != null) merged.putAll(host.metaData);
            merged.putAll(guestAct.metaData);
            if (pvrType != null) merged.putString("pvr.app.type", pvrType);
            if (libName != null) merged.putString("android.app.lib_name", libName);
            host.metaData = merged;
        }
        patchHostApplicationInfo(host.applicationInfo, guest);
    }

    // Invoked from native binder_proxy_pm.c for guest getActivityInfo.
    static ActivityInfo findGuestActivityInfo(PackageInfo guest, String primaryActivity, String clsName) {
        if (guest == null || guest.activities == null || clsName == null) return null;
        String wanted = StubActivity.class.getName().equals(clsName) && primaryActivity != null
                ? primaryActivity : clsName;
        for (ActivityInfo info : guest.activities) {
            if (info != null && wanted.equals(info.name)) return info;
        }
        return null;
    }

    // Invoked from native binder_proxy_pm.c for guest/host getProviderInfo.
    static ProviderInfo findGuestProviderInfo(PackageInfo guest, String clsName) {
        if (guest == null || guest.providers == null || clsName == null) return null;
        for (ProviderInfo info : guest.providers) {
            if (info != null && clsName.equals(info.name)) return info;
        }
        return null;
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
