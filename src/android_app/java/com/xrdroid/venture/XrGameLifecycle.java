// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.Application;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import java.io.IOException;

/** One main-thread owner for the lifetime of the private guest process. */
final class XrGameLifecycle implements Application.ActivityLifecycleCallbacks {
    private static final String TAG = "XrGame";
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Runnable close = this::closeIfIdle;
    private XrGuestContext context;
    private String selected;
    private int gameTheme;
    private static final int RETRY_MS = 500;
    private final Runnable retryTasks = this::retrySnapshot;
    private int retryDelay = RETRY_MS;

    private void retrySnapshot() {
        try {
            XrRuntime.flushTasks();
            retryDelay = RETRY_MS;
            // A stale ledger may have left the last idle check at CHECK_TASK.
            if (XrRuntime.live() == 0) main.post(close);
        } catch (IOException e) {
            retryDelay = Math.min(10000, retryDelay * 2);
            retrySnapshot(e);
        }
    }

    private void retrySnapshot(IOException e) {
        Log.w(TAG, "Cannot save task snapshot, retrying", e);
        main.removeCallbacks(retryTasks);
        main.postDelayed(retryTasks, retryDelay);
    }

    // A guest may be waiting for a worker on its main thread. Stop admitting
    // new requests on the provider's Binder thread before queuing UI teardown.
    boolean requestExit(String id) {
        if (!context.services.beginClose(id)) return false;
        main.post(this::exit);
        return true;
    }

    private void exit() {
        if (!XrRuntime.beginExit()) return;
        Log.i(TAG, "Closing private task: " + selected + " live=" + XrRuntime.live());
        try {
            java.util.List<ActivityManager.AppTask> tasks = XrComponentFactory.tasks(context.getBaseContext(), selected);
            Log.i(TAG, "Closing visible app tasks=" + tasks.size());
            for (ActivityManager.AppTask task : tasks) {
                try { task.finishAndRemoveTask(); }
                catch (IllegalArgumentException gone) { /* Already removed by Android. */ }
            }
        } catch (IOException e) {
            Log.e(TAG, "Cannot read the private task selection", e);
        }
        // AppTask can omit a background task on a different PICO display.
        // Close every live instance even when enumeration succeeded.
        for (Activity a : new java.util.ArrayList<>(XrActivityBridge.liveActivities()))
            if (!a.isFinishing()) a.finishAndRemoveTask();
        main.post(close);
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
        ActivityManager.RunningAppProcessInfo state = new ActivityManager.RunningAppProcessInfo();
        ActivityManager.getMyMemoryState(state);
        return state.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE;
    }

    private void closeIfIdle() {
        main.removeCallbacks(close);
        int action = XrRuntime.pollShutdown();
        if (action == XrRuntime.CHECK_TASK) {
            try {
                action = XrRuntime.taskChecked(XrComponentFactory.activeTask(context.getBaseContext(), selected) != null);
            } catch (IOException e) {
                Log.e(TAG, "Cannot determine private task state", e);
                return;
            }
        }
        if (action == XrRuntime.IDLE) return;
        if (action == XrRuntime.DISCONNECT) {
            context.services.disconnect(null);
            action = XrRuntime.pollShutdown();
        }
        boolean busy = action == XrRuntime.WAIT_ACTIVITY
                || context.services.running(context.getBaseContext(), action == XrRuntime.STOP_SERVICES);
        if (action == XrRuntime.CHECK_SERVICES && !busy) busy = awaitingReceiver();
        int delay = XrRuntime.componentsChecked(busy);
        if (delay > 0) {
            main.postDelayed(close, delay);
            return;
        }
        if (delay < 0) Log.w(TAG, "Timed out waiting for private components: " + selected);
        main.removeCallbacks(retryTasks);
        try { XrRuntime.flushTasks(); }
        catch (IOException e) { Log.w(TAG, "Unable to persist final task snapshot", e); }
        XrLaunchStatus.ready();
        Log.i(TAG, "Private task closed: " + selected);
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    void install(Application app, XrGuestContext context, String activity) {
        this.context = context;
        selected = context.archive.packageName;
        PackageInfo game = context.archive;
        gameTheme = game.applicationInfo.theme;
        if (game.activities != null) for (ActivityInfo entry : game.activities) {
            if (entry.name.equals(activity)) gameTheme = entry.getThemeResource();
        }
        app.registerActivityLifecycleCallbacks(this);
        XrIntentFilters.registerReceivers(app, context.receivers);
        XrLaunchStatus.enter("初始化 Provider");
        context.providers.install(app);
    }
    @Override public void onActivityPreCreated(Activity a, Bundle state) {
        if (!XrRuntime.exiting()) main.removeCallbacks(close);
        int handle = XrActivityBridge.attach(a, state);
        // Install the host Instrumentation hook for every hosted Activity here,
        // not only for generated subclasses whose onCreate was overridden, so
        // final Activity classes still route startActivityForResult through the
        // shared native request table.
        XrActivityBridge.installHostInstrumentation(a, state);
        if (handle > 0) {
            try { XrRuntime.created(handle, XrComponentFactory.owns(a) ? a.getTaskId() : -1); }
            catch (IOException e) { retrySnapshot(e); }
        }
        Log.i(TAG, "Creating " + a.getLocalClassName() + " live=" + XrRuntime.live());
        ActivityInfo target = XrComponentFactory.hostedActivity(a.getComponentName().getClassName());
        android.content.Intent delivered = XrComponentFactory.deliver(a, a.getIntent());
        if (delivered != null) a.setIntent(delivered);
        int theme = target == null ? gameTheme : target.getThemeResource();
        if (theme != 0) a.setTheme(theme);
    }
    @Override public void onActivityCreated(Activity a, Bundle state) {
        if (XrRuntime.exiting()) a.finishAndRemoveTask();
    }
    @Override public void onActivityPostResumed(Activity a) {
        // Resuming is only an intermediate checkpoint.  Readiness requires a
        // drawn frame and a responsive main thread (see XrStubRuntime).
        if (!a.isFinishing() && XrComponentFactory.hostedActivity(a.getComponentName().getClassName()) != null)
            XrLaunchStatus.enter("页面已恢复");
    }
    @Override public void onActivityResumed(Activity a) {
        int handle = XrActivityBridge.activityIndex(a);
        if (handle > 0) {
            try { XrRuntime.resumed(handle); }
            catch (IOException e) { retrySnapshot(e); }
        }
        XrActivityBridge.dispatchLifecycle(a, 1);
    }
    @Override public void onActivityStarted(Activity a) {}
    @Override public void onActivityPaused(Activity a) {
        int handle = XrActivityBridge.activityIndex(a);
        if (handle > 0) {
            try { XrRuntime.paused(handle); }
            catch (IOException e) { retrySnapshot(e); }
        }
        XrActivityBridge.dispatchLifecycle(a, 2);
    }
    @Override public void onActivityStopped(Activity a) {}
    @Override public void onActivitySaveInstanceState(Activity a, Bundle state) {}
    @Override public void onActivityDestroyed(Activity a) {
        int handle = XrActivityBridge.activityIndex(a);
        boolean idle;
        if (handle > 0) {
            try { idle = XrRuntime.destroyed(handle, a.isChangingConfigurations(), a.isFinishing()); }
            catch (IOException e) {
                retrySnapshot(e);
                idle = XrRuntime.live() == 0 && (XrRuntime.exiting() || !a.isChangingConfigurations());
            }
        } else {
            idle = XrRuntime.live() == 0 && (XrRuntime.exiting() || !a.isChangingConfigurations());
        }
        XrActivityBridge.detach(a);
        Log.i(TAG, "Destroyed " + a.getLocalClassName() + " remaining=" + XrRuntime.live());
        if (idle) main.post(close);
    }
}
