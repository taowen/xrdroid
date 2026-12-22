// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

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
import java.util.LinkedHashMap;
import java.util.Map;

/** Hosts the target Service instances inside the original StubServiceSvcN
 * process (:svcstubN).
 *
 * The target package is not installed in the system, so an ActivityThread
 * LoadedApk built for it would expose the target package name to binder calls
 * (registerReceiver/startForeground) while the kernel process belongs to the
 * host UID/package.  Like the Activity host, the target Service is therefore
 * attached to an XrStubContext over the host Service context, while the target
 * LoadedApk-equivalent class loader/resources come from the private APK.  The
 * native service table still owns start/stop/pending state through
 * nativeExc(22)/(25). */
public final class XrStubServiceHost {
    private static final String TAG = "XrGame";
    private static ClassLoader loader;
    private static Resources resources;
    private static ApplicationInfo appInfo;
    private static Application application;
    private static XrStubContext appContext;
    private static String packageName;
    private static final Map<String, Service> services = new LinkedHashMap<>();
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

    /** Creates (once) and starts the target Service; returns its instance or null. */
    public static synchronized Service start(Context host, Intent envelope, int startId) {
        if (!prepare(host, envelope)) return null;
        String cls = extra(envelope, "TARGET_SERVICE_CLASS");
        if (cls == null || cls.isEmpty()) {
            Log.w(TAG, "Service start without TARGET_SERVICE_CLASS");
            return null;
        }
        if (cls.startsWith(".")) cls = packageName + cls;
        Object raw = null;
        try { raw = envelope.getParcelableExtra("VDSK_ORIG_INTENT"); }
        catch (RuntimeException error) { Log.w(TAG, "Cannot read original service intent: " + error); }
        Intent original = raw instanceof Intent ? new Intent((Intent) raw) : new Intent();
        try { original.setExtrasClassLoader(loader); }
        catch (RuntimeException ignored) {}
        try {
            Service service = services.get(cls);
            if (service == null) {
                service = instantiateService(cls, original);
                attachService(service, cls);
                services.put(cls, service);
                service.onCreate();
                Log.i(TAG, "Target service created " + cls);
            }
            int result = service.onStartCommand(original, 0, startId);
            Log.i(TAG, "Target service onStartCommand " + cls + " startId=" + startId
                    + " result=" + result);
            return service;
        } catch (Throwable error) {
            Log.e(TAG, "Target service start failed " + cls, error);
            return null;
        }
    }

    /** Destroys one hosted target Service instance (StubService.onDestroy). */
    public static synchronized void stop(Service service) {
        if (service == null) return;
        String found = null;
        for (Map.Entry<String, Service> entry : services.entrySet()) {
            if (entry.getValue() == service) { found = entry.getKey(); break; }
        }
        if (found == null) return;
        services.remove(found);
        try { service.onDestroy(); }
        catch (Throwable error) { Log.w(TAG, "Target service onDestroy failed " + found, error); }
        Log.i(TAG, "Target service destroyed " + found);
    }
}
