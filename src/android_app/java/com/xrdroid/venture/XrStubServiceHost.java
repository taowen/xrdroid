// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import com.sanbuff.virtual.VApp;
import android.app.AppComponentFactory;
import android.app.Application;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Binder;
import android.os.Process;
import android.util.Log;
import java.io.File;
import java.lang.reflect.Field;

/** One framework package and Application per worker. The native dispatcher
 * owns the guest services. Android IPC uses the registered host Context. */
public final class XrStubServiceHost {
    private static final String TAG = "XrGame";
    private enum Phase { NEW, INITIALIZING, READY, FAILED }
    private static Phase phase = Phase.NEW;
    private static XrStubServiceHost worker;

    private final ApplicationInfo appInfo;
    private final Object loadedApk;
    private final AppComponentFactory factory;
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
        factory = (AppComponentFactory) type.getMethod("getAppFactory").invoke(loadedApk);
        appContext = new XrStubContext(host.getApplicationContext());
        appContext.mPkg = pkg;
        appContext.mLoader = initialLoader;
        appContext.mRes = (android.content.res.Resources) type.getMethod("getResources").invoke(loadedApk);
        appContext.mAppInfo = appInfo;

        application = factory.instantiateApplication(initialLoader, appClass);
        appContext.mApp = application;
        java.lang.reflect.Method attach = android.content.ContextWrapper.class
                .getDeclaredMethod("attachBaseContext", Context.class);
        attach.setAccessible(true);
        attach.invoke(application, appContext);
        Field owner = type.getDeclaredField("mApplication");
        owner.setAccessible(true);
        owner.set(loadedApk, application);
        loader = (ClassLoader) type.getMethod("getClassLoader").invoke(loadedApk);
        appContext.mLoader = loader;
        XrProcessProviders.install(appContext, archive.providers, envelope);
        application.onCreate();
    }

    private void attachService(Service service, String cls) {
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

    private static Intent originalIntent(Intent envelope, ClassLoader loader) {
        Intent original = envelope.getParcelableExtra("VDSK_ORIG_INTENT");
        if (original == null) throw new IllegalArgumentException("Missing service intent");
        original.setExtrasClassLoader(loader);
        return original;
    }

    public static Service create(Context host, Intent envelope) throws Exception {
        XrStubServiceHost owner = prepare(host, envelope);
        if (owner == null) throw new IllegalStateException("Service setup failed");
        return owner.createService(envelope);
    }

    private Service createService(Intent envelope) throws Exception {
        String cls = extra(envelope, "TARGET_SERVICE_CLASS");
        Service service = factory.instantiateService(loader, cls, originalIntent(envelope, loader));
        attachService(service, cls);
        service.onCreate();
        return service;
    }

    public static Object invoke(Service service, Intent envelope, int event, int startId,
            XrServiceBindings bindings) {
        switch (event) {
            case VApp.NC_STUB_SVC_ARGS:
                int flags = envelope.getIntExtra("XRDROID_START_FLAGS", 0);
                return service.onStartCommand(originalIntent(envelope, service.getClassLoader()), flags, startId);
            case VApp.NC_SERVICE_BIND:
                return bindings.bind(service, originalIntent(envelope, service.getClassLoader()));
            case VApp.NC_SERVICE_UNBIND:
                bindings.unbind(service, originalIntent(envelope, service.getClassLoader()));
                return null;
            case VApp.NC_SERVICE_DESTROY:
                service.onDestroy();
                return null;
            default:
                throw new IllegalArgumentException("Unknown service callback " + event);
        }
    }
}
