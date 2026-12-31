// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.database.DatabaseErrorHandler;
import android.database.sqlite.SQLiteDatabase;
import android.os.Build;
import android.os.Handler;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileNotFoundException;
import java.io.IOException;

// Storage portion of xrdroid 923a288e XrStubContext. Android still owns
// package identity, permissions, application context and system services.
final class XrStubContext extends ContextWrapper {
    private final XrGuestLayout layout;
    private final String pkg;
    private final boolean useHostObb;

    XrStubContext(Context base, String pkg) throws IOException {
        this(base, pkg, false);
    }

    private XrStubContext(Context base, String pkg, boolean useHostObb) throws IOException {
        super(base);
        this.pkg = pkg;
        this.useHostObb = useHostObb;
        layout = new XrGuestLayout(base, pkg);
    }

    static XrStubContext forGame(Context base) {
        File build = GameStore.active(new File(base.getApplicationInfo().dataDir, "files"));
        try {
            // GameStore.active validates <package>/<build> before returning it.
            // DEX games resolve OBB markers in Venture's Android OBB directory.
            return new XrStubContext(base, build.getParentFile().getName(), true);
        } catch (IOException e) {
            throw new IllegalStateException("Cannot prepare game storage", e);
        }
    }

    private Context wrap(Context base) {
        try {
            return new XrStubContext(base, pkg, useHostObb);
        } catch (IOException e) {
            throw new IllegalStateException("Cannot prepare guest storage", e);
        }
    }

    @Override public Context createDeviceProtectedStorageContext() {
        return wrap(super.createDeviceProtectedStorageContext());
    }

    @Override public Context createConfigurationContext(android.content.res.Configuration config) {
        return wrap(super.createConfigurationContext(config));
    }

    private static String leaf(String name) {
        if (name.isEmpty() || name.contains("/") || name.equals(".") || name.equals(".."))
            throw new IllegalArgumentException("Invalid file name");
        return name;
    }

    private static void checkMode(int mode) {
        if ((mode & 3) != 0) throw new SecurityException("World-accessible storage unsupported");
    }

    private static String[] names(File dir) {
        String[] names = dir.list();
        return names == null ? new String[0] : names;
    }

    private static File ensure(File dir) {
        if (dir == null) return null;
        if (!dir.isDirectory() && !dir.mkdirs() && !dir.isDirectory())
            throw new IllegalStateException("Cannot create " + dir);
        return dir;
    }

    @Override public File getDataDir() { return layout.files.getParentFile(); }
    @Override public File getFilesDir() { return ensure(layout.files); }
    @Override public File getCacheDir() { return ensure(layout.cache); }
    @Override public String[] fileList() { return names(getFilesDir()); }

    @Override public File getCodeCacheDir() { return ensure(new File(getDataDir(), "code_cache")); }
    @Override public File getNoBackupFilesDir() { return ensure(new File(getDataDir(), "no_backup")); }
    @Override public File getDir(String name, int mode) {
        checkMode(mode);
        return ensure(new File(getDataDir(), "app_" + leaf(name)));
    }
    @Override public File getFileStreamPath(String name) { return new File(getFilesDir(), leaf(name)); }
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return new FileInputStream(getFileStreamPath(name));
    }
    @Override public FileOutputStream openFileOutput(String name, int mode)
            throws FileNotFoundException {
        checkMode(mode);
        return new FileOutputStream(getFileStreamPath(name),
                (mode & MODE_APPEND) != 0);
    }
    @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }
    @Override public File getDatabasePath(String name) {
        if (new File(name).isAbsolute()) return new File(name);
        return new File(databases(), leaf(name));
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory) {
        return openOrCreateDatabase(name, mode, factory, null);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory, DatabaseErrorHandler handler) {
        checkMode(mode);
        int flags = SQLiteDatabase.CREATE_IF_NECESSARY;
        if ((mode & MODE_ENABLE_WRITE_AHEAD_LOGGING) != 0)
            flags |= SQLiteDatabase.ENABLE_WRITE_AHEAD_LOGGING;
        if ((mode & MODE_NO_LOCALIZED_COLLATORS) != 0)
            flags |= SQLiteDatabase.NO_LOCALIZED_COLLATORS;
        return SQLiteDatabase.openDatabase(getDatabasePath(name).getPath(), factory, flags, handler);
    }

    private File databases() { return ensure(new File(getDataDir(), "databases")); }
    @Override public String[] databaseList() { return names(databases()); }
    @Override public boolean deleteDatabase(String name) {
        return SQLiteDatabase.deleteDatabase(getDatabasePath(name));
    }

    @Override public File getExternalFilesDir(String type) {
        if (layout.externalFiles == null || type == null || type.isEmpty()) return layout.externalFiles;
        return ensure(new File(layout.externalFiles, leaf(type)));
    }
    @Override public File[] getExternalFilesDirs(String type) { return new File[]{getExternalFilesDir(type)}; }
    @Override public File getExternalCacheDir() { return layout.externalCache; }
    @Override public File[] getExternalCacheDirs() { return new File[]{getExternalCacheDir()}; }
    @Override public File getObbDir() { return useHostObb ? super.getObbDir() : layout.obb; }
    @Override public File[] getObbDirs() { return new File[]{getObbDir()}; }

    private String preferenceKey(String name) {
        return "virtual.default." + pkg.length() + "." + pkg + "." + leaf(String.valueOf(name));
    }
    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        return super.getSharedPreferences(preferenceKey(name), mode);
    }
    @Override public boolean deleteSharedPreferences(String name) {
        return super.deleteSharedPreferences(preferenceKey(name));
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
        if (Build.VERSION.SDK_INT >= 33 && receiver != null)
            return super.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
        return super.registerReceiver(receiver, filter);
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter,
                                             String broadcastPermission, Handler scheduler) {
        if (Build.VERSION.SDK_INT >= 33 && receiver != null)
            return super.registerReceiver(receiver, filter, broadcastPermission, scheduler,
                    Context.RECEIVER_NOT_EXPORTED);
        return super.registerReceiver(receiver, filter, broadcastPermission, scheduler);
    }
}
