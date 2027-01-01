// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ProviderInfo;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Process;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.Method;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;

/**
 * VR companion-app gate shared by the vrmoo/Pipi repacks (Photon, Pistol Whip).
 * The guest calls PackageValidator.exitIfPackageNotFound in its activity
 * onCreate: it first looks up the companion package (com.pipi.pico520 or
 * com.pipi.pipi520x), then reads the login/VIP state from that package's
 * vip_status provider, and calls System.exit(0) when either step fails.
 *
 * The sandbox has no companion app installed, so the guest gets killed during
 * the lookup. This object fabricates the package info and the provider for the
 * missing side only: a real companion app installed on the device still wins
 * because the native hooks only substitute this when the real package manager
 * lookup fails. Ported from arctrl VrmooGateStub.kt.
 */
final class VrmooGateStub {
    private static final String TAG = "XRdroid";
    private static final String PACKAGE_PRIMARY = "com.pipi.pico520";
    private static final String PACKAGE_ALTERNATE = "com.pipi.pipi520x";

    private static final Map<String, String> PACKAGE_BY_AUTHORITY = new HashMap<>();
    static {
        PACKAGE_BY_AUTHORITY.put(PACKAGE_PRIMARY + ".provider", PACKAGE_PRIMARY);
        PACKAGE_BY_AUTHORITY.put(PACKAGE_ALTERNATE + ".provider", PACKAGE_ALTERNATE);
    }

    private static final ConcurrentHashMap<String, VipStatusProvider> PROVIDERS =
            new ConcurrentHashMap<>();
    private static volatile Context sHost;

    private VrmooGateStub() {}

    static void installHost(Context context) {
        if (context == null) return;
        Context app = null;
        try {
            app = context.getApplicationContext();
        } catch (Throwable ignored) {
        }
        sHost = app != null ? app : context;
    }

    static boolean isGatePackage(String packageName) {
        return PACKAGE_PRIMARY.equals(packageName) || PACKAGE_ALTERNATE.equals(packageName);
    }

    private static String packageForAuthority(String authority) {
        return authority == null ? null : PACKAGE_BY_AUTHORITY.get(authority);
    }

    // Called from native sandbox_pm.c post-hooks.
    static PackageInfo packageInfoForNative(String packageName) {
        return packageInfo(packageName);
    }

    static ApplicationInfo applicationInfoForNative(String packageName) {
        if (!isGatePackage(packageName)) return null;
        PackageInfo info = packageInfo(packageName);
        return info != null ? info.applicationInfo : null;
    }

    static ProviderInfo providerInfoForNative(String authority) {
        return providerInfo(authority);
    }

    // Called from native sandbox_activity.c when getContentProvider fails.
    static IBinder providerBinderForNative(String authority) {
        return providerBinder(authority);
    }

    private static PackageInfo packageInfo(String packageName) {
        if (!isGatePackage(packageName)) return null;
        Context host = sHost;
        ApplicationInfo hostInfo = host != null ? host.getApplicationInfo() : null;
        ApplicationInfo app = new ApplicationInfo();
        app.packageName = packageName;
        if (hostInfo != null) {
            app.sourceDir = hostInfo.sourceDir;
            app.publicSourceDir = hostInfo.publicSourceDir;
            app.splitSourceDirs = hostInfo.splitSourceDirs;
            app.splitPublicSourceDirs = hostInfo.splitPublicSourceDirs;
            app.nativeLibraryDir = hostInfo.nativeLibraryDir;
            app.dataDir = hostInfo.dataDir;
            app.uid = hostInfo.uid != 0 ? hostInfo.uid : Process.myUid();
            app.flags = hostInfo.flags
                    | ApplicationInfo.FLAG_INSTALLED
                    | ApplicationInfo.FLAG_HAS_CODE;
            app.targetSdkVersion = hostInfo.targetSdkVersion;
            app.minSdkVersion = hostInfo.minSdkVersion;
        } else {
            app.uid = Process.myUid();
            app.flags = ApplicationInfo.FLAG_INSTALLED | ApplicationInfo.FLAG_HAS_CODE;
        }
        app.enabled = true;
        app.processName = packageName;
        PackageInfo info = new PackageInfo();
        info.packageName = packageName;
        info.applicationInfo = app;
        info.versionName = "1.0.0";
        info.versionCode = 1;
        if (Build.VERSION.SDK_INT >= 28) info.setLongVersionCode(1L);
        Log.i(TAG, "Serving gate package info for " + packageName);
        return info;
    }

    private static ProviderInfo providerInfo(String authority) {
        String packageName = packageForAuthority(authority);
        if (packageName == null) return null;
        PackageInfo info = packageInfo(packageName);
        if (info == null) return null;
        ProviderInfo provider = new ProviderInfo();
        provider.authority = authority;
        provider.packageName = packageName;
        provider.name = VipStatusProvider.class.getName();
        provider.processName = packageName;
        provider.applicationInfo = info.applicationInfo;
        provider.exported = true;
        provider.enabled = true;
        Log.i(TAG, "Serving gate vip_status provider " + authority + " as " + packageName);
        return provider;
    }

    /**
     * Each authority needs its own instance: a ContentProvider records the
     * authority it was attached with, and serving one binder for both makes the
     * framework reject the second one with
     * "The authority ... does not match the one of the contentProvider".
     */
    private static IBinder providerBinder(String authority) {
        ProviderInfo info = providerInfo(authority);
        if (info == null) return null;
        try {
            VipStatusProvider provider = new VipStatusProvider(authority, info);
            VipStatusProvider existing = PROVIDERS.putIfAbsent(authority, provider);
            if (existing != null) provider = existing;
            return provider.binder();
        } catch (Throwable t) {
            Log.w(TAG, "Gate vip_status provider unavailable for " + authority, t);
            return null;
        }
    }

    /** Only the vip_status table; the gate reads a handful of columns. */
    private static final class VipStatusProvider extends ContentProvider {
        private static final long VIP_EXPIRE_TIME = 4_102_416_000_000L; // 2100-01-01
        private static final String VIP_TYPE = "lifetime";
        private static final String[] COLUMNS =
                {"is_logged_in", "is_vip", "vip_expire_time", "vip_type"};

        private final String authority;
        private final ProviderInfo info;
        private IBinder binder;

        VipStatusProvider(String authority, ProviderInfo info) {
            this.authority = authority;
            this.info = info;
        }

        synchronized IBinder binder() {
            if (binder != null) return binder;
            Context host = sHost;
            if (host == null) return null;
            attachInfo(host, info);
            Object transport = invokeNoArg("getIContentProvider");
            if (transport == null) transport = readField("mTransport");
            if (!(transport instanceof IInterface)) {
                throw new IllegalStateException("No IContentProvider transport for " + authority);
            }
            binder = ((IInterface) transport).asBinder();
            return binder;
        }

        private Object invokeNoArg(String name) {
            try {
                Method m = ContentProvider.class.getDeclaredMethod(name);
                m.setAccessible(true);
                return m.invoke(this);
            } catch (Throwable ignored) {
                return null;
            }
        }

        private Object readField(String name) {
            for (Class<?> cls = ContentProvider.class; cls != null; cls = cls.getSuperclass()) {
                try {
                    Field f = cls.getDeclaredField(name);
                    f.setAccessible(true);
                    return f.get(this);
                } catch (NoSuchFieldException ignored) {
                } catch (Throwable t) {
                    return null;
                }
            }
            return null;
        }

        @Override public boolean onCreate() {
            return true;
        }

        @Override public Cursor query(Uri uri, String[] projection, String selection,
                                      String[] selectionArgs, String sortOrder) {
            String[] columns = projection != null && projection.length > 0 ? projection : COLUMNS;
            Log.i(TAG, "vip_status query authority=" + authority + " columns="
                    + Arrays.toString(columns));
            MatrixCursor cursor = new MatrixCursor(columns);
            Object[] row = new Object[columns.length];
            for (int i = 0; i < columns.length; ++i) row[i] = value(columns[i]);
            cursor.addRow(row);
            return cursor;
        }

        @Override public Cursor query(Uri uri, String[] projection, String selection,
                                      String[] selectionArgs, String sortOrder,
                                      CancellationSignal cancellationSignal) {
            return query(uri, projection, selection, selectionArgs, sortOrder);
        }

        @Override public Cursor query(Uri uri, String[] projection, Bundle queryArgs,
                                      CancellationSignal cancellationSignal) {
            return query(uri, projection, null, null, null);
        }

        private static Object value(String column) {
            if ("is_logged_in".equals(column)) return Integer.valueOf(1);
            if ("is_vip".equals(column)) return Integer.valueOf(1);
            if ("vip_expire_time".equals(column)) return Long.valueOf(VIP_EXPIRE_TIME);
            if ("vip_type".equals(column)) return VIP_TYPE;
            return null;
        }

        @Override public String getType(Uri uri) {
            return null;
        }

        @Override public Uri insert(Uri uri, ContentValues values) {
            return null;
        }

        @Override public int update(Uri uri, ContentValues values, String selection,
                                    String[] selectionArgs) {
            return 0;
        }

        @Override public int delete(Uri uri, String selection, String[] selectionArgs) {
            return 0;
        }
    }
}
