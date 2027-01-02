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
 * Lock-free facade and ClientTransaction dispatcher for the sandboxed virtual
 * Activity lifecycle, aligned with sanbuff-cpp's encapsulated architecture
 * (vdesk_activity_state.cpp, vdesk_lifecycle_launch.c, vdesk_lifecycle_state.c,
 * vdesk_activity_client.c).
 *
 * Host/window classification lives in {@link SandboxHostPolicy}, self-guarded
 * virtual Activity state in {@link SandboxActivityStack}, and 2D/VR host
 * coordination in {@link SandboxHostCoordinator}. All Android IPC and
 * ClientTransaction calls execute in this dispatcher with no shared lock.
 */
final class SandboxLifecycle {
    private static final String TAG = "XRdroid";

    private static final SandboxActivityStack sStack = new SandboxActivityStack();
    private static final SandboxHostCoordinator sHosts = new SandboxHostCoordinator(sStack);

    private SandboxLifecycle() {}

    static void setInitialVrMode(boolean vrMode) {
        sHosts.setInitialVrMode(vrMode);
    }

    static void onHostCreated(StubActivity host) {
        sHosts.onHostCreated(host);
    }

    static void attachHost(StubActivity host, IBinder hostToken) {
        sHosts.attachHost(host, hostToken);
    }

    static void onHostResumed(StubActivity host) {
        sHosts.onHostResumed(host, new Runnable() {
            @Override public void run() { onHostResume(); }
        });
    }

    static boolean onHostDestroyed(StubActivity host) {
        return sHosts.onHostDestroyed(host, new SandboxHostCoordinator.DestroyChildren() {
            @Override public void destroy(List<SandboxActivityStack.Entry> entries) {
                destroyEntries(entries, "Destroy child on host teardown failed");
            }
        }, new Runnable() {
            @Override public void run() { resumeTopIfPaused(); }
        });
    }

    static StubActivity activeHost() {
        return sHosts.activeHost();
    }

    static boolean activeHost(StubActivity host) {
        return sHosts.isActiveHost(host);
    }

    static void finishAllHostsIfIdle() {
        sHosts.finishAllHostsIfIdle();
    }

    // Policy delegates (preserved for callers and tests).
    static boolean needsVrWindow(String pkg, String activity, ManifestXml.ParsedManifest manifest) {
        return SandboxHostPolicy.needsVrWindow(pkg, activity, manifest);
    }

    static boolean needsVrHost(String pkg, String activity,
                               ManifestXml.ParsedManifest manifest, boolean initialVrMode) {
        return SandboxHostPolicy.needsVrHost(pkg, activity, manifest, initialVrMode);
    }

    static boolean prefersVrLaunch(String pkg, String activity, String selectionReason,
                                   ManifestXml.ParsedManifest manifest) {
        return SandboxHostPolicy.prefersVrLaunch(pkg, activity, selectionReason, manifest);
    }

    static boolean isHostTransition(Intent intent) {
        return SandboxHostPolicy.isHostTransition(intent);
    }

    // Test hooks.
    static boolean isIdleForTest() {
        return sHosts.isIdle();
    }

    static void beginPendingSwitchForTest(boolean targetVr) {
        sHosts.beginPendingSwitch(targetVr);
    }

    static void clearStateForTest() {
        sHosts.clear();
    }

    // Stack & token queries.
    static IBinder hostTokenFor(IBinder token) {
        return sStack.hostTokenFor(token);
    }

    static IBinder topVirtualToken() {
        return sStack.topToken();
    }

    static boolean isVirtualToken(IBinder token) {
        return sStack.isVirtualToken(token);
    }

    static boolean isRootVirtualToken(IBinder token) {
        return sStack.isRootVirtualToken(token);
    }

    static boolean isTopVirtualToken(IBinder token) {
        return sStack.isTopVirtualToken(token);
    }

    static String callingPackageForToken(IBinder token) {
        return sStack.callingPackageForToken(token);
    }

    static ComponentName callingActivityForToken(IBinder token) {
        return sStack.callingActivityForToken(token);
    }

    static ComponentName activityClassForToken(IBinder token) {
        return sStack.activityClassForToken(token);
    }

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
                SandboxPackageStore.parsedManifest(), sHosts.isInitialVrMode());
        Runnable pendingLaunch = makePendingLaunch(new Intent(intent), resultTo, resultWho, reqCode);
        SandboxHostCoordinator.LaunchRoute route = sHosts.routeLaunch(wantVr, pendingLaunch);
        if (route.action == SandboxHostCoordinator.LaunchRoute.QUEUED) {
            return 0;
        }
        if (route.action == SandboxHostCoordinator.LaunchRoute.SWITCH_NEEDED) {
            Log.i(TAG, "Route guest Activity " + info.name + " -> " + (wantVr ? "VR" : "2D")
                    + " (hostVr=" + (route.host != null && route.host.isVrMode()) + ")");
            return sHosts.openHostWindow(route.host, wantVr, intent, pendingLaunch);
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
                    if (sHosts.isIdle()) finishAllHostsIfIdle();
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
                sStack.planReuseOrClear(info.name, singleTop, singleTask, clearTop, reorderToFront);
        if (plan.pauseTop != null) {
            pauseQuietly(plan.pauseTop, "Pause top failed during reorderToFront");
        }
        destroyEntries(plan.toDestroy, "ClearTop destroy failed");
        if (!plan.toDestroy.isEmpty()) {
            sHosts.finishEmptyInactiveHosts();
        }
        if (plan.reuseTarget == null) return false;
        if (sStack.markResumedIfPaused(plan.reuseTarget.token)) {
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
        SandboxHostCoordinator.PushResult push = sHosts.pushIfHostActive(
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
            sStack.removeByToken(token);
            return -1;
        }
    }

    static void resumeTopIfPaused() {
        SandboxActivityStack.Entry nextTop = sStack.top();
        if (nextTop == null) return;
        sHosts.restoreHostForToken(nextTop.token);
        if (!sStack.markTopResumedIfPaused(nextTop.token)) return;
        try {
            SandboxTransactions.dispatchResumeTransaction(nextTop.token);
            Log.i(TAG, "Resumed guest Activity: " + nextTop.className);
        } catch (Throwable t) {
            Log.w(TAG, "Resume failed for " + nextTop.className + ": " + t.getMessage());
        }
    }

    static boolean finishAffinityFromBinder(IBinder token) {
        List<SandboxActivityStack.Entry> victims = sStack.removeAffinity(token);
        if (victims == null) return false;
        destroyEntries(victims, "finishAffinity destroy failed");
        if (sHosts.handleEmptyStackAfterRemoval()) {
            return true;
        }
        resumeTopIfPaused();
        sHosts.finishEmptyInactiveHosts();
        return true;
    }

    static boolean finishSubActivityFromBinder(IBinder callerToken, String resultWho, int reqCode) {
        List<SandboxActivityStack.Entry> victims = sStack.removeSubActivities(callerToken, resultWho, reqCode);
        if (victims == null) return false;
        destroyEntries(victims, "finishSubActivity destroy failed");
        resumeTopIfPaused();
        sHosts.finishEmptyInactiveHosts();
        return true;
    }

    static boolean finishFromBinder(final IBinder token, final int resultCode, final Intent data) {
        if (sStack.find(token) == null) return false;
        final Intent copy = data != null ? new Intent(data) : null;
        if (sHosts.deferFinishIfSwitching(new Runnable() {
            @Override public void run() { finishFromBinder(token, resultCode, copy); }
        })) {
            SandboxActivityStack.Entry pending = sStack.find(token);
            Log.i(TAG, "Deferring guest Activity finish during pending host switch: "
                    + (pending != null ? pending.className : token));
            return true;
        }
        // Snapshot caller metadata and mark FINISHED once (mirrors FUN_00258878).
        SandboxActivityStack.FinishInfo fi = sStack.beginFinish(token);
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
        if (!sStack.removeByToken(token)) return false;
        if (!sHosts.handleEmptyStackAfterRemoval()) {
            sHosts.finishEmptyInactiveHosts();
        }
        return true;
    }

    static boolean onBackPressedFromBinder(IBinder token, IBinder callback) {
        if (!isVirtualToken(token)) return false;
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

    static boolean onStoppedFromBinder(IBinder token) {
        return sStack.markStopped(token);
    }

    static int requestPermissionsFromBinder(String[] perms, IBinder resultTo,
                                            String resultWho, int reqCode) {
        return SandboxPermissions.requestFromBinder(perms, resultTo, resultWho, reqCode);
    }

    static void onHostRequestPermissionsResult(int requestCode, String[] perms, int[] grants) {
        SandboxPermissions.onHostResult(requestCode, perms, grants);
    }

    static void onHostActivityResult(int requestCode, int resultCode, Intent data) {
        SandboxActivityStack.Entry top = sStack.top();
        if (top != null) {
            try {
                SandboxTransactions.dispatchActivityResult(top.token, null, requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
    }

    static void onHostPause() {
        SandboxActivityStack.Entry top = sStack.markTopPaused();
        if (top != null) {
            pauseQuietly(top, "dispatchPauseTransaction failed");
        }
    }

    static void onHostResume() {
        SandboxActivityStack.Entry top = sStack.markTopResumedIfPaused();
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

    private static void destroyEntries(List<SandboxActivityStack.Entry> entries, String prefix) {
        for (SandboxActivityStack.Entry entry : entries) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(entry.token, true);
            } catch (Throwable t) {
                Log.w(TAG, prefix + " for " + entry.className + ": " + t.getMessage());
            }
        }
    }
}
