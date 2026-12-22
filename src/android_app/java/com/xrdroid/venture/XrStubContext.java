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
import android.os.Handler;
import java.util.concurrent.Executor;
import android.content.pm.ApplicationInfo;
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

    public XrStubContext(Context base) {
        super(base);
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
        boolean routed = XrStubRoutes.bindService(getBaseContext(), intent, connection, flags);
        if (routed) return true;
        if (XrStubRoutes.isGuestTarget(intent)) return false;
        return super.bindService(intent, flags, executor, connection);
    }
    @Override public void unbindService(ServiceConnection connection) {
        super.unbindService(connection);
    }

    private boolean sendStubBroadcast(Context base, Intent intent, String permission,
            boolean ordered, Bundle options, BroadcastReceiver result, Handler handler,
            int code, String data, Bundle extras) {
        if (intent == null) return false;
        int routed = XrStubRoutes.broadcast(base, intent);
        if (routed > 0) return true;
        return false;
    }
    @Override public void sendBroadcast(Intent intent) {
        if (sendStubBroadcast(getBaseContext(), intent, null, false, null, null, null, 0, null, null))
            return;
        super.sendBroadcast(intent);
    }
    @Override public void sendBroadcast(Intent intent, String permission) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, false, null, null, null, 0, null, null))
            return;
        super.sendBroadcast(intent, permission);
    }
    @Override public void sendBroadcast(Intent intent, String permission, Bundle options) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, false, options, null, null, 0, null, null))
            return;
        super.sendBroadcast(intent, permission, options);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, true, null, null, null, 0, null, null))
            return;
        super.sendOrderedBroadcast(intent, permission);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, true, options, null, null, 0, null, null))
            return;
        super.sendOrderedBroadcast(intent, permission, options);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, true, options, result, handler, code, data, extras))
            return;
        super.sendOrderedBroadcast(intent, permission, options, result, handler, code, data, extras);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission, String appOp,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, true, null, result, handler, code, data, extras))
            return;
        super.sendOrderedBroadcast(intent, permission, appOp, result, handler, code, data, extras);
    }
    @Override public void sendOrderedBroadcast(Intent intent, int code, String permission,
            String appOp, BroadcastReceiver result, Handler handler, String data, Bundle extras,
            Bundle options) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, true, options, result, handler, code, data, extras))
            return;
        super.sendOrderedBroadcast(intent, code, permission, appOp, result, handler, data, extras, options);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        if (sendStubBroadcast(getBaseContext(), intent, permission, true, null, result, handler, code, data, extras))
            return;
        super.sendOrderedBroadcast(intent, permission, result, handler, code, data, extras);
    }
}
