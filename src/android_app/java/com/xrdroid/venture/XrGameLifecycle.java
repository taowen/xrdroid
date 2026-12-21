// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.Application;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ProviderInfo;
import android.content.res.Resources;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import java.io.IOException;

/** One main-thread owner for the lifetime of the private guest process. */
final class XrGameLifecycle implements Application.ActivityLifecycleCallbacks {
    private static final String TAG = "XrGame";
    private static final long STOP_TIMEOUT_MS = 5000;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable close = this::closeIfIdle;
    private XrGuestContext context;
    private String selected;
    private int live;
    private boolean exiting;
    private long shutdownDeadline;

    void exit() {
        if (exiting) return;
        exiting = true;
        Log.i(TAG, "Closing private task: " + selected + " live=" + live);
        try {
            ActivityManager.AppTask task = XrComponentFactory.activeTask(context.getBaseContext(), selected);
            if (task != null) task.finishAndRemoveTask();
            if (live == 0) closeIfIdle();
        } catch (IOException e) {
            exiting = false;
            Log.e(TAG, "Cannot close private task", e);
        }
    }

    private void closeIfIdle() {
        main.removeCallbacks(close);
        if (live != 0) return;
        try {
            if (!exiting && XrComponentFactory.activeTask(context.getBaseContext(), selected) != null) return;
        } catch (IOException e) {
            Log.e(TAG, "Cannot determine private task state", e);
            return;
        }
        if (exiting && shutdownDeadline == 0) {
            shutdownDeadline = SystemClock.uptimeMillis() + STOP_TIMEOUT_MS;
            context.services.disconnect();
        }
        if (context.services.running(context.getBaseContext(), exiting)) {
            // Only an explicit exit can terminate an uncooperative guest.
            if (!exiting || SystemClock.uptimeMillis() < shutdownDeadline) {
                main.postDelayed(close, exiting ? 250 : 2000);
                return;
            }
            Log.w(TAG, "Timed out waiting for private services: " + selected);
        }
        Log.i(TAG, "Private task closed: " + selected);
        android.os.Process.killProcess(android.os.Process.myPid());
    }
    private Resources applicationResources;
    private int gameTheme;

    void install(Application app, XrGuestContext context, String activity) {
        this.context = context;
        selected = context.archive.packageName;
        PackageInfo game = context.archive;
        gameTheme = game.applicationInfo.theme;
        if (game.activities != null) for (ActivityInfo entry : game.activities) {
            if (entry.name.equals(activity)) gameTheme = entry.getThemeResource();
        }
        applicationResources = app.getResources();
        app.registerActivityLifecycleCallbacks(this);
        final String initializer = "org.venture_emu.game.PlatformInit";
        if (game.providers != null) for (ProviderInfo provider : game.providers) {
            if (!provider.name.equals(initializer) && !provider.name.startsWith(initializer + "$")) continue;
            try {
                app.getClassLoader().loadClass(initializer).getMethod("initializePrivate", Context.class, String.class)
                        .invoke(null, context, provider.name);
                Log.i(TAG, "Initialized " + provider.name);
            } catch (ReflectiveOperationException e) {
                throw new IllegalStateException("Game initialization failed", e);
            }
            break;
        }
    }
    @Override public void onActivityPreCreated(Activity a, Bundle state) {
        main.removeCallbacks(close);
        ++live;
        Log.i(TAG, "Creating " + a.getLocalClassName() + " live=" + live);
        if (a.getResources() != applicationResources) context.installResources(a.getResources());
        ActivityInfo target = XrComponentFactory.declaredActivity(a.getIntent().getStringExtra(XrComponentFactory.TARGET));
        int theme = target == null ? gameTheme : target.getThemeResource();
        if (theme != 0) a.setTheme(theme);
    }
    @Override public void onActivityCreated(Activity a, Bundle state) {}
    @Override public void onActivityResumed(Activity a) {}
    @Override public void onActivityStarted(Activity a) {}
    @Override public void onActivityPaused(Activity a) {}
    @Override public void onActivityStopped(Activity a) {}
    @Override public void onActivitySaveInstanceState(Activity a, Bundle state) {}
    @Override public void onActivityDestroyed(Activity a) {
        --live;
        Log.i(TAG, "Destroyed " + a.getLocalClassName() + " remaining=" + live);
        if (live == 0 && (exiting || !a.isChangingConfigurations()))
            main.post(close);
    }
}
