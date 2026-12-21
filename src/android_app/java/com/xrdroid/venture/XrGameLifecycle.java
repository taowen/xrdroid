// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.Application;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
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
    private final java.util.Set<Activity> activities =
            java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<>());
    private boolean exiting;
    private long shutdownDeadline;

    // A guest may be waiting for a worker on its main thread. Stop admitting
    // new requests on the provider's Binder thread before queuing UI teardown.
    void requestExit() {
        if (context.services.beginClose()) main.post(this::exit);
    }

    private void exit() {
        if (exiting) return;
        exiting = true;
        Log.i(TAG, "Closing private task: " + selected + " live=" + activities.size());
        try {
            java.util.List<ActivityManager.AppTask> tasks = XrComponentFactory.tasks(context.getBaseContext(), selected);
            for (ActivityManager.AppTask task : tasks) task.finishAndRemoveTask();
        } catch (IOException e) {
            Log.e(TAG, "Cannot read the private task selection", e);
            for (Activity activity : activities) activity.finishAndRemoveTask();
        }
        if (activities.isEmpty()) closeIfIdle();
    }

    void receiverStarted() {
        main.removeCallbacks(close);
        main.post(close);
    }

    // goAsync() transfers the PendingResult to guest code. AMS keeps the
    // process at service importance or higher until finish() is called.
    private boolean awaitingReceiver() {
        // A user-requested exit holds our startup provider from the foreground
        // library. That alone raises importance, even with no pending receiver.
        if (exiting) return false;
        ActivityManager.RunningAppProcessInfo state = new ActivityManager.RunningAppProcessInfo();
        ActivityManager.getMyMemoryState(state);
        return state.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE;
    }

    private void closeIfIdle() {
        main.removeCallbacks(close);
        if (!activities.isEmpty()) return;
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
        if (context.services.running(context.getBaseContext(), exiting) || awaitingReceiver()) {
            // Only an explicit exit can terminate an uncooperative guest.
            if (!exiting || SystemClock.uptimeMillis() < shutdownDeadline) {
                main.postDelayed(close, exiting ? 250 : 2000);
                return;
            }
            Log.w(TAG, "Timed out waiting for private components: " + selected);
        }
        XrLaunchStatus.ready();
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
        context.receivers.registerReceivers(app);
        XrLaunchStatus.enter("初始化 Provider");
        context.providers.install(app);
    }
    @Override public void onActivityPreCreated(Activity a, Bundle state) {
        main.removeCallbacks(close);
        activities.add(a);
        Log.i(TAG, "Creating " + a.getLocalClassName() + " live=" + activities.size());
        if (a.getResources() != applicationResources) context.installResources(a.getResources());
        ActivityInfo target = XrComponentFactory.hostedActivity(a.getComponentName().getClassName());
        android.content.Intent delivered = XrComponentFactory.deliver(a, a.getIntent());
        if (delivered != null) a.setIntent(delivered);
        int theme = target == null ? gameTheme : target.getThemeResource();
        if (theme != 0) a.setTheme(theme);
    }
    @Override public void onActivityCreated(Activity a, Bundle state) {
        if (exiting) a.finishAndRemoveTask();
    }
    @Override public void onActivityPostResumed(Activity a) {
        if (!a.isFinishing() && XrComponentFactory.hostedActivity(a.getComponentName().getClassName()) != null)
            XrLaunchStatus.ready();
    }
    @Override public void onActivityResumed(Activity a) {}
    @Override public void onActivityStarted(Activity a) {}
    @Override public void onActivityPaused(Activity a) {}
    @Override public void onActivityStopped(Activity a) {}
    @Override public void onActivitySaveInstanceState(Activity a, Bundle state) {}
    @Override public void onActivityDestroyed(Activity a) {
        activities.remove(a);
        Log.i(TAG, "Destroyed " + a.getLocalClassName() + " remaining=" + activities.size());
        if (activities.isEmpty() && (exiting || !a.isChangingConfigurations()))
            main.post(close);
    }
}
