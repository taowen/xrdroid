// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.ComponentName;
import android.content.ServiceConnection;
import java.util.concurrent.Executor;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Resources;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import android.os.ParcelFileDescriptor;
import android.database.DatabaseErrorHandler;
import android.database.sqlite.SQLiteDatabase;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileNotFoundException;
import java.io.IOException;

/** A guest's files and resource namespace. The OS caller remains Venture. */
public final class XrGuestContext extends ContextWrapper {
    final PackageInfo archive;
    final XrServices services;
    final XrProviders providers;
    final XrIntentFilters activities, receivers;
    private final File folder, root, image;
    private final PackageManager packages;
    private final ApplicationInfo applicationInfo;
    private final ResourcesLoader loader;

    XrGuestContext(Context base, XrGuestContext app) {
        super(base);
        folder = app.folder;
        root = app.root;
        image = app.image;
        archive = app.archive;
        services = app.services;
        providers = app.providers;
        receivers = app.receivers;
        activities = app.activities;
        packages = app.packages;
        applicationInfo = app.applicationInfo;
        loader = app.loader;
    }

    XrGuestContext(Context base, File folder, XrComponentSlots slots) {
        super(base);
        loader = new ResourcesLoader();
        this.folder = folder;
        root = new File(new File(base.getDataDir(), "app_xrdroid"), folder.getName());
        File runtime = new File(folder, ".runtime");
        File apk = new File(runtime, "game.apk");
        image = apk;
        archive = base.getPackageManager().getPackageArchiveInfo(apk.getPath(),
                PackageManager.GET_ACTIVITIES | PackageManager.GET_META_DATA | PackageManager.GET_PROVIDERS
                        | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS);
        if (archive == null || !folder.getName().equals(archive.packageName))
            throw new IllegalStateException("Invalid private application image");
        ApplicationInfo info = base.getApplicationInfo();
        info.metaData = archive.applicationInfo.metaData;
        info.splitSourceDirs = info.splitPublicSourceDirs = new String[]{apk.getPath()};
        info.splitNames = new String[]{"game"};
        info.nativeLibraryDir = new File(runtime, "lib").getPath();
        applicationInfo = describeApplication(info, PackageManager.GET_META_DATA);
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(apk, ParcelFileDescriptor.MODE_READ_ONLY)) {
            loader.addProvider(ResourcesProvider.loadFromApk(fd));
        } catch (IOException e) { throw new IllegalStateException(e); }
        installResources(base.getResources());
        XrProcesses processes = new XrProcesses(archive);
        services = new XrServices(base.getPackageName(), archive, slots, processes);
        slots.workers.joinWorker(services);
        receivers = new XrIntentFilters(archive.receivers);
        activities = new XrIntentFilters(archive.activities);
        XrIntentFilters.read(this);
        providers = new XrProviders(archive, base, processes);
        packages = new XrPackageManager(this, base.getPackageManager());
    }

    @Override public android.content.ContentResolver getContentResolver() {
        return providers.resolver;
    }

    @Override public void sendBroadcast(Intent intent) {
        sendBroadcast(intent, null);
    }
    @Override public void sendBroadcast(Intent intent, String permission) {
        super.sendBroadcast(XrComponentFactory.routeBroadcast(intent), permission);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        sendOrderedBroadcast(intent, permission, null, null, 0, null, null);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission,
            android.content.BroadcastReceiver result, android.os.Handler handler,
            int code, String data, android.os.Bundle extras) {
        super.sendOrderedBroadcast(XrComponentFactory.routeBroadcast(intent), permission, result, handler, code, data, extras);
    }

    @Override public ComponentName startService(Intent intent) {
        return services.start(getBaseContext(), intent, false);
    }
    @Override public ComponentName startForegroundService(Intent intent) {
        return services.start(getBaseContext(), intent, true);
    }
    @Override public boolean stopService(Intent intent) {
        return services.stop(getBaseContext(), intent);
    }
    @Override public boolean bindService(Intent intent, ServiceConnection connection, int flags) {
        Context base = getBaseContext();
        return services.bind(base, intent, connection, (target, callback) -> base.bindService(target, callback, flags));
    }
    @Override public boolean bindService(Intent intent, int flags, Executor executor, ServiceConnection connection) {
        Context base = getBaseContext();
        return services.bind(base, intent, connection, (target, callback) -> base.bindService(target, flags, executor, callback));
    }
    @Override public boolean bindService(Intent intent, ServiceConnection connection, BindServiceFlags flags) {
        Context base = getBaseContext();
        return services.bind(base, intent, connection, (target, callback) -> base.bindService(target, callback, flags));
    }
    @Override public boolean bindService(Intent intent, BindServiceFlags flags, Executor executor, ServiceConnection connection) {
        Context base = getBaseContext();
        return services.bind(base, intent, connection, (target, callback) -> base.bindService(target, flags, executor, callback));
    }
    @Override public void unbindService(ServiceConnection connection) {
        services.unbind(getBaseContext(), connection);
    }

    @Override public void startActivity(Intent intent) {
        super.startActivity(XrComponentFactory.route(intent));
    }
    @Override public void startActivity(Intent intent, android.os.Bundle options) {
        super.startActivity(XrComponentFactory.route(intent), options);
    }

    @Override public PackageManager getPackageManager() { return packages; }
    @Override public String getPackageCodePath() { return image.getPath(); }
    // Keep the framework's LoadedApk identity and split loader intact. Code
    // asking for guest paths (including JNI clients) sees the same APK and
    // data directory through Context and PackageManager.
    ApplicationInfo describeApplication(ApplicationInfo system, long flags) {
        ApplicationInfo info = new ApplicationInfo(system);
        ApplicationInfo guest = archive.applicationInfo;
        info.metaData = (flags & PackageManager.GET_META_DATA) != 0 && guest.metaData != null
                ? new android.os.Bundle(guest.metaData) : null;
        info.sourceDir = info.publicSourceDir = image.getPath();
        info.splitSourceDirs = info.splitPublicSourceDirs = info.splitNames = null;
        info.nativeLibraryDir = new File(image.getParentFile(), "lib").getPath();
        info.dataDir = getDataDir().getPath();
        info.className = guest.className;
        info.theme = guest.theme;
        return info;
    }

    @Override public ApplicationInfo getApplicationInfo() { return applicationInfo; }
    @Override public String getPackageResourcePath() { return image.getPath(); }

    void installResources(Resources resources) {
        resources.addLoaders(loader);
    }

    private File directory(String name) {
        File dir = new File(root, name);
        if (!dir.isDirectory() && !dir.mkdirs() && !dir.isDirectory())
            throw new IllegalStateException("Cannot create " + dir);
        return dir;
    }
    private static String child(String name) {
        if (name.isEmpty() || name.equals(".") || name.equals("..") || name.contains("/"))
            throw new IllegalArgumentException("Expected one filename");
        return name;
    }

    private static void checkMode(int mode) {
        if ((mode & (MODE_WORLD_READABLE | MODE_WORLD_WRITEABLE)) != 0)
            throw new SecurityException("World-accessible files are not supported");
    }

    @Override public File getDataDir() { return directory(""); }
    @Override public File getDir(String name, int mode) {
        checkMode(mode);
        return directory("app_" + child(name));
    }
    @Override public File getFileStreamPath(String name) { return new File(getFilesDir(), child(name)); }
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return new FileInputStream(getFileStreamPath(name));
    }
    @Override public FileOutputStream openFileOutput(String name, int mode) throws FileNotFoundException {
        checkMode(mode);
        return new FileOutputStream(getFileStreamPath(name), (mode & MODE_APPEND) != 0);
    }
    @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }

    private static String[] list(File dir) {
        String[] files = dir.list();
        return files == null ? new String[0] : files;
    }
    @Override public String[] fileList() { return list(getFilesDir()); }
    @Override public File getDatabasePath(String name) {
        if (new File(name).isAbsolute()) return new File(name);
        return new File(directory("databases"), child(name));
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode, SQLiteDatabase.CursorFactory factory) {
        return openOrCreateDatabase(name, mode, factory, null);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory, DatabaseErrorHandler handler) {
        checkMode(mode);
        int flags = SQLiteDatabase.CREATE_IF_NECESSARY;
        if ((mode & MODE_ENABLE_WRITE_AHEAD_LOGGING) != 0) flags |= SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING;
        if ((mode & MODE_NO_LOCALIZED_COLLATORS) != 0) flags |= SQLiteDatabase.NO_LOCALIZED_COLLATORS;
        return SQLiteDatabase.openDatabase(getDatabasePath(name).getPath(), factory, flags, handler);
    }
    @Override public String[] databaseList() { return list(directory("databases")); }
    @Override public boolean deleteDatabase(String name) { return SQLiteDatabase.deleteDatabase(getDatabasePath(name)); }
    @Override public File[] getObbDirs() { return new File[]{getObbDir()}; }
    @Override public File[] getExternalFilesDirs(String type) { return new File[]{getExternalFilesDir(type)}; }
    @Override public File getExternalCacheDir() {
        File base = super.getExternalCacheDir();
        if (base == null) return null;
        File dir = new File(new File(base, "xrdroid"), folder.getName());
        return dir.mkdirs() || dir.isDirectory() ? dir : null;
    }
    @Override public File[] getExternalCacheDirs() { return new File[]{getExternalCacheDir()}; }
    @Override public File getFilesDir() { return directory("files"); }
    @Override public File getCacheDir() { return directory("cache"); }
    @Override public File getCodeCacheDir() { return directory("code_cache"); }
    @Override public File getNoBackupFilesDir() { return directory("no_backup"); }
    @Override public File getExternalFilesDir(String type) {
        File base = super.getExternalFilesDir(null);
        if (base == null) return null;
        File dir = new File(new File(base, "xrdroid"), folder.getName());
        if (type != null) dir = new File(dir, type);
        return dir.isDirectory() || dir.mkdirs() ? dir : null;
    }
    @Override public File getObbDir() { return new File(folder, "obb"); }
    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        return super.getSharedPreferences(folder.getName() + "." + name, mode);
    }
    @Override public boolean deleteSharedPreferences(String name) {
        return super.deleteSharedPreferences(folder.getName() + "." + name);
    }
}
