// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.NativeActivity;
import android.content.Context;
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

    private File apk;

    @Override protected void attachBaseContext(Context base) {
        ensureFiltered();
        File dir = GameStore.active(base.getFilesDir());
        apk = new File(dir, "base.apk");
        PackageInfo guest = base.getPackageManager().getPackageArchiveInfo(apk.getPath(), 0);
        if (guest == null) throw new IllegalStateException("Unreadable guest manifest");
        try {
            super.attachBaseContext(new XrStubContext(base, guest.packageName));
        } catch (IOException e) {
            throw new IllegalStateException("Cannot prepare guest storage", e);
        }
    }

    @Override protected void onCreate(Bundle state) {
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(apk, ParcelFileDescriptor.MODE_READ_ONLY)) {
            ResourcesLoader resources = new ResourcesLoader();
            resources.addProvider(ResourcesProvider.loadFromApk(fd));
            getResources().addLoaders(resources);
            GuestPackageCompat.install(getApplicationContext(), apk, null, null);
            GuestFactory.mountFiles(this, apk, null);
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
