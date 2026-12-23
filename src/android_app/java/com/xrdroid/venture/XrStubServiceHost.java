// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Application;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Process;
import android.util.Log;
import java.io.File;

/** One framework package and Application per worker. The native dispatcher
 * owns the guest services. Android IPC uses the registered host Context. */
public final class XrStubServiceHost {
    private static final String TAG = "XrGame";
    private enum Phase { NEW, INITIALIZING, READY, FAILED }
    private static Phase phase = Phase.NEW;
    private static XrStubServiceHost worker;

    private final ApplicationInfo appInfo;
    private final Object loadedApk;
    private final XrStubContext appContext;
    private final Application application;
    private final ClassLoader loader;

    // Keep the same LoadedApk as the Framework uses for provider factories,
    // including any class loader installed by the application on attach.
    private static Object loadPackage(ApplicationInfo info) throws ReflectiveOperationException {
        Class<?> at = Class.forName("android.app.ActivityThread");
        Class<?> compat = Class.forName("android.content.res.CompatibilityInfo");
        Object thread = at.getMethod("currentActivityThread").invoke(null);
        return at.getMethod("getPackageInfoNoCheck", ApplicationInfo.class, compat)
                .invoke(thread, info, compat.getField("DEFAULT_COMPATIBILITY_INFO").get(null));
    }

    private static String extra(Intent intent, String key) {
        if (intent == null) return null;
        try { return intent.getStringExtra(key); }
        catch (RuntimeException error) { return null; }
    }

    private static synchronized XrStubServiceHost prepare(Context host, Intent envelope) {
        String pkg = extra(envelope, "TARGET_PACKAGE");
        String apk = extra(envelope, "TARGET_APK");
        String lib = extra(envelope, "TARGET_NATIVE_DIR");
        String appClass = extra(envelope, "TARGET_APP_CLASS");
        if (pkg == null || pkg.isEmpty() || apk == null || apk.isEmpty()) return null;
        if (phase != Phase.NEW) {
            if (phase != Phase.READY || !pkg.equals(worker.appInfo.packageName)
                    || !apk.equals(worker.appInfo.sourceDir)) return null;
            return worker;
        }
        phase = Phase.INITIALIZING;
        if (appClass == null || appClass.isEmpty()) appClass = "android.app.Application";
        try {
            worker = new XrStubServiceHost(host, envelope, pkg, apk, lib, appClass);
            phase = Phase.READY;
            Log.i(TAG, "Service application ready process=" + worker.appInfo.processName
                    + " loader=" + worker.loader.getClass().getName());
            return worker;
        } catch (Throwable error) {
            phase = Phase.FAILED;
            Log.e(TAG, "Service initialization failed, retiring worker " + pkg, error);
            // Provider registration and native loads cannot be undone. Finish
            // this framework callback before releasing the worker's process lease.
            new android.os.Handler(android.os.Looper.getMainLooper()).post(
                    () -> Process.killProcess(Process.myPid()));
            return null;
        }
    }

    private XrStubServiceHost(Context host, Intent envelope, String pkg, String apk,
            String lib, String appClass) throws Exception {
        PackageInfo archive = host.getPackageManager().getPackageArchiveInfo(apk,
                PackageManager.GET_SERVICES | PackageManager.GET_META_DATA
                        | PackageManager.GET_PROVIDERS | PackageManager.GET_RECEIVERS);
        if (archive == null || !pkg.equals(archive.packageName))
            throw new IllegalStateException("Cannot read target package archive");
        try {
            XrRuntime.exemptHiddenApi();
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "hidden api exemption unavailable: " + error);
        }
        ApplicationInfo source = archive.applicationInfo;
        appInfo = new ApplicationInfo(source);
        appInfo.packageName = pkg;
        appInfo.processName = XrStubRoutes.processName();
        appInfo.sourceDir = appInfo.publicSourceDir = apk;
        appInfo.nativeLibraryDir = lib == null ? "" : lib;
        appInfo.className = appClass;
        File folder = new File(new File(host.getFilesDir(), "xrdroid"), pkg);
        XrGuestLayout layout = XrGuestLayout.resolve(host, pkg, folder);
        appInfo.dataDir = layout.dataRoot.getPath();
        appInfo.deviceProtectedDataDir = layout.deviceRoot.getPath();

        appInfo.uid = Process.myUid();
        loadedApk = loadPackage(appInfo);
        Class<?> type = loadedApk.getClass();
        ClassLoader initialLoader = (ClassLoader) type.getMethod("getClassLoader").invoke(loadedApk);
        appContext = new XrStubContext(host.getApplicationContext());
        appContext.mPkg = pkg;
        appContext.mLoader = initialLoader;
        appContext.mRes = (android.content.res.Resources) type.getMethod("getResources").invoke(loadedApk);
        appContext.mAppInfo = appInfo;

        application = prepareApplication(loadedApk, appContext, initialLoader,
                appClass, archive.providers, envelope);
        if (application == null) throw new IllegalStateException("Service Application initialization failed");
        loader = appContext.mLoader;
    }

    private static native Application prepareApplication(Object loadedApk, XrStubContext context,
            ClassLoader loader, String name, android.content.pm.ProviderInfo[] providers, Intent envelope);

    // ActivityThread creates the Service. Supply the exact application that
    // already owns this worker's LoadedApk and provider registrations.
    private static boolean prepareFramework(Context host, Intent envelope, Intent original,
            android.content.pm.ServiceInfo info) {
        XrStubServiceHost worker = prepare(host, envelope);
        if (worker == null || !worker.appInfo.packageName.equals(info.packageName)
                || !worker.appInfo.sourceDir.equals(info.applicationInfo.sourceDir)
                || !worker.appInfo.processName.equals(info.processName)) return false;
        info.applicationInfo = worker.appInfo;
        original.setExtrasClassLoader(worker.loader);
        return true;
    }

    private static boolean verifyFramework(Context host, android.app.Service target,
            android.os.IBinder token) throws ReflectiveOperationException {
        if (!(host instanceof com.sanbuff.stub.StubService) || worker == null
                || target.getApplication() != worker.application
                || target.getClassLoader() != worker.loader) return false;
        java.lang.reflect.Field field = android.app.Service.class.getDeclaredField("mToken");
        field.setAccessible(true);
        return token != null && field.get(target) == token;
    }
}
