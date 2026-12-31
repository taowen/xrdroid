// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.database.DatabaseErrorHandler;
import android.database.sqlite.SQLiteDatabase;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.util.concurrent.Executor;

/**
 * Wraps a guest Activity's base Context to isolate app storage/preferences per
 * guest package, route explicit broadcasts/services/secondary Activities through
 * Venture's private :stub1 components, and default API 33+ receivers to
 * RECEIVER_NOT_EXPORTED.
 */
final class GuestActivityContext extends ContextWrapper {
    private final GuestFactory.JavaGuest guest;
    private final XrStubContext storage;
    private final boolean allowLegacyObbRead;

    GuestActivityContext(Context base, GuestFactory.JavaGuest guest) {
        super(base);
        this.guest = guest;
        this.allowLegacyObbRead = Build.VERSION.SDK_INT >= 33 && guest != null
                && guest.apk != null && new File(guest.apk.getParentFile(), "expansions").isFile();
        XrStubContext scoped = null;
        try {
            scoped = XrStubContext.forGame(base);
        } catch (RuntimeException ignored) {
        }
        this.storage = scoped;
    }

    private boolean isGrantedLegacyObbRead(String permission) {
        return allowLegacyObbRead
                && android.Manifest.permission.READ_EXTERNAL_STORAGE.equals(permission);
    }

    @Override public int checkSelfPermission(String permission) {
        return isGrantedLegacyObbRead(permission)
                ? PackageManager.PERMISSION_GRANTED : super.checkSelfPermission(permission);
    }

    @Override public int checkPermission(String permission, int pid, int uid) {
        return isGrantedLegacyObbRead(permission)
                ? PackageManager.PERMISSION_GRANTED : super.checkPermission(permission, pid, uid);
    }

    @Override public int checkCallingOrSelfPermission(String permission) {
        return isGrantedLegacyObbRead(permission)
                ? PackageManager.PERMISSION_GRANTED : super.checkCallingOrSelfPermission(permission);
    }

    @Override public File getDataDir() { return storage != null ? storage.getDataDir() : super.getDataDir(); }
    @Override public File getFilesDir() { return storage != null ? storage.getFilesDir() : super.getFilesDir(); }
    @Override public File getCacheDir() { return storage != null ? storage.getCacheDir() : super.getCacheDir(); }
    @Override public String[] fileList() { return storage != null ? storage.fileList() : super.fileList(); }
    @Override public File getCodeCacheDir() {
        return storage != null ? storage.getCodeCacheDir() : super.getCodeCacheDir();
    }
    @Override public File getNoBackupFilesDir() {
        return storage != null ? storage.getNoBackupFilesDir() : super.getNoBackupFilesDir();
    }
    @Override public File getDir(String name, int mode) {
        return storage != null ? storage.getDir(name, mode) : super.getDir(name, mode);
    }
    @Override public File getFileStreamPath(String name) {
        return storage != null ? storage.getFileStreamPath(name) : super.getFileStreamPath(name);
    }
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return storage != null ? storage.openFileInput(name) : super.openFileInput(name);
    }
    @Override public FileOutputStream openFileOutput(String name, int mode) throws FileNotFoundException {
        return storage != null ? storage.openFileOutput(name, mode) : super.openFileOutput(name, mode);
    }
    @Override public boolean deleteFile(String name) {
        return storage != null ? storage.deleteFile(name) : super.deleteFile(name);
    }
    @Override public File getDatabasePath(String name) {
        return storage != null ? storage.getDatabasePath(name) : super.getDatabasePath(name);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory) {
        return storage != null ? storage.openOrCreateDatabase(name, mode, factory)
                : super.openOrCreateDatabase(name, mode, factory);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory, DatabaseErrorHandler handler) {
        return storage != null ? storage.openOrCreateDatabase(name, mode, factory, handler)
                : super.openOrCreateDatabase(name, mode, factory, handler);
    }
    @Override public String[] databaseList() {
        return storage != null ? storage.databaseList() : super.databaseList();
    }
    @Override public boolean deleteDatabase(String name) {
        return storage != null ? storage.deleteDatabase(name) : super.deleteDatabase(name);
    }
    @Override public File getExternalFilesDir(String type) {
        return storage != null ? storage.getExternalFilesDir(type) : super.getExternalFilesDir(type);
    }
    @Override public File[] getExternalFilesDirs(String type) {
        return storage != null ? storage.getExternalFilesDirs(type) : super.getExternalFilesDirs(type);
    }
    @Override public File getExternalCacheDir() {
        return storage != null ? storage.getExternalCacheDir() : super.getExternalCacheDir();
    }
    @Override public File[] getExternalCacheDirs() {
        return storage != null ? storage.getExternalCacheDirs() : super.getExternalCacheDirs();
    }
    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        return storage != null ? storage.getSharedPreferences(name, mode)
                : super.getSharedPreferences(name, mode);
    }
    @Override public boolean deleteSharedPreferences(String name) {
        return storage != null ? storage.deleteSharedPreferences(name)
                : super.deleteSharedPreferences(name);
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

    @Override public void sendBroadcast(Intent intent) {
        super.sendBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent);
    }

    @Override public void sendBroadcast(Intent intent, String permission) {
        super.sendBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent, permission);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        super.sendOrderedBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent, permission);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission, BroadcastReceiver result,
                                               Handler handler, int code, String data, Bundle extras) {
        super.sendOrderedBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent,
                permission, result, handler, code, data, extras);
    }

    @Override public ComponentName startService(Intent source) {
        if (guest.services == null) return super.startService(source);
        Intent request = guest.services.route(source, true);
        if (request == null) return null;
        ComponentName started = super.startService(request);
        return started == null || request == source ? started : source.getComponent();
    }

    @Override public boolean stopService(Intent source) {
        if (guest.services == null) return super.stopService(source);
        Intent request = guest.services.route(source, false);
        return request != null && super.stopService(request);
    }

    @Override public boolean bindService(Intent source, ServiceConnection connection, int flags) {
        if (guest.services == null) return super.bindService(source, connection, flags);
        Intent request = guest.services.route(source, true);
        if (request == null) return false;
        ServiceConnection bridge = guest.connections.bind(connection,
                request == source ? null : request.getComponent(), source.getComponent());
        return super.bindService(request, bridge, flags);
    }

    @Override public boolean bindService(Intent source, int flags,
                                         Executor executor, ServiceConnection connection) {
        if (guest.services == null) return super.bindService(source, flags, executor, connection);
        Intent request = guest.services.route(source, true);
        if (request == null) return false;
        ServiceConnection bridge = guest.connections.bind(connection,
                request == source ? null : request.getComponent(), source.getComponent());
        return super.bindService(request, flags, executor, bridge);
    }

    @Override public void unbindService(ServiceConnection connection) {
        super.unbindService(guest.connections.remove(connection));
    }

    @Override public void startActivity(Intent intent) {
        super.startActivity(guest.activities != null ? guest.activities.route(intent) : intent);
    }

    @Override public void startActivity(Intent intent, Bundle options) {
        super.startActivity(guest.activities != null ? guest.activities.route(intent) : intent, options);
    }
}
