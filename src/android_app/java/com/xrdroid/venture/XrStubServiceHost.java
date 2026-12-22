// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import com.sanbuff.virtual.VApp;
import android.app.Application;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.os.Binder;
import android.util.Log;
import dalvik.system.DelegateLastClassLoader;
import java.io.File;
import java.lang.reflect.Field;

/** Hosts the target Service instances inside the original StubServiceSvcN
 * process (:svcstubN).
 *
 * The target package is not installed in the system, so an ActivityThread
 * LoadedApk built for it would expose the target package name to binder calls
 * (registerReceiver/startForeground) while the kernel process belongs to the
 * host UID/package.  Like the Activity host, the target Service is therefore
 * attached to an XrStubContext over the host Service context, while the target
 * LoadedApk-equivalent class loader/resources come from the private APK.  The
 * native dispatcher owns service lifetime and invokes these adapters. */
public final class XrStubServiceHost {
    private static final String TAG = "XrGame";
    private static ClassLoader loader;
    private static Resources resources;
    private static ApplicationInfo appInfo;
    private static Application application;
    private static XrStubContext appContext;
    private static String packageName;
    private static Object factory;

    private XrStubServiceHost() {}

    private static String extra(Intent intent, String key) {
        if (intent == null) return null;
        try { return intent.getStringExtra(key); }
        catch (RuntimeException error) { return null; }
    }

    private static Field findField(Class<?> type, String name) {
        for (Class<?> c = type; c != null; c = c.getSuperclass()) {
            try {
                Field field = c.getDeclaredField(name);
                field.setAccessible(true);
                return field;
            } catch (NoSuchFieldException ignored) {}
            catch (Throwable error) { break; }
        }
        return null;
    }

    private static void setField(Object owner, String name, Object value) {
        Field field = findField(owner.getClass(), name);
        if (field == null) return;
        try { field.set(owner, value); }
        catch (Throwable error) { Log.w(TAG, "Cannot set " + name + ": " + error); }
    }

    private static synchronized boolean prepare(Context host, Intent envelope) {
        if (loader != null) return true;
        String pkg = extra(envelope, "TARGET_PACKAGE");
        String apk = extra(envelope, "TARGET_APK");
        String lib = extra(envelope, "TARGET_NATIVE_DIR");
        String appClass = extra(envelope, "TARGET_APP_CLASS");
        if (pkg == null || pkg.isEmpty() || apk == null || apk.isEmpty()) return false;
        if (appClass == null || appClass.isEmpty()) appClass = "android.app.Application";
        try {
            PackageInfo archive = host.getPackageManager().getPackageArchiveInfo(apk,
                    PackageManager.GET_SERVICES | PackageManager.GET_META_DATA
                            | PackageManager.GET_PROVIDERS | PackageManager.GET_RECEIVERS);
            if (archive == null)
                throw new IllegalStateException("Cannot read target package archive");
            packageName = pkg;
            try {
                XrRuntime.exemptHiddenApi();
            } catch (RuntimeException | LinkageError error) {
                Log.w(TAG, "hidden api exemption unavailable: " + error);
            }
            loader = new DelegateLastClassLoader(apk, lib == null ? "" : lib,
                    host.getClassLoader());
            resources = XrStubRoutes.loadResources(host, apk, archive);
            if (resources == null) resources = host.getResources();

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

            appContext = new XrStubContext(host);
            appContext.mPkg = pkg;
            appContext.mLoader = loader;
            appContext.mRes = resources;
            appContext.mAppInfo = appInfo;

            String factoryName = source.appComponentFactory;
            if (factoryName != null && !factoryName.isEmpty()) {
                try {
                    Object value = loader.loadClass(factoryName).getDeclaredConstructor().newInstance();
                    if (value instanceof android.app.AppComponentFactory) factory = value;
                } catch (Throwable error) {
                    Log.w(TAG, "Target AppComponentFactory unavailable: " + factoryName, error);
                }
            }
            application = newApplication(appClass);
            appContext.mApp = application;
            try {
                java.lang.reflect.Method attach = android.content.ContextWrapper.class
                        .getDeclaredMethod("attachBaseContext", Context.class);
                attach.setAccessible(true);
                attach.invoke(application, appContext);
            } catch (Throwable error) {
                Log.w(TAG, "Application.attachBaseContext failed", error);
            }
            appContext.installProviders(archive.providers);
            application.onCreate();
            Log.i(TAG, "Target application ready in service process: " + appClass);
            return true;
        } catch (Throwable error) {
            Log.e(TAG, "Target service runtime prepare failed", error);
            loader = null;
            resources = null;
            appInfo = null;
            application = null;
            appContext = null;
            packageName = null;
            factory = null;
            return false;
        }
    }

    private static Application newApplication(String appClass) throws Exception {
        if (factory instanceof android.app.AppComponentFactory) {
            try {
                Application app = ((android.app.AppComponentFactory) factory)
                        .instantiateApplication(loader, appClass);
                if (app != null) return app;
            } catch (Throwable error) {
                Log.w(TAG, "Target factory instantiateApplication failed", error);
            }
        }
        Class<?> type = loader.loadClass(appClass);
        return (Application) type.getDeclaredConstructor().newInstance();
    }

    private static Service instantiateService(String cls, Intent intent) throws Exception {
        if (factory instanceof android.app.AppComponentFactory) {
            try {
                Service service = ((android.app.AppComponentFactory) factory)
                        .instantiateService(loader, cls, intent);
                if (service != null) return service;
            } catch (Throwable error) {
                Log.w(TAG, "Target factory instantiateService failed", error);
            }
        }
        Class<?> type = loader.loadClass(cls);
        return (Service) type.getDeclaredConstructor().newInstance();
    }

    private static void attachService(Service service, String cls) {
        setField(service, "mBase", appContext);
        setField(service, "mApplication", application);
        setField(service, "mClassName", cls);
        setField(service, "mToken", new Binder());
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object thread = at.getMethod("currentActivityThread").invoke(null);
            setField(service, "mThread", thread);
        } catch (Throwable ignored) {}
    }

    private static Intent originalIntent(Intent envelope) {
        Intent original = envelope.getParcelableExtra("VDSK_ORIG_INTENT");
        if (original == null) throw new IllegalArgumentException("Missing service intent");
        original.setExtrasClassLoader(loader);
        return original;
    }

    public static Service create(Context host, Intent envelope) throws Exception {
        if (!prepare(host, envelope)) throw new IllegalStateException("Service setup failed");
        String cls = extra(envelope, "TARGET_SERVICE_CLASS");
        Service service = instantiateService(cls, originalIntent(envelope));
        attachService(service, cls);
        service.onCreate();
        return service;
    }

    public static Object invoke(Service service, Intent envelope, int event, int startId) {
        switch (event) {
            case VApp.NC_STUB_SVC_ARGS:
                int flags = envelope.getIntExtra("XRDROID_START_FLAGS", 0);
                return service.onStartCommand(originalIntent(envelope), flags, startId);
            case VApp.NC_SERVICE_BIND:
                return service.onBind(originalIntent(envelope));
            case VApp.NC_SERVICE_UNBIND:
                return service.onUnbind(originalIntent(envelope));
            case VApp.NC_SERVICE_DESTROY:
                service.onDestroy();
                return null;
            default:
                throw new IllegalArgumentException("Unknown service callback " + event);
        }
    }
}
