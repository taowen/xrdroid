// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.view.WindowManager;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Proxy;
import android.os.Handler;
import java.util.concurrent.Executor;
import android.content.pm.ApplicationInfo;
import android.content.pm.ProviderInfo;
import android.util.Log;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.database.DatabaseErrorHandler;
import android.database.sqlite.SQLiteDatabase;
import android.os.Environment;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileNotFoundException;

/** Guest Context handed to the Android component created by the native
 * Sanbuff target host inside a StubActivity process.
 *
 * The native engine creates the target Activity/Application and attaches this
 * context; this class mirrors the original com.sanbuff.stub.TargetContext
 * overrides (package name, ApplicationInfo, class loader, resources, assets)
 * and adds the private storage roots resolved by XrGuestLayout.  The native
 * seccomp path table maps the same roots, so Java and native file access agree. */
public final class XrStubContext extends ContextWrapper {
    public android.app.Application mApp;
    public ApplicationInfo mAppInfo;
    public ClassLoader mLoader;
    public String mPkg;
    public Resources mRes;
    private XrGuestLayout layout;
    private WindowManager windows;
    private PackageManager guestPackages;

    @Override public synchronized PackageManager getPackageManager() {
        if (mAppInfo == null || mPkg == null) return super.getPackageManager();
        if (guestPackages == null)
            guestPackages = XrArchivePackages.create(getBaseContext(), mAppInfo);
        return guestPackages;
    }

    public XrStubContext(Context base) {
        super(base);
    }

    // Activity, receiver and service hosts call this between attach and onCreate.
    public void installProviders(ProviderInfo[] providers) throws ReflectiveOperationException {
        if (providers == null || providers.length == 0) return;
        String process = XrStubRoutes.processName();
        if (process == null || process.isEmpty()) process = mPkg;
        String host = XrStubRoutes.hostPackage();
        List<ProviderInfo> local = new ArrayList<>();
        HashSet<String> declared = new HashSet<>();
        for (ProviderInfo info : providers) {
            if (info == null || info.authority == null) continue;
            for (String name : info.authority.split(";")) declared.add(name);
            String owner = info.processName == null ? mPkg : info.processName;
            if (!info.enabled || (!info.multiprocess && !process.equals(owner))) continue;
            local.add(new ProviderInfo(info));
        }
        if (local.isEmpty()) return;
        local.sort((a, b) -> Integer.compare(b.initOrder, a.initOrder));
        Class<?> type = Class.forName("android.app.ActivityThread");
        Object thread = type.getMethod("currentActivityThread").invoke(null);
        java.lang.reflect.Method install = type.getDeclaredMethod(
                "installContentProviders", Context.class, List.class);
        install.setAccessible(true);
        for (ProviderInfo info : local) {
            info.applicationInfo = mAppInfo;
            info.packageName = mPkg;
            // Some libraries derive authorities from the host operation package.
            for (String name : info.authority.split(";")) {
                if (host.isEmpty() || !name.startsWith(mPkg + ".")) continue;
                String alias = host + name.substring(mPkg.length());
                if (declared.add(alias)) info.authority += ";" + alias;
            }
            try {
                install.invoke(thread, this, java.util.Collections.singletonList(info));
            } catch (java.lang.reflect.InvocationTargetException error) {
                throw new IllegalStateException("Provider initialization failed " + info.name
                        + " in " + process, error.getCause());
            }
        }
        Log.i("XrGame", "Provider initialization process=" + process + " count=" + local.size());
    }

    private XrGuestLayout layout() {
        if (layout == null) {
            String pkg = mPkg;
            if (pkg == null && mAppInfo != null) pkg = mAppInfo.packageName;
            if (pkg == null) pkg = getBaseContext().getPackageName();
            File files = getBaseContext().getFilesDir();
            layout = XrGuestLayout.resolve(getBaseContext(), pkg,
                    new File(new File(files, "xrdroid"), pkg));
        }
        return layout;
    }

    private static File ensure(File dir) {
        if (dir == null) return null;
        if (!dir.isDirectory() && !dir.mkdirs() && !dir.isDirectory())
            throw new IllegalStateException("Cannot create " + dir);
        return dir;
    }

    @Override public Context createPackageContext(String pkg, int flags)
            throws PackageManager.NameNotFoundException {
        if (mPkg != null && mPkg.equals(pkg)) return this;
        return super.createPackageContext(pkg, flags);
    }

    @Override public Context createDeviceProtectedStorageContext() {
        XrStubContext wrapped = new XrStubContext(super.createDeviceProtectedStorageContext());
        copyFields(wrapped);
        return wrapped;
    }

    @Override public Context createConfigurationContext(android.content.res.Configuration override) {
        XrStubContext wrapped = new XrStubContext(super.createConfigurationContext(override));
        copyFields(wrapped);
        return wrapped;
    }

    private void copyFields(XrStubContext target) {
        target.mApp = mApp;
        target.mAppInfo = mAppInfo;
        target.mLoader = mLoader;
        target.mPkg = mPkg;
        target.mRes = mRes;
    }

    private static boolean isToastPresenter() {
        for (StackTraceElement frame : Thread.currentThread().getStackTrace())
            if ("android.widget.ToastPresenter".equals(frame.getClassName())) return true;
        return false;
    }

    @Override public Object getSystemService(String name) {
        // Activity.attach and Dialog require the concrete WindowManagerImpl.
        // Only ToastPresenter needs a layout adapter for its host-owned token.
        if (!WINDOW_SERVICE.equals(name) || !isToastPresenter())
            return super.getSystemService(name);
        if (windows == null) {
            WindowManager base = (WindowManager) super.getSystemService(name);
            if (base == null) return null;
            // ToastPresenter uses the guest package for its layout. The window
            // session belongs to the host UID, even when the view is a guest view.
            windows = (WindowManager) Proxy.newProxyInstance(WindowManager.class.getClassLoader(),
                    new Class<?>[]{WindowManager.class}, (proxy, method, args) -> {
                        if (args != null && args.length == 2
                                && args[1] instanceof WindowManager.LayoutParams) {
                            WindowManager.LayoutParams params = (WindowManager.LayoutParams) args[1];
                            if (params.type == WindowManager.LayoutParams.TYPE_TOAST
                                    && mPkg != null && mPkg.equals(params.packageName))
                                params.packageName = XrStubRoutes.hostPackage();
                        }
                        try { return method.invoke(base, args); }
                        catch (InvocationTargetException e) { throw e.getCause(); }
                    });
        }
        return windows;
    }

    @Override public Context getApplicationContext() {
        return mApp != null ? mApp : super.getApplicationContext();
    }
    @Override public ApplicationInfo getApplicationInfo() {
        return mAppInfo != null ? mAppInfo : super.getApplicationInfo();
    }
    @Override public String getPackageName() {
        return mPkg != null ? mPkg : super.getPackageName();
    }
    @Override public ClassLoader getClassLoader() {
        return mLoader != null ? mLoader : super.getClassLoader();
    }
    @Override public Resources getResources() {
        return mRes != null ? mRes : super.getResources();
    }
    @Override public android.content.res.AssetManager getAssets() {
        return mRes != null ? mRes.getAssets() : super.getAssets();
    }
    @Override public String getPackageCodePath() {
        ApplicationInfo info = getApplicationInfo();
        return info.sourceDir != null ? info.sourceDir : super.getPackageCodePath();
    }
    @Override public String getPackageResourcePath() {
        ApplicationInfo info = getApplicationInfo();
        return info.sourceDir != null ? info.sourceDir : super.getPackageResourcePath();
    }

    private File root(boolean device) {
        XrGuestLayout l = layout();
        return device ? l.deviceRoot : l.dataRoot;
    }
    @Override public File getDataDir() {
        return ensure(root(isDeviceProtectedStorage()));
    }
    @Override public File getFilesDir() { return ensure(new File(getDataDir(), "files")); }
    @Override public File getCacheDir() { return ensure(new File(getDataDir(), "cache")); }
    @Override public File getCodeCacheDir() { return ensure(new File(getDataDir(), "code_cache")); }
    @Override public File getNoBackupFilesDir() { return ensure(new File(getDataDir(), "no_backup")); }
    @Override public File getDir(String name, int mode) {
        return ensure(new File(getDataDir(), "app_" + name));
    }
    @Override public File getFileStreamPath(String name) { return new File(getFilesDir(), name); }
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return new FileInputStream(getFileStreamPath(name));
    }
    @Override public FileOutputStream openFileOutput(String name, int mode)
            throws FileNotFoundException {
        return new FileOutputStream(getFileStreamPath(name),
                (mode & MODE_APPEND) != 0);
    }
    @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }
    @Override public File getDatabasePath(String name) {
        if (new File(name).isAbsolute()) return new File(name);
        return new File(ensure(new File(getDataDir(), "databases")), name);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory) {
        return openOrCreateDatabase(name, mode, factory, null);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory, DatabaseErrorHandler handler) {
        int flags = SQLiteDatabase.CREATE_IF_NECESSARY;
        if ((mode & MODE_ENABLE_WRITE_AHEAD_LOGGING) != 0)
            flags |= SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING;
        if ((mode & MODE_NO_LOCALIZED_COLLATORS) != 0)
            flags |= SQLiteDatabase.NO_LOCALIZED_COLLATORS;
        return SQLiteDatabase.openDatabase(getDatabasePath(name).getPath(), factory, flags, handler);
    }
    @Override public File getExternalFilesDir(String type) {
        File dir = layout().externalFilesRoot;
        if (dir == null) return null;
        if (type != null) dir = new File(dir, type);
        return ensure(dir);
    }
    @Override public File[] getExternalFilesDirs(String type) {
        return new File[]{getExternalFilesDir(type)};
    }
    @Override public File getExternalCacheDir() {
        return ensure(layout().externalCacheRoot);
    }
    @Override public File[] getExternalCacheDirs() { return new File[]{getExternalCacheDir()}; }
    @Override public File getObbDir() {
        XrGuestLayout l = layout();
        return ensure(l.obbRoot);
    }
    @Override public File[] getObbDirs() { return new File[]{getObbDir()}; }
    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        String pkg = getPackageName();
        return super.getSharedPreferences(pkg + "." + name, mode);
    }
    @Override public boolean deleteSharedPreferences(String name) {
        String pkg = getPackageName();
        return super.deleteSharedPreferences(pkg + "." + name);
    }

    // Original Sanbuff routes target service/broadcast operations to the
    // manifest-declared stub components (StubServiceSvcN / StubReceiverRcvN)
    // because the target package itself is not installed in the system.
    @Override public ComponentName startService(Intent intent) {
        ComponentName routed = XrStubRoutes.startService(getBaseContext(), intent, false);
        if (routed != null) return routed;
        if (XrStubRoutes.isGuestTarget(intent)) return null;
        return super.startService(intent);
    }
    @Override public ComponentName startForegroundService(Intent intent) {
        ComponentName routed = XrStubRoutes.startService(getBaseContext(), intent, true);
        if (routed != null) return routed;
        if (XrStubRoutes.isGuestTarget(intent)) return null;
        return super.startForegroundService(intent);
    }
    @Override public boolean stopService(Intent intent) {
        if (XrStubRoutes.stopService(getBaseContext(), intent)) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.stopService(intent);
    }
    @Override public boolean bindService(Intent intent, ServiceConnection connection, int flags) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags, null);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.bindService(intent, connection, flags);
    }
    @Override public boolean bindService(Intent intent, int flags, Executor executor,
            ServiceConnection connection) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags,
                executor);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.bindService(intent, flags, executor, connection);
    }
    @Override public boolean bindService(Intent intent, ServiceConnection connection,
            BindServiceFlags flags) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.bindService(intent, connection, flags);
    }
    @Override public boolean bindService(Intent intent, BindServiceFlags flags, Executor executor,
            ServiceConnection connection) {
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags, executor);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.bindService(intent, flags, executor, connection);
    }
    private boolean routeBroadcast(Intent intent) {
        return intent != null && XrStubRoutes.broadcast(getBaseContext(), intent) > 0;
    }

    // Target broadcasts are routed to StubReceiverRcvN/SvcN in this process.
    // Stub-side delivery does not carry ordered-broadcast result receivers.
    @Override public void sendBroadcast(Intent intent) {
        if (routeBroadcast(intent)) return;
        super.sendBroadcast(intent);
    }
    @Override public void sendBroadcast(Intent intent, String permission) {
        if (routeBroadcast(intent)) return;
        super.sendBroadcast(intent, permission);
    }
    @Override public void sendBroadcast(Intent intent, String permission, Bundle options) {
        if (routeBroadcast(intent)) return;
        super.sendBroadcast(intent, permission, options);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        if (routeBroadcast(intent)) return;
        super.sendOrderedBroadcast(intent, permission);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options) {
        if (routeBroadcast(intent)) return;
        super.sendOrderedBroadcast(intent, permission, options);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        if (routeBroadcast(intent)) return;
        super.sendOrderedBroadcast(intent, permission, options, result, handler, code, data, extras);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, String appOp,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        if (routeBroadcast(intent)) return;
        super.sendOrderedBroadcast(intent, permission, appOp, result, handler, code, data, extras);
    }
    @Override public void sendOrderedBroadcast(Intent intent, int code, String permission,
            String appOp, BroadcastReceiver result, Handler handler, String data, Bundle extras,
            Bundle options) {
        if (routeBroadcast(intent)) return;
        super.sendOrderedBroadcast(intent, code, permission, appOp, result, handler, data, extras, options);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        if (routeBroadcast(intent)) return;
        super.sendOrderedBroadcast(intent, permission, result, handler, code, data, extras);
    }
}
