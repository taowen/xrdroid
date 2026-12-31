// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.VersionedPackage;
import android.os.Bundle;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.Process;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

/**
 * Port of sanbuff-cpp's PackageManager identity/version/metadata shim for the
 * single-APK sandbox. Host package queries keep Venture's packageName, uid,
 * paths and signingInfo intact while exposing the guest's version and
 * merged meta-data so Unity/Unreal titles report their real version. Explicit
 * queries for the guest package name return a copy of the guest archive's
 * PackageInfo/ApplicationInfo.
 */
final class GuestPackageCompat {
    private static final String TAG = "XRdroid";
    private static boolean installed;

    private GuestPackageCompat() {}

    static synchronized void install(Context app, File guestApk, PackageInfo parsedInfo) {
        if (installed || app == null || guestApk == null) return;
        try {
            final String hostPkg = app.getPackageName();
            PackageManager pm = app.getPackageManager();
            int flags = PackageManager.GET_META_DATA | PackageManager.GET_ACTIVITIES
                    | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                    | PackageManager.GET_PROVIDERS | PackageManager.GET_PERMISSIONS
                    | PackageManager.GET_CONFIGURATIONS;
            PackageInfo archive = pm.getPackageArchiveInfo(guestApk.getPath(), flags);
            final PackageInfo guestInfo = archive != null ? archive : parsedInfo;
            if (guestInfo == null || guestInfo.packageName == null || guestInfo.applicationInfo == null) return;
            final String guestPkg = guestInfo.packageName;
            final String apkPath = guestApk.getPath();
            final String libDir = guestApk.getParent();
            final String dataDir = new File(app.getApplicationInfo().dataDir,
                    "virtual/default/" + guestPkg).getPath();

            guestInfo.applicationInfo.sourceDir = apkPath;
            guestInfo.applicationInfo.publicSourceDir = apkPath;
            guestInfo.applicationInfo.nativeLibraryDir = libDir;
            guestInfo.applicationInfo.dataDir = dataDir;
            guestInfo.applicationInfo.uid = Process.myUid();

            Class<?> atCls = Class.forName("android.app.ActivityThread");
            Field sPmField = atCls.getDeclaredField("sPackageManager");
            sPmField.setAccessible(true);
            final Object origPm = sPmField.get(null);
            if (origPm == null || Proxy.isProxyClass(origPm.getClass())) return;

            Class<?> iPmCls = Class.forName("android.content.pm.IPackageManager");
            Object proxy = Proxy.newProxyInstance(
                    iPmCls.getClassLoader(),
                    new Class<?>[]{iPmCls},
                    new InvocationHandler() {
                        @Override
                        public Object invoke(Object p, Method method, Object[] args) throws Throwable {
                            String name = method.getName();
                            if ("equals".equals(name)) {
                                return Boolean.valueOf(p == (args != null && args.length > 0 ? args[0] : null));
                            }
                            if ("hashCode".equals(name)) {
                                return Integer.valueOf(System.identityHashCode(p));
                            }
                            if ("toString".equals(name)) {
                                return "XRdroidPackageManager(" + origPm + ")";
                            }
                            String target = null;
                            if (args != null && args.length > 0) {
                                if ("getPackageInfo".equals(name) || "getApplicationInfo".equals(name)) {
                                    if (args[0] instanceof String) target = (String) args[0];
                                } else if ("getPackageInfoVersioned".equals(name)) {
                                    if (args[0] instanceof VersionedPackage)
                                        target = ((VersionedPackage) args[0]).getPackageName();
                                }
                            }
                            if (guestPkg.equals(target)) {
                                if ("getApplicationInfo".equals(name))
                                    return copyParcelable(guestInfo.applicationInfo, ApplicationInfo.CREATOR);
                                return copyParcelable(guestInfo, PackageInfo.CREATOR);
                            }
                            Object result = invokeUnwrapped(origPm, method, args);
                            if (hostPkg.equals(target) && result instanceof PackageInfo
                                    && ("getPackageInfo".equals(name) || "getPackageInfoVersioned".equals(name))) {
                                patchHostPackageInfo((PackageInfo) result, guestInfo);
                            }
                            return result;
                        }
                    });

            sPmField.set(null, proxy);
            try {
                Field mPmField = findField(pm.getClass(), "mPM");
                if (mPmField != null) mPmField.set(pm, proxy);
            } catch (Throwable ignored) {
            }
            disableCache("disablePackageInfoCache");
            disableCache("disableApplicationInfoCache");
            disableCache("clearPackageNameCache");
            installed = true;
            Log.i(TAG, "GuestPackageCompat installed for " + guestPkg + " v" + guestInfo.versionName);
        } catch (Throwable t) {
            Log.w(TAG, "GuestPackageCompat unavailable: " + t.getMessage());
        }
    }

    @SuppressWarnings("deprecation")
    private static void patchHostPackageInfo(PackageInfo host, PackageInfo guest) {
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

    private static <T extends Parcelable> T copyParcelable(T source, Parcelable.Creator<T> creator) {
        Parcel p = Parcel.obtain();
        try {
            source.writeToParcel(p, 0);
            p.setDataPosition(0);
            return creator.createFromParcel(p);
        } catch (Throwable ignored) {
            return source;
        } finally {
            p.recycle();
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

    private static Object invokeUnwrapped(Object target, Method method, Object[] args) throws Throwable {
        try {
            return method.invoke(target, args);
        } catch (InvocationTargetException e) {
            throw e.getCause();
        }
    }
}
