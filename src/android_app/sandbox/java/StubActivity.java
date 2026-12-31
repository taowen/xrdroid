// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.NativeActivity;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.util.Log;

import java.io.File;
import java.io.IOException;

// Adapted from sanbuff-cpp com.sanbuff.stub.StubActivity. NativeActivity
// dispatches surface, input, pause and resume callbacks to the guest.
public final class StubActivity extends NativeActivity {
    private static boolean filtered;

    static synchronized void ensureFiltered() {
        if (!filtered) {
            System.loadLibrary("xrdroid_seccomp");
            installGuestFilter();
            filtered = true;
        }
    }

    private static native void installGuestFilter();

    private XrGuestLayout layout;

    @Override public File getFilesDir() {
        return layout == null ? super.getFilesDir() : layout.files;
    }

    @Override public File getCacheDir() {
        return layout == null ? super.getCacheDir() : layout.cache;
    }

    @Override public File getExternalFilesDir(String type) {
        if (layout == null) return super.getExternalFilesDir(type);
        if (type == null || layout.externalFiles == null) return layout.externalFiles;
        if (type.contains("/") || type.equals("..")) throw new IllegalArgumentException("Invalid type");
        File subdir = new File(layout.externalFiles, type);
        return subdir.isDirectory() || subdir.mkdirs() ? subdir : null;
    }

    @Override public File getExternalCacheDir() {
        return layout == null ? super.getExternalCacheDir() : layout.externalCache;
    }

    @Override public File getObbDir() {
        return layout == null ? super.getObbDir() : layout.obb;
    }

    @Override protected void onCreate(Bundle state) {
        ensureFiltered();
        File dir = GameStore.active(getFilesDir());
        File apk = new File(dir, "base.apk");
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(apk, ParcelFileDescriptor.MODE_READ_ONLY)) {
            PackageInfo guest = getPackageManager().getPackageArchiveInfo(apk.getPath(), 0);
            if (guest == null) throw new IOException("Unreadable guest manifest");
            layout = new XrGuestLayout(getBaseContext(), guest.packageName);
            ResourcesLoader resources = new ResourcesLoader();
            resources.addProvider(ResourcesProvider.loadFromApk(fd));
            getResources().addLoaders(resources);
        } catch (IOException e) {
            throw new IllegalStateException("Cannot mount guest assets", e);
        }
        Log.i("XRdroid", "Starting guest in " + android.app.Application.getProcessName());
        super.onCreate(state);
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (intent != null) setIntent(intent);
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        exitIfFinished(this);
    }

    static void exitIfFinished(android.app.Activity activity) {
        // Dispose of guest globals only after NativeActivity has joined its workers.
        if (activity.isFinishing() && !activity.isChangingConfigurations())
            new Handler(Looper.getMainLooper()).post(new ExitProcessTask());
    }

    private static final class ExitProcessTask implements Runnable {
        @Override public void run() {
            Process.killProcess(Process.myPid());
        }
    }
}
