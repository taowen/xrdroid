// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ResolveInfo;
import android.os.Binder;
import android.os.IBinder;
import android.util.Log;
import java.util.List;

/**
 * Lock-free ClientTransaction dispatcher for the sandboxed virtual Activity
 * lifecycle, aligned with sanbuff-cpp's encapsulated architecture
 * (vdesk_activity_state.cpp, vdesk_lifecycle_launch.c, vdesk_lifecycle_state.c,
 * vdesk_activity_client.c).
 *
 * Host/window classification lives in {@link SandboxHostPolicy}, self-guarded
 * virtual Activity state in {@link SandboxActivityStack}, 2D/VR host
 * coordination in {@link SandboxHostCoordinator}, and runtime permissions in
 * {@link SandboxPermissions}. Callers invoke those owning classes directly.
 */
final class SandboxLifecycle {
    private static final String TAG = "XRdroid";

    private SandboxLifecycle() {}

    static void launchMainActivity(String guestPkg, String mainClass) {
        Intent intent = new Intent(Intent.ACTION_MAIN);
        intent.addCategory(Intent.CATEGORY_LAUNCHER);
        intent.setComponent(new ComponentName(guestPkg, mainClass));
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        launchFromBinder(intent, null, null, -1);
    }

    // Invoked from native sandbox_activity.c or launchMainActivity.
    static int launchFromBinder(Intent intent, IBinder resultTo, String resultWho, int reqCode) {
        if (intent == null) return -1;
        ActivityInfo info = resolveActivityInfo(intent);
        if (info == null) {
            Log.w(TAG, "SandboxLifecycle cannot resolve activity for " + intent);
            return -1;
        }
        boolean wantVr = SandboxHostPolicy.needsVrHost(info.packageName, info.name,
                SandboxPackageStore.parsedManifest(), SandboxHostCoordinator.isInitialVrMode());
        Runnable pendingLaunch = makePendingLaunch(new Intent(intent), resultTo, resultWho, reqCode);
        SandboxHostCoordinator.LaunchRoute route = SandboxHostCoordinator.routeLaunch(wantVr, pendingLaunch);
        if (route.action == SandboxHostCoordinator.LaunchRoute.QUEUED) {
            return 0;
        }
        if (route.action == SandboxHostCoordinator.LaunchRoute.SWITCH_NEEDED) {
            Log.i(TAG, "Route guest Activity " + info.name + " -> " + (wantVr ? "VR" : "2D")
                    + " (hostVr=" + (route.host != null && route.host.isVrMode()) + ")");
            return SandboxHostCoordinator.openHostWindow(route.host, wantVr, intent, pendingLaunch);
        }
        if (!info.name.equals(SandboxPackageStore.primaryActivity())) {
            Log.i(TAG, "Route guest Activity " + info.name + " -> " + (wantVr ? "VR" : "2D")
                    + " (hostVr=" + (route.host != null && route.host.isVrMode()) + ")");
        }
        if (dispatchReuseOrClear(intent, info)) {
            return 0;
        }
        return dispatchFreshLaunch(route.host, info, intent, resultTo, resultWho, reqCode);
    }

    private static ActivityInfo resolveActivityInfo(Intent intent) {
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            return SandboxPackageStore.findActivityInfo(cn.getClassName());
        }
        ResolveInfo ri = SandboxPackageStore.resolveIntent(intent);
        if (ri != null && ri.activityInfo != null) {
            intent.setComponent(new ComponentName(ri.activityInfo.packageName, ri.activityInfo.name));
            return ri.activityInfo;
        }
        return null;
    }

    private static Runnable makePendingLaunch(final Intent play, final IBinder caller,
                                              final String who, final int code) {
        return new Runnable() {
            @Override public void run() {
                if (launchFromBinder(play, caller, who, code) < 0) {
                    if (SandboxHostCoordinator.isIdle()) SandboxHostCoordinator.finishAllHostsIfIdle();
                    else resumeTopIfPaused();
                }
            }
        };
    }

    private static boolean dispatchReuseOrClear(Intent intent, ActivityInfo info) {
        int flags = intent.getFlags();
        int mode = info.launchMode;
        boolean singleTop = (mode == ActivityInfo.LAUNCH_SINGLE_TOP)
                || (flags & Intent.FLAG_ACTIVITY_SINGLE_TOP) != 0;
        boolean singleTask = (mode == ActivityInfo.LAUNCH_SINGLE_TASK)
                || (mode == ActivityInfo.LAUNCH_SINGLE_INSTANCE)
                || (mode == 4); // ActivityInfo.LAUNCH_SINGLE_INSTANCE_PER_TASK
        boolean clearTop = singleTask || (flags & Intent.FLAG_ACTIVITY_CLEAR_TOP) != 0;
        boolean reorderToFront = !clearTop && (flags & Intent.FLAG_ACTIVITY_REORDER_TO_FRONT) != 0;

        SandboxActivityStack.LaunchPlan plan =
                SandboxActivityStack.planReuseOrClear(info.name, singleTop, singleTask, clearTop, reorderToFront);
        if (plan.pauseTop != null) {
            pauseQuietly(plan.pauseTop, "Pause top failed during reorderToFront");
        }
        destroyEntries(plan.toDestroy, "ClearTop destroy failed");
        if (!plan.toDestroy.isEmpty()) {
            SandboxHostCoordinator.finishEmptyInactiveHosts();
        }
        if (plan.reuseTarget == null) return false;
        if (SandboxActivityStack.markResumedIfPaused(plan.reuseTarget.token)) {
            try {
                SandboxTransactions.dispatchResumeTransaction(plan.reuseTarget.token);
            } catch (Throwable t) {
                Log.w(TAG, "Resume reused failed for " + plan.reuseTarget.className + ": " + t.getMessage());
            }
        }
        SandboxTransactions.dispatchNewIntent(plan.reuseTarget.token, new Intent(intent));
        Log.i(TAG, "Reused guest Activity instance: " + plan.reuseTarget.className);
        return true;
    }

    private static int dispatchFreshLaunch(StubActivity host, ActivityInfo info, Intent intent,
                                           IBinder resultTo, String resultWho, int reqCode) {
        IBinder vtoken = null;
        try {
            vtoken = SandboxBinderBridge.nativeNewVirtualToken();
        } catch (Throwable ignored) {
        }
        final IBinder token = vtoken != null ? vtoken : new Binder();
        SandboxHostCoordinator.PushResult push = SandboxHostCoordinator.pushIfHostActive(
                host, token, info, intent.getFlags(), resultTo, resultWho, reqCode);
        if (!push.accepted) return -1;
        if (push.prevTopToPause != null) {
            pauseQuietly(push.prevTopToPause, "Pause caller failed before launching " + info.name);
        }
        try {
            SandboxTransactions.dispatchLaunchTransaction(host, token, intent, info);
            Log.i(TAG, "Launched guest Activity via ClientTransaction: " + info.name);
            return 0; // ActivityManager.START_SUCCESS
        } catch (Throwable t) {
            Log.e(TAG, "ClientTransaction launch failed for " + info.name, t);
            SandboxActivityStack.removeByToken(token);
            return -1;
        }
    }

    static void resumeTopIfPaused() {
        SandboxActivityStack.Entry nextTop = SandboxActivityStack.top();
        if (nextTop == null) return;
        SandboxHostCoordinator.restoreHostForToken(nextTop.token);
        if (!SandboxActivityStack.markTopResumedIfPaused(nextTop.token)) return;
        try {
            SandboxTransactions.dispatchResumeTransaction(nextTop.token);
            Log.i(TAG, "Resumed guest Activity: " + nextTop.className);
        } catch (Throwable t) {
            Log.w(TAG, "Resume failed for " + nextTop.className + ": " + t.getMessage());
        }
    }

    static boolean finishAffinityFromBinder(IBinder token) {
        List<SandboxActivityStack.Entry> victims = SandboxActivityStack.removeAffinity(token);
        if (victims == null) return false;
        destroyEntries(victims, "finishAffinity destroy failed");
        if (SandboxHostCoordinator.handleEmptyStackAfterRemoval()) {
            return true;
        }
        resumeTopIfPaused();
        SandboxHostCoordinator.finishEmptyInactiveHosts();
        return true;
    }

    static boolean finishSubActivityFromBinder(IBinder callerToken, String resultWho, int reqCode) {
        List<SandboxActivityStack.Entry> victims =
                SandboxActivityStack.removeSubActivities(callerToken, resultWho, reqCode);
        if (victims == null) return false;
        destroyEntries(victims, "finishSubActivity destroy failed");
        resumeTopIfPaused();
        SandboxHostCoordinator.finishEmptyInactiveHosts();
        return true;
    }

    static boolean finishFromBinder(final IBinder token, final int resultCode, final Intent data) {
        if (SandboxActivityStack.find(token) == null) return false;
        final Intent copy = data != null ? new Intent(data) : null;
        if (SandboxHostCoordinator.deferFinishIfSwitching(new Runnable() {
            @Override public void run() { finishFromBinder(token, resultCode, copy); }
        })) {
            SandboxActivityStack.Entry pending = SandboxActivityStack.find(token);
            Log.i(TAG, "Deferring guest Activity finish during pending host switch: "
                    + (pending != null ? pending.className : token));
            return true;
        }
        // Snapshot caller metadata and mark FINISHED once (mirrors FUN_00258878).
        SandboxActivityStack.FinishInfo fi = SandboxActivityStack.beginFinish(token);
        if (fi == null) return false;
        Log.i(TAG, "Finishing guest Activity: " + fi.className);
        if (fi.callerToken != null && fi.requestCode >= 0) {
            try {
                SandboxTransactions.dispatchActivityResult(fi.callerToken, fi.resultWho,
                        fi.requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
        try {
            SandboxTransactions.dispatchDestroyTransaction(token, true);
        } catch (Throwable t) {
            Log.w(TAG, "Destroy transaction failed: " + t.getMessage());
        }
        boolean handled = onDestroyedFromBinder(token);
        resumeTopIfPaused();
        return handled;
    }

    static boolean onDestroyedFromBinder(IBinder token) {
        if (!SandboxActivityStack.removeByToken(token)) return false;
        if (!SandboxHostCoordinator.handleEmptyStackAfterRemoval()) {
            SandboxHostCoordinator.finishEmptyInactiveHosts();
        }
        return true;
    }

    static boolean onBackPressedFromBinder(IBinder token, IBinder callback) {
        if (!SandboxActivityStack.isVirtualToken(token)) return false;
        Log.i(TAG, "onBackPressedFromBinder for virtual token (callback=" + (callback != null) + ")");
        if (callback == null) {
            finishFromBinder(token, android.app.Activity.RESULT_CANCELED, null);
            return true;
        }
        try {
            Object cb = Class.forName("android.app.IRequestFinishCallback$Stub")
                    .getMethod("asInterface", IBinder.class)
                    .invoke(null, callback);
            cb.getClass().getMethod("requestFinish").invoke(cb);
        } catch (Throwable t) {
            Log.w(TAG, "requestFinish failed, finishing directly: " + t.getMessage());
            finishFromBinder(token, android.app.Activity.RESULT_CANCELED, null);
        }
        return true;
    }

    static void onHostActivityResult(int requestCode, int resultCode, Intent data) {
        SandboxActivityStack.Entry top = SandboxActivityStack.top();
        if (top != null) {
            try {
                SandboxTransactions.dispatchActivityResult(top.token, null, requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
    }

    static void onHostPause() {
        SandboxActivityStack.Entry top = SandboxActivityStack.markTopPaused();
        if (top != null) {
            pauseQuietly(top, "dispatchPauseTransaction failed");
        }
    }

    static void onHostResume() {
        SandboxActivityStack.Entry top = SandboxActivityStack.markTopResumedIfPaused();
        if (top != null) {
            try {
                SandboxTransactions.dispatchResumeTransaction(top.token);
                Log.i(TAG, "Resumed guest Activity: " + top.className);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchResumeTransaction failed: " + t.getMessage());
            }
        }
    }

    private static void pauseQuietly(SandboxActivityStack.Entry entry, String prefix) {
        try {
            SandboxTransactions.dispatchPauseTransaction(entry.token);
        } catch (Throwable t) {
            Log.w(TAG, prefix + " for " + entry.className + ": " + t.getMessage());
        }
    }

    static void destroyEntries(List<SandboxActivityStack.Entry> entries, String prefix) {
        for (SandboxActivityStack.Entry entry : entries) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(entry.token, true);
            } catch (Throwable t) {
                Log.w(TAG, prefix + " for " + entry.className + ": " + t.getMessage());
            }
        }
    }
}
