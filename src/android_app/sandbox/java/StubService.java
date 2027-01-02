// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Application;
import android.app.Service;
import android.content.ComponentName;
import android.content.Intent;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Process;
import android.util.Log;
import java.util.Set;

/**
 * Lightweight child-process host Service for remote and isolated guest
 * Services (e.g. GeckoView GPU/tab subprocesses in 4XVR). Each nested subclass
 * S1..S8 runs in its own :svc1..:svc8 process declared in AndroidManifest.xml.
 */
public class StubService extends Service {
    private static final String TAG = "XRdroid";

    public static final class S1 extends StubService {}
    public static final class S2 extends StubService {}
    public static final class S3 extends StubService {}
    public static final class S4 extends StubService {}
    public static final class S5 extends StubService {}
    public static final class S6 extends StubService {}
    public static final class S7 extends StubService {}
    public static final class S8 extends StubService {}

    private final IBinder mToken = new Binder();
    private Service mGuestService;
    private String mGuestServiceClass;

    private static String extractCategoryValue(Intent intent, String prefix) {
        if (intent == null) return null;
        Set<String> cats = intent.getCategories();
        if (cats == null) return null;
        for (String cat : cats) {
            if (cat != null && cat.startsWith(prefix)) {
                return cat.substring(prefix.length());
            }
        }
        return null;
    }

    private Intent prepareGuestIntent(Intent intent, String svcClass) {
        Intent clean = new Intent(intent);
        Set<String> cats = clean.getCategories();
        if (cats != null) {
            String[] snapshot = cats.toArray(new String[0]);
            for (String cat : snapshot) {
                if (cat != null && (cat.startsWith(SandboxServices.CAT_TARGET_SVC)
                        || cat.startsWith(SandboxServices.CAT_TARGET_PROC))) {
                    clean.removeCategory(cat);
                }
            }
        }
        String guestPkg = SandboxPackageStore.guestPackage();
        if (guestPkg != null && svcClass != null) {
            clean.setComponent(new ComponentName(guestPkg, svcClass));
        }
        Application app = SandboxPackageStore.currentGuestApplication();
        if (app != null) {
            clean.setExtrasClassLoader(app.getClassLoader());
        }
        return clean;
    }

    private Service ensureGuestService(Intent intent) {
        String targetSvc = extractCategoryValue(intent, SandboxServices.CAT_TARGET_SVC);
        String targetProc = extractCategoryValue(intent, SandboxServices.CAT_TARGET_PROC);
        if (targetSvc == null || targetSvc.isEmpty()) {
            return mGuestService;
        }
        SandboxRuntime.startGuestChildProcess(this, targetProc);
        if (mGuestService != null && targetSvc.equals(mGuestServiceClass)) {
            return mGuestService;
        }
        if (mGuestService != null) {
            try {
                mGuestService.onDestroy();
            } catch (Throwable ignored) {
            }
            mGuestService = null;
            mGuestServiceClass = null;
        }
        mGuestService = SandboxServices.createGuestService(targetSvc, mToken);
        mGuestServiceClass = mGuestService != null ? targetSvc : null;
        return mGuestService;
    }

    @Override public IBinder onBind(Intent intent) {
        try {
            Service guest = ensureGuestService(intent);
            if (guest == null) return null;
            Intent clean = prepareGuestIntent(intent, mGuestServiceClass);
            Log.i(TAG, "StubService onBind -> " + mGuestServiceClass);
            return guest.onBind(clean);
        } catch (Throwable t) {
            Log.e(TAG, "StubService onBind failed", t);
            return null;
        }
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            Service guest = ensureGuestService(intent);
            if (guest == null) return START_NOT_STICKY;
            Intent clean = prepareGuestIntent(intent, mGuestServiceClass);
            return guest.onStartCommand(clean, flags, startId);
        } catch (Throwable t) {
            Log.e(TAG, "StubService onStartCommand failed", t);
            return START_NOT_STICKY;
        }
    }

    @Override public boolean onUnbind(Intent intent) {
        if (mGuestService == null) return false;
        try {
            return mGuestService.onUnbind(prepareGuestIntent(intent, mGuestServiceClass));
        } catch (Throwable t) {
            Log.w(TAG, "StubService onUnbind failed: " + t.getMessage());
            return false;
        }
    }

    @Override public void onRebind(Intent intent) {
        if (mGuestService == null) return;
        try {
            mGuestService.onRebind(prepareGuestIntent(intent, mGuestServiceClass));
        } catch (Throwable t) {
            Log.w(TAG, "StubService onRebind failed: " + t.getMessage());
        }
    }

    @Override public void onDestroy() {
        Service guest = mGuestService;
        mGuestService = null;
        mGuestServiceClass = null;
        if (guest != null) {
            try {
                guest.onDestroy();
            } catch (Throwable t) {
                Log.w(TAG, "StubService guest onDestroy failed: " + t.getMessage());
            }
        }
        super.onDestroy();
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                Process.killProcess(Process.myPid());
            }
        });
    }
}
