// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.ComponentName;
import android.content.ServiceConnection;
import java.util.concurrent.Executor;
import android.content.ContextWrapper;
import android.content.BroadcastReceiver;
import android.os.Bundle;
import android.os.Handler;
import android.content.SharedPreferences;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.view.Display;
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
    final XrIntentFilters<ActivityInfo> activities, receivers;
    private final File folder, root, deviceRoot, image;
    private final PackageManager packages;
    private final ApplicationInfo applicationInfo;
    private final ResourcesLoader loader;
    private final Resources resources;

    XrGuestContext(Context base, XrGuestContext app) {
        super(base);
        folder = app.folder;
        deviceRoot = app.deviceRoot;
        root = base.isDeviceProtectedStorage() ? deviceRoot : app.root;
        image = app.image;
        archive = app.archive;
        services = app.services;
        providers = app.providers;
        receivers = app.receivers;
        activities = app.activities;
        applicationInfo = root.equals(app.root) ? app.applicationInfo
                : describeApplication(app.applicationInfo, PackageManager.GET_META_DATA);
        loader = app.loader;
        resources = installResources(base);
        packages = new XrPackageManager(this, base.getPackageManager());
    }

    File deviceDirectory() { return deviceRoot; }
    File gameDirectory() { return folder; }

    boolean isSelf(String name) {
        return getPackageName().equals(name) || archive.packageName.equals(name);
    }

    @Override public Context createPackageContext(String name, int flags) throws PackageManager.NameNotFoundException {
        if (!isSelf(name)) return super.createPackageContext(name, flags);
        // Android owns the caller identity, code loader and restricted-context flags.
        Context base = super.createPackageContext(getPackageName(), flags);
        if (isDeviceProtectedStorage() && !base.isDeviceProtectedStorage())
            base = base.createDeviceProtectedStorageContext();
        return new XrGuestContext(base, this);
    }

    @Override public Context createDeviceProtectedStorageContext() {
        return new XrGuestContext(super.createDeviceProtectedStorageContext(), this);
    }

    @Override public Context createConfigurationContext(Configuration override) {
        return new XrGuestContext(super.createConfigurationContext(override), this);
    }

    @Override public Context createDisplayContext(Display display) {
        return new XrGuestContext(super.createDisplayContext(display), this);
    }

    XrGuestContext(Context base, File folder, XrComponentSlots slots) {
        super(base);
        loader = new ResourcesLoader();
        this.folder = folder;
        deviceRoot = new File(new File(base.getApplicationInfo().deviceProtectedDataDir, "app_xrdroid"), folder.getName());
        root = base.isDeviceProtectedStorage() ? deviceRoot
                : new File(new File(base.getDataDir(), "app_xrdroid"), folder.getName());
        File runtime = new File(folder, ".runtime");
        File apk = new File(runtime, "game.apk");
        image = apk;
        archive = base.getPackageManager().getPackageArchiveInfo(apk.getPath(),
                PackageManager.GET_ACTIVITIES | PackageManager.GET_META_DATA | PackageManager.GET_PROVIDERS
                        | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                        | PackageManager.MATCH_DISABLED_COMPONENTS);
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
        resources = installResources(base);
        XrProcesses processes = new XrProcesses();
        services = new XrServices(base.getPackageName(), archive, slots, processes);
        slots.workers.joinWorker(services);
        receivers = new XrIntentFilters<>(XrComponents.Kind.RECEIVER, archive.receivers);
        activities = new XrIntentFilters<>(XrComponents.Kind.ACTIVITY, archive.activities);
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
    // ContextWrapper forwards the options and app-op overloads directly to
    // its base. Route each once and leave delivery and PendingResult to Android.
    @Override public void sendBroadcast(Intent intent, String permission, Bundle options) {
        super.sendBroadcast(XrComponentFactory.routeBroadcast(intent), permission, options);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options) {
        super.sendOrderedBroadcast(XrComponentFactory.routeBroadcast(intent), permission, options);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission, Bundle options,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        super.sendOrderedBroadcast(XrComponentFactory.routeBroadcast(intent), permission, options,
                result, handler, code, data, extras);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission, String appOp,
            BroadcastReceiver result, Handler handler, int code, String data, Bundle extras) {
        super.sendOrderedBroadcast(XrComponentFactory.routeBroadcast(intent), permission, appOp,
                result, handler, code, data, extras);
    }

    @Override public void sendOrderedBroadcast(Intent intent, int code, String permission, String appOp,
            BroadcastReceiver result, Handler handler, String data, Bundle extras, Bundle options) {
        super.sendOrderedBroadcast(XrComponentFactory.routeBroadcast(intent), code, permission, appOp,
                result, handler, data, extras, options);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        sendOrderedBroadcast(intent, permission, null, null, 0, null, null);
    }
    @Override public void sendOrderedBroadcast(Intent intent, String permission,
            BroadcastReceiver result, Handler handler,
            int code, String data, Bundle extras) {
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
        info.deviceProtectedDataDir = deviceRoot.getPath();
        info.className = guest.className;
        info.theme = guest.theme;
        info.labelRes = guest.labelRes;
        info.nonLocalizedLabel = guest.nonLocalizedLabel;
        info.descriptionRes = guest.descriptionRes;
        info.icon = guest.icon;
        info.logo = guest.logo;
        info.banner = guest.banner;
        return info;
    }

    @Override public ApplicationInfo getApplicationInfo() { return applicationInfo; }
    @Override public String getPackageResourcePath() { return image.getPath(); }

    // Loading two APKs with the same package ID into one AssetManager lets
    // Android resolve numeric IDs but hides the second package from getIdentifier.
    // Keep the framework loader for installed windows and use an archive-only
    // resource table for guest lookups, including configuration overrides.
    private Resources installResources(Context base) {
        base.getResources().addLoaders(loader);
        ApplicationInfo info = new ApplicationInfo(archive.applicationInfo);
        info.sourceDir = info.publicSourceDir = image.getPath();
        try {
            if (android.os.Build.VERSION.SDK_INT >= 31)
                return base.getPackageManager().getResourcesForApplication(info, base.getResources().getConfiguration());
            return base.getPackageManager().getResourcesForApplication(info);
        } catch (PackageManager.NameNotFoundException e) {
            throw new IllegalStateException("Cannot load private application resources", e);
        }
    }

    @Override public Resources getResources() { return resources; }
    @Override public android.content.res.AssetManager getAssets() { return resources.getAssets(); }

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
