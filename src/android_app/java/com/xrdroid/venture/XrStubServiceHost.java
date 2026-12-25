// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Application;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.os.Process;
import android.util.Log;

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
    private final boolean earlyManagers;

    private static String extra(Intent intent, String key) {
        if (intent == null) return null;
        try { return intent.getStringExtra(key); }
        catch (RuntimeException error) { return null; }
    }

    private static synchronized XrStubServiceHost prepare(Context host, Intent envelope,
            PackageInfo archive, ApplicationInfo info) {
        String pkg = extra(envelope, "TARGET_PACKAGE");
        String apk = extra(envelope, "TARGET_APK");
        String virtualApk = pkg == null ? null : "/data/app/" + pkg + "-1/base.apk";
        boolean sourceMatches = apk != null && info != null
                && (apk.equals(info.sourceDir) || virtualApk.equals(info.sourceDir));
        if (pkg == null || pkg.isEmpty() || apk == null || apk.isEmpty()
                || archive == null || !pkg.equals(archive.packageName) || info == null
                || !pkg.equals(info.packageName) || !sourceMatches) return null;
        if (phase != Phase.NEW) {
            if (phase != Phase.READY || !pkg.equals(worker.appInfo.packageName)
                    || !info.sourceDir.equals(worker.appInfo.sourceDir)) return null;
            return worker;
        }
        phase = Phase.INITIALIZING;
        try {
            worker = new XrStubServiceHost(host, envelope, archive, info);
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

    private XrStubServiceHost(Context host, Intent envelope, PackageInfo archive,
            ApplicationInfo info) throws Exception {
        try {
            XrRuntime.exemptHiddenApi();
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "hidden api exemption unavailable: " + error);
        }
        appInfo = info;
        appInfo.processName = XrStubRoutes.processName();
        XrLoadedPackage entry = new XrLoadedPackage(appInfo);
        loadedApk = entry.loaded;
        try {
            Class<?> type = loadedApk.getClass();
            ClassLoader initialLoader = (ClassLoader) type.getMethod("getClassLoader").invoke(loadedApk);
            appContext = new XrStubContext(host.getApplicationContext());
            appContext.mPkg = appInfo.packageName;
            appContext.mLoader = initialLoader;
            appContext.mRes = (android.content.res.Resources) type.getMethod("getResources").invoke(loadedApk);
            appContext.mAppInfo = appInfo;

            application = prepareApplication(loadedApk, appContext, initialLoader,
                    appInfo.className, archive, envelope, entry);
            if (application == null) throw new IllegalStateException("Service Application initialization failed");
            loader = appContext.mLoader;
            earlyManagers = XrServiceManagers.install(host, application, loadedApk);
        } catch (Throwable failure) {
            entry.rollback();
            throw failure;
        }
    }

    private static native Application prepareApplication(Object loadedApk, XrStubContext context,
            ClassLoader loader, String name, PackageInfo archive, Intent envelope, XrLoadedPackage entry);

    // ActivityThread creates the Service. Supply the exact application that
    // already owns this worker's LoadedApk and provider registrations.
    private static boolean prepareFramework(Context host, Intent envelope, Intent original,
            android.content.pm.ServiceInfo info, PackageInfo archive) {
        XrStubServiceHost worker = prepare(host, envelope, archive, info.applicationInfo);
        if (worker == null || !worker.appInfo.packageName.equals(info.packageName)
                || worker.appInfo != info.applicationInfo
                || !worker.appInfo.processName.equals(info.processName)) return false;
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
        if (token == null || field.get(target) != token) return false;
        if (!worker.earlyManagers)
            XrStubContext.prepareServiceManagers(target.getBaseContext(),
                    worker.application.getBaseContext(), host);
        return true;
    }
}
