// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import java.util.ArrayList;
import java.util.List;
import java.util.WeakHashMap;

/**
 * Virtual Activity stack & ClientTransaction dispatcher ported from sanbuff-cpp
 * (vdesk_lifecycle_launch.c, vdesk_lifecycle_state.c). Launches real guest
 * Activities under their own LoadedApk while attaching their windows to
 * StubActivity's real PICO VR WindowToken via sandbox_window_session.c.
 */
final class SandboxLifecycle {
    private static final String TAG = "XRdroid";

    private static final class Entry {
        final IBinder token;
        final String className;
        final String taskAffinity;
        IBinder callerToken;
        String resultWho;
        int requestCode;
        boolean paused;

        Entry(IBinder token, String className, String taskAffinity,
              IBinder callerToken, String resultWho, int reqCode) {
            this.token = token;
            this.className = className;
            this.taskAffinity = taskAffinity != null ? taskAffinity : "";
            this.callerToken = callerToken;
            this.resultWho = resultWho;
            this.requestCode = reqCode;
        }
    }

    private static final class PendingHostSwitch {
        final boolean targetVr;
        final List<Runnable> launches = new ArrayList<>();
        boolean resumePlayback;
        final List<Runnable> finishes = new ArrayList<>();

        PendingHostSwitch(boolean targetVr) {
            this.targetVr = targetVr;
        }
    }

    private static final List<Entry> sStack = new ArrayList<>();
    // Keep the original window association for late Binder calls during teardown.
    private static final WeakHashMap<IBinder, IBinder> sKnownTokens = new WeakHashMap<>();
    private static boolean sInitialVrMode = true;
    private static Context sAppCtx;
    private static IBinder sHostToken;
    private static volatile StubActivity sHost;
    private static StubActivity sVrHost;
    private static IBinder sVrToken;
    private static StubActivity sPanelHost;
    private static IBinder sPanelToken;
    private static PendingHostSwitch sPendingHost;
    private static final String OPEN_VR = "com.xrdroid.venture.action.OPEN_GUEST_VR";
    private static final String OPEN_PANEL = "com.xrdroid.venture.action.OPEN_GUEST_PANEL";

    private SandboxLifecycle() {}

    private static void rememberHostLocked(StubActivity host, IBinder token, boolean overwriteNullToken) {
        if (host == null) return;
        if (sAppCtx == null) {
            try {
                sAppCtx = host.getApplicationContext();
            } catch (Throwable ignored) {
            }
        }
        if (host.isVrMode()) {
            sVrHost = host;
            if (overwriteNullToken || token != null) sVrToken = token;
        } else {
            sPanelHost = host;
            if (overwriteNullToken || token != null) sPanelToken = token;
        }
    }

    private static void updateNativeHostToken(IBinder hostToken) {
        if (hostToken == null) return;
        try {
            SandboxBinderBridge.updateHostToken(hostToken);
        } catch (Throwable ignored) {
            // Unit tests may exercise SandboxLifecycle without loading native libs.
        }
    }

    static synchronized void setInitialVrMode(boolean vrMode) {
        sInitialVrMode = vrMode;
    }

    static void onHostCreated(StubActivity host) {
        if (host == null) return;
        IBinder token = SandboxGuestBinder.readActivityToken(host);
        synchronized (SandboxLifecycle.class) {
            rememberHostLocked(host, token, false);
        }
    }

    static void attachHost(StubActivity host, IBinder hostToken) {
        synchronized (SandboxLifecycle.class) {
            sHost = host;
            sHostToken = hostToken;
            rememberHostLocked(host, hostToken, true);
        }
        updateNativeHostToken(hostToken);
    }

    static synchronized IBinder hostTokenFor(IBinder token) {
        return sKnownTokens.get(token);
    }

    static boolean needsVrWindow(String pkg, String activity, ManifestXml.ParsedManifest manifest) {
        if (activity == null || isExplicitPanelWindow(pkg, activity, manifest)) return false;
        if (GuestQuirks.forcesVrWindow(pkg, activity)) return true;
        if (manifest == null) return false;
        for (ManifestXml.ActivityEntry entry : manifest.activities) {
            boolean matches = activity.equals(entry.name)
                    || (entry.alias && activity.equals(entry.targetActivity));
            if (!matches || isPanelEntry(entry, manifest)) continue;
            if (entry.hasVrMeta || ManifestXml.hasVrCategory(entry.allCategories)) return true;
        }
        return false;
    }

    private static boolean isPanelEntry(ManifestXml.ActivityEntry entry, ManifestXml.ParsedManifest manifest) {
        if (entry.allCategories.contains("com.oculus.intent.category.2D")) return true;
        // Unity GameActivity can declare window dimensions even on a VR-only launcher.
        // A VR alias alone must not override a separate panel's layout.
        return entry.hasLayout && !("vr_only".equalsIgnoreCase(manifest.vrApplicationMode)
                && ManifestXml.hasVrCategory(entry.allCategories));
    }

    private static boolean isExplicitPanelWindow(String pkg, String activity,
                                                 ManifestXml.ParsedManifest manifest) {
        if (manifest == null || activity == null) return false;
        for (ManifestXml.ActivityEntry entry : manifest.activities) {
            if (!activity.equals(entry.name)) continue;
            return isPanelEntry(entry, manifest);
        }
        return false;
    }

    static boolean needsVrHost(String pkg, String activity,
                               ManifestXml.ParsedManifest manifest, boolean initialVrMode) {
        if (!initialVrMode) {
            return needsVrWindow(pkg, activity, manifest);
        }
        return !isExplicitPanelWindow(pkg, activity, manifest);
    }

    private static Intent buildHostIntent(Context ctx, boolean targetVr, boolean reorderToFront) {
        Intent intent = new Intent(targetVr ? OPEN_VR : OPEN_PANEL)
                .setComponent(new ComponentName(ctx.getPackageName(),
                        targetVr ? StubActivity.class.getName() : StubActivity2D.class.getName()));
        if (targetVr) {
            intent.addCategory("org.khronos.openxr.intent.category.IMMERSIVE_HMD")
                    .addCategory("com.picovr.intent.category.VR");
        }
        int flags = Intent.FLAG_ACTIVITY_NEW_TASK;
        if (reorderToFront) flags |= Intent.FLAG_ACTIVITY_REORDER_TO_FRONT;
        intent.addFlags(flags);
        return intent;
    }

    private static boolean hasEntriesForTokenLocked(IBinder hostToken) {
        if (hostToken == null) return false;
        for (Entry e : sStack) {
            if (sKnownTokens.get(e.token) == hostToken) return true;
        }
        return false;
    }

    private static Runnable makePendingLaunch(final Intent play, final IBinder caller,
                                              final String who, final int code) {
        return new Runnable() {
            @Override public void run() {
                if (launchFromBinder(play, caller, who, code) < 0) {
                    boolean idle;
                    synchronized (SandboxLifecycle.class) {
                        idle = sStack.isEmpty() && sPendingHost == null;
                    }
                    if (idle) finishAllHostsIfIdle();
                    else resumeTopIfPaused();
                }
            }
        };
    }

    private static int openHostWindow(final StubActivity fromHost, final boolean targetVr,
                                      Intent intent, IBinder caller, String who, int code) {
        // Keep the guest Intent (extras, result routing) in-process; only the
        // empty container Intent crosses AMS.
        final Intent play = new Intent(intent);
        final Runnable launch = makePendingLaunch(play, caller, who, code);
        final PendingHostSwitch pending = new PendingHostSwitch(targetVr);
        pending.resumePlayback = GuestQuirks.hasVideoAudio(fromHost);
        Log.i(TAG, "Host switch resumePlayback=" + pending.resumePlayback);
        pending.launches.add(launch);
        final Context fallbackCtx;
        synchronized (SandboxLifecycle.class) {
            if (sPendingHost != null) {
                pending.finishes.addAll(sPendingHost.finishes);
            }
            sPendingHost = pending;
            if (fromHost != null && !fromHost.isFinishing() && !fromHost.isDestroyed()) {
                fallbackCtx = fromHost;
            } else if (sVrHost != null && !sVrHost.isFinishing() && !sVrHost.isDestroyed()) {
                fallbackCtx = sVrHost;
            } else if (sPanelHost != null && !sPanelHost.isFinishing() && !sPanelHost.isDestroyed()) {
                fallbackCtx = sPanelHost;
            } else {
                fallbackCtx = sAppCtx;
            }
        }
        Log.i(TAG, "Scheduling host switch -> " + (targetVr ? "VR(StubActivity)" : "2D(StubActivity2D)")
                + " for " + play.getComponent());
        final Handler main = new Handler(Looper.getMainLooper());
        main.post(new Runnable() {
            @Override public void run() {
                final Context launcher;
                synchronized (SandboxLifecycle.class) {
                    if (sPendingHost != pending) return;
                    launcher = fallbackCtx != null ? fallbackCtx : sAppCtx;
                }
                if (launcher == null) {
                    cancelHostSwitch(pending);
                    return;
                }
                try {
                    launcher.startActivity(buildHostIntent(launcher, targetVr, !targetVr));
                    main.postDelayed(new Runnable() {
                        @Override public void run() { cancelHostSwitch(pending); }
                    }, 15000);
                } catch (RuntimeException e) {
                    Log.e(TAG, "Cannot open " + (targetVr ? "VR" : "2D") + " host window", e);
                    cancelHostSwitch(pending);
                }
            }
        });
        return 0;
    }

    private static void cancelHostSwitch(PendingHostSwitch pending) {
        synchronized (SandboxLifecycle.class) {
            if (sPendingHost != pending) return;
            sPendingHost = null;
        }
        for (Runnable fin : pending.finishes) {
            fin.run();
        }
        boolean idle;
        synchronized (SandboxLifecycle.class) {
            idle = sStack.isEmpty();
        }
        Log.w(TAG, "Host switch cancelled (targetVr=" + pending.targetVr + ", idle=" + idle + ")");
        if (idle) finishAllHostsIfIdle();
        else resumeTopIfPaused();
    }

    static boolean isHostTransition(Intent intent) {
        if (intent == null) return false;
        String action = intent.getAction();
        return OPEN_VR.equals(action) || OPEN_PANEL.equals(action);
    }

    static void onHostResumed(StubActivity host) {
        if (host == null) return;
        IBinder token = SandboxGuestBinder.readActivityToken(host);
        PendingHostSwitch pending = null;
        StubActivity prevHost = null;
        IBinder prevToken = null;
        boolean switchMatched = false;
        boolean callResume = false;
        boolean updatedActiveToken = false;
        synchronized (SandboxLifecycle.class) {
            rememberHostLocked(host, token, false);
            if (sPendingHost != null && sPendingHost.targetVr == host.isVrMode()) {
                pending = sPendingHost;
                sPendingHost = null;
                prevHost = sHost;
                prevToken = sHostToken;
                sHost = host;
                sHostToken = token;
                switchMatched = true;
                updatedActiveToken = (token != null);
            } else if (sHost == host) {
                if (token != null && sHostToken != token) {
                    sHostToken = token;
                    updatedActiveToken = true;
                }
                callResume = true;
            } else if (sHost == null || sHost.isFinishing() || sHost.isDestroyed()
                    || (!sStack.isEmpty() && token != null
                        && sKnownTokens.get(sStack.get(sStack.size() - 1).token) == token)) {
                sHost = host;
                sHostToken = token;
                updatedActiveToken = (token != null);
                callResume = true;
            }
        }
        if (updatedActiveToken) {
            updateNativeHostToken(token);
        }
        if (switchMatched) {
            Log.i(TAG, "Host switch resumed -> " + (host.isVrMode() ? "VR(StubActivity)" : "2D(StubActivity2D)"));
            for (Runnable launch : pending.launches) {
                launch.run();
            }
            for (Runnable fin : pending.finishes) {
                fin.run();
            }
            boolean finishPrev;
            boolean idle;
            synchronized (SandboxLifecycle.class) {
                finishPrev = prevHost != null && prevHost != host
                        && !prevHost.isFinishing() && !prevHost.isDestroyed()
                        && !hasEntriesForTokenLocked(prevToken);
                idle = sStack.isEmpty() && sPendingHost == null;
            }
            if (finishPrev) {
                StubActivity.finishActivity(prevHost);
            }
            if (idle) {
                finishAllHostsIfIdle();
            } else if (pending.resumePlayback && prevHost != null && prevHost.isVrMode() != host.isVrMode()) {
                GuestQuirks.resumeMedia(host);
            }
            return;
        }
        if (callResume) {
            onHostResume();
        }
    }

    static StubActivity activeHost() {
        return sHost;
    }

    static boolean activeHost(StubActivity host) {
        return sHost == host;
    }

    static synchronized IBinder topVirtualToken() {
        return sStack.isEmpty() ? null : sStack.get(sStack.size() - 1).token;
    }

    static boolean onHostDestroyed(StubActivity host) {
        List<Entry> removed = new ArrayList<>();
        boolean keepAlive;
        boolean shouldResume = false;
        IBinder newHostToken = null;
        synchronized (SandboxLifecycle.class) {
            IBinder myToken = SandboxGuestBinder.readActivityToken(host);
            if (host.isVrMode()) {
                if (myToken == null) myToken = sVrToken;
                if (sVrHost == host) {
                    sVrHost = null;
                    sVrToken = null;
                }
            } else {
                if (myToken == null) myToken = sPanelToken;
                if (sPanelHost == host) {
                    sPanelHost = null;
                    sPanelToken = null;
                }
            }
            if (myToken != null) {
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sKnownTokens.get(sStack.get(i).token) == myToken) {
                        removed.add(sStack.remove(i));
                    }
                }
            }
            StubActivity other = host.isVrMode() ? sPanelHost : sVrHost;
            IBinder otherToken = host.isVrMode() ? sPanelToken : sVrToken;
            StubActivity survivor = (other != null && !other.isDestroyed()) ? other : null;
            keepAlive = (survivor != null) || (sPendingHost != null);
            if (keepAlive) {
                if (sHost == host) {
                    sHost = survivor;
                    sHostToken = survivor != null ? otherToken : null;
                    newHostToken = sHostToken;
                }
                shouldResume = (survivor != null && !sStack.isEmpty());
            } else {
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    removed.add(sStack.remove(i));
                }
                sHost = null;
                sHostToken = null;
                sPendingHost = null;
            }
        }
        if (newHostToken != null) {
            updateNativeHostToken(newHostToken);
        }
        for (Entry entry : removed) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(entry.token, true);
            } catch (Throwable e) {
                Log.w(TAG, "Destroy child on host teardown failed", e);
            }
        }
        if (keepAlive && shouldResume) {
            resumeTopIfPaused();
        } else if (!keepAlive) {
            Log.i(TAG, "Last host destroyed; exiting guest sandbox");
        } else {
            Log.i(TAG, "Host destroyed during transition/switch; keeping sandbox alive");
        }
        return !keepAlive;
    }

    static void finishAllHostsIfIdle() {
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                StubActivity vr;
                StubActivity panel;
                synchronized (SandboxLifecycle.class) {
                    if (!sStack.isEmpty() || sPendingHost != null) return;
                    vr = sVrHost;
                    panel = sPanelHost;
                }
                if (vr != null) StubActivity.finishActivity(vr);
                if (panel != null && panel != vr) StubActivity.finishActivity(panel);
            }
        });
    }

    static synchronized boolean isIdleForTest() {
        return sStack.isEmpty() && sPendingHost == null;
    }

    static synchronized void beginPendingSwitchForTest(boolean targetVr) {
        sPendingHost = new PendingHostSwitch(targetVr);
    }

    static synchronized void clearStateForTest() {
        sStack.clear();
        sKnownTokens.clear();
        sInitialVrMode = true;
        sAppCtx = null;
        sHost = null;
        sHostToken = null;
        sVrHost = null;
        sVrToken = null;
        sPanelHost = null;
        sPanelToken = null;
        sPendingHost = null;
    }

    static synchronized boolean isVirtualToken(IBinder token) {
        return token != null && sKnownTokens.containsKey(token);
    }

    static synchronized boolean isRootVirtualToken(IBinder token) {
        return token != null && !sStack.isEmpty() && sStack.get(0).token == token;
    }

    static synchronized boolean isTopVirtualToken(IBinder token) {
        return token != null && !sStack.isEmpty() && sStack.get(sStack.size() - 1).token == token;
    }

    static synchronized String callingPackageForToken(IBinder token) {
        Entry e = findEntry(token);
        if (e == null || e.callerToken == null || e.requestCode < 0) return null;
        return SandboxPackageStore.guestPackage();
    }

    static synchronized ComponentName callingActivityForToken(IBinder token) {
        Entry e = findEntry(token);
        if (e == null || e.callerToken == null || e.requestCode < 0) return null;
        Entry caller = findEntry(e.callerToken);
        String pkg = SandboxPackageStore.guestPackage();
        if (caller == null || pkg == null) return null;
        return new ComponentName(pkg, caller.className);
    }

    static synchronized ComponentName activityClassForToken(IBinder token) {
        Entry e = findEntry(token);
        String pkg = SandboxPackageStore.guestPackage();
        if (e == null || pkg == null) return null;
        return new ComponentName(pkg, e.className);
    }

    static boolean finishAffinityFromBinder(IBinder token) {
        List<Entry> victims = new ArrayList<>();
        synchronized (SandboxLifecycle.class) {
            int idx = -1;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                if (sStack.get(i).token == token) {
                    idx = i;
                    break;
                }
            }
            if (idx < 0) return false;
            String aff = sStack.get(idx).taskAffinity;
            for (int i = idx; i >= 0; --i) {
                Entry e = sStack.get(i);
                if (!aff.equals(e.taskAffinity)) break;
                victims.add(sStack.remove(i));
            }
        }
        for (Entry victim : victims) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(victim.token, true);
            } catch (Throwable t) {
                Log.w(TAG, "finishAffinity destroy failed for " + victim.className + ": " + t.getMessage());
            }
        }
        if (handleEmptyStackAfterRemoval()) {
            return true;
        }
        resumeTopIfPaused();
        finishEmptyInactiveHosts();
        return true;
    }

    private static void finishEmptyInactiveHosts() {
        final StubActivity inactive;
        synchronized (SandboxLifecycle.class) {
            if (sPendingHost != null || sStack.isEmpty() || sHost == null) return;
            inactive = sHost.isVrMode() ? sPanelHost : sVrHost;
            if (!isEmptyInactiveHost(inactive)) return;
        }
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                synchronized (SandboxLifecycle.class) {
                    if (!isEmptyInactiveHost(inactive)) return;
                }
                StubActivity.finishActivity(inactive);
            }
        });
    }

    // Recheck after posting in case the window was reused for a new launch.
    private static boolean isEmptyInactiveHost(StubActivity host) {
        if (host == null || host == sHost || sPendingHost != null
                || host.isFinishing() || host.isDestroyed()) return false;
        return host.isVrMode() ? host == sVrHost && !hasEntriesForTokenLocked(sVrToken)
                               : host == sPanelHost && !hasEntriesForTokenLocked(sPanelToken);
    }

    private static boolean handleEmptyStackAfterRemoval() {
        boolean shouldShutdown;
        boolean emptyPending;
        synchronized (SandboxLifecycle.class) {
            if (!sStack.isEmpty()) return false;
            emptyPending = sPendingHost != null;
            shouldShutdown = sPendingHost == null;
        }
        if (shouldShutdown) {
            finishAllHostsIfIdle();
        } else if (emptyPending) {
            Log.i(TAG, "Guest stack empty during pending host switch; keeping sandbox alive");
        }
        return true;
    }

    private static void resumeTopIfPaused() {
        Entry nextTop;
        StubActivity restoreHost = null;
        IBinder restoreToken = null;
        StubActivity oldHostToFinish = null;
        boolean bringToFront = false;
        synchronized (SandboxLifecycle.class) {
            nextTop = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (nextTop == null) return;
            IBinder topHostToken = sKnownTokens.get(nextTop.token);
            if (topHostToken != null && topHostToken != sHostToken) {
                if (topHostToken == sPanelToken && sPanelHost != null && !sPanelHost.isDestroyed()) {
                    restoreHost = sPanelHost;
                    restoreToken = sPanelToken;
                } else if (topHostToken == sVrToken && sVrHost != null && !sVrHost.isDestroyed()) {
                    restoreHost = sVrHost;
                    restoreToken = sVrToken;
                }
                if (restoreHost != null) {
                    if (sHost != null && sHost != restoreHost
                            && !sHost.isFinishing() && !sHost.isDestroyed()
                            && !hasEntriesForTokenLocked(sHostToken)) {
                        oldHostToFinish = sHost;
                    }
                    sHost = restoreHost;
                    sHostToken = restoreToken;
                    bringToFront = true;
                }
            }
        }
        if (restoreHost != null) {
            updateNativeHostToken(restoreToken);
            Log.i(TAG, "Restored host -> " + (restoreHost.isVrMode() ? "VR(StubActivity)" : "2D(StubActivity2D)"));
            if (oldHostToFinish != null) {
                StubActivity.finishActivity(oldHostToFinish);
            }
            if (bringToFront) {
                final StubActivity target = restoreHost;
                new Handler(Looper.getMainLooper()).post(new Runnable() {
                    @Override public void run() {
                        if (target.isFinishing() || target.isDestroyed()) return;
                        try {
                            target.startActivity(buildHostIntent(target, target.isVrMode(), true));
                        } catch (RuntimeException e) {
                            Log.w(TAG, "Bring restored host to front failed: " + e.getMessage());
                        }
                    }
                });
            }
        }
        synchronized (SandboxLifecycle.class) {
            if (!nextTop.paused || !isTopVirtualToken(nextTop.token)) return;
            nextTop.paused = false;
        }
        try {
            SandboxTransactions.dispatchResumeTransaction(nextTop.token);
            Log.i(TAG, "Resumed guest Activity: " + nextTop.className);
        } catch (Throwable t) {
            Log.w(TAG, "Resume failed for " + nextTop.className + ": " + t.getMessage());
        }
    }

    private static synchronized Entry findEntry(IBinder token) {
        for (Entry e : sStack) {
            if (e.token == token) return e;
        }
        return null;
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
        ActivityInfo info = null;
        ComponentName cn = intent.getComponent();
        if (cn != null) {
            info = SandboxPackageStore.findActivityInfo(cn.getClassName());
        } else {
            android.content.pm.ResolveInfo ri = SandboxPackageStore.resolveIntent(intent);
            if (ri != null) {
                info = ri.activityInfo;
                if (info != null) intent.setComponent(new ComponentName(info.packageName, info.name));
            }
        }
        if (info == null) {
            Log.w(TAG, "SandboxLifecycle cannot resolve activity for " + intent);
            return -1;
        }
        StubActivity host;
        boolean switchHost = false;
        boolean wantVr;
        synchronized (SandboxLifecycle.class) {
            wantVr = needsVrHost(info.packageName, info.name,
                    SandboxPackageStore.parsedManifest(), sInitialVrMode);
            host = sHost;
            if (sPendingHost != null) {
                if (sPendingHost.targetVr == wantVr) {
                    sPendingHost.launches.add(makePendingLaunch(
                            new Intent(intent), resultTo, resultWho, reqCode));
                    return 0;
                }
                switchHost = true;
            } else if (host == null || host.isVrMode() != wantVr
                    || host.isFinishing() || host.isDestroyed()) {
                switchHost = true;
            }
        }
        if (switchHost) {
            Log.i(TAG, "Route guest Activity " + info.name + " -> " + (wantVr ? "VR" : "2D")
                    + " (hostVr=" + (host != null && host.isVrMode()) + ")");
            return openHostWindow(host, wantVr, intent, resultTo, resultWho, reqCode);
        }
        if (!info.name.equals(SandboxPackageStore.primaryActivity())) {
            Log.i(TAG, "Route guest Activity " + info.name + " -> " + (wantVr ? "VR" : "2D")
                    + " (hostVr=" + (host != null && host.isVrMode()) + ")");
        }
        int flags = intent.getFlags();
        int mode = info.launchMode;
        boolean singleTop = (mode == ActivityInfo.LAUNCH_SINGLE_TOP)
                || (flags & Intent.FLAG_ACTIVITY_SINGLE_TOP) != 0;
        boolean singleTask = (mode == ActivityInfo.LAUNCH_SINGLE_TASK)
                || (mode == ActivityInfo.LAUNCH_SINGLE_INSTANCE)
                || (mode == 4); // ActivityInfo.LAUNCH_SINGLE_INSTANCE_PER_TASK
        boolean clearTop = singleTask || (flags & Intent.FLAG_ACTIVITY_CLEAR_TOP) != 0;
        boolean reorderToFront = !clearTop && (flags & Intent.FLAG_ACTIVITY_REORDER_TO_FRONT) != 0;

        List<Entry> toDestroy = new ArrayList<>();
        Entry reuseTarget = null;
        Entry pauseTop = null;
        synchronized (SandboxLifecycle.class) {
            if (!sStack.isEmpty() && sStack.get(sStack.size() - 1).className.equals(info.name)
                    && (singleTop || singleTask)) {
                reuseTarget = sStack.get(sStack.size() - 1);
            } else if (clearTop) {
                int hit = -1;
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).className.equals(info.name)) {
                        hit = i;
                        break;
                    }
                }
                if (hit >= 0) {
                    for (int i = sStack.size() - 1; i > hit; --i) {
                        toDestroy.add(sStack.remove(i));
                    }
                    if (singleTask || singleTop) {
                        reuseTarget = sStack.get(hit);
                    } else {
                        toDestroy.add(sStack.remove(hit));
                    }
                }
            } else if (reorderToFront) {
                int hit = -1;
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).className.equals(info.name)) {
                        hit = i;
                        break;
                    }
                }
                if (hit >= 0) {
                    reuseTarget = sStack.get(hit);
                    if (hit < sStack.size() - 1) {
                        pauseTop = sStack.get(sStack.size() - 1);
                        sStack.remove(hit);
                        sStack.add(reuseTarget);
                    }
                }
            }
        }
        boolean needPauseTop = false;
        synchronized (SandboxLifecycle.class) {
            if (pauseTop != null && !pauseTop.paused) {
                pauseTop.paused = true;
                needPauseTop = true;
            }
        }
        if (needPauseTop) {
            try {
                SandboxTransactions.dispatchPauseTransaction(pauseTop.token);
            } catch (Throwable t) {
                Log.w(TAG, "Pause top failed during reorderToFront for " + pauseTop.className + ": " + t.getMessage());
            }
        }
        for (Entry victim : toDestroy) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(victim.token, true);
            } catch (Throwable t) {
                Log.w(TAG, "ClearTop destroy failed for " + victim.className + ": " + t.getMessage());
            }
        }
        if (!toDestroy.isEmpty()) {
            finishEmptyInactiveHosts();
        }
        if (reuseTarget != null) {
            boolean needResumeReused = false;
            synchronized (SandboxLifecycle.class) {
                if (reuseTarget.paused) {
                    reuseTarget.paused = false;
                    needResumeReused = true;
                }
            }
            if (needResumeReused) {
                try {
                    SandboxTransactions.dispatchResumeTransaction(reuseTarget.token);
                } catch (Throwable t) {
                    Log.w(TAG, "Resume reused failed for " + reuseTarget.className + ": " + t.getMessage());
                }
            }
            SandboxTransactions.dispatchNewIntent(reuseTarget.token, new Intent(intent));
            Log.i(TAG, "Reused guest Activity instance: " + reuseTarget.className);
            return 0;
        }

        IBinder vtoken = null;
        try {
            vtoken = SandboxBinderBridge.nativeNewVirtualToken();
        } catch (Throwable ignored) {
        }
        final IBinder token = vtoken != null ? vtoken : new Binder();
        String affinity = (info.taskAffinity != null && !info.taskAffinity.isEmpty())
                ? info.taskAffinity : info.packageName;
        boolean forwardResult = (flags & Intent.FLAG_ACTIVITY_FORWARD_RESULT) != 0;
        Entry prevTop;
        IBinder effCaller = resultTo;
        String effWho = resultWho;
        int effReq = reqCode;
        synchronized (SandboxLifecycle.class) {
            if (host != sHost) return -1;
            sKnownTokens.put(token, sHostToken);
            prevTop = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (forwardResult) {
                Entry src = null;
                if (resultTo != null) {
                    for (Entry e : sStack) {
                        if (e.token == resultTo) {
                            src = e;
                            break;
                        }
                    }
                } else {
                    src = prevTop;
                }
                if (src != null && src.callerToken != null && src.requestCode >= 0) {
                    effCaller = src.callerToken;
                    effWho = src.resultWho;
                    effReq = src.requestCode;
                    src.callerToken = null;
                    src.resultWho = null;
                    src.requestCode = -1;
                }
            }
            sStack.add(new Entry(token, info.name, affinity, effCaller, effWho, effReq));
            if (prevTop != null && !prevTop.paused) {
                prevTop.paused = true;
            } else {
                prevTop = null;
            }
        }
        if (prevTop != null) {
            try {
                SandboxTransactions.dispatchPauseTransaction(prevTop.token);
            } catch (Throwable t) {
                Log.w(TAG, "Pause caller failed before launching " + info.name + ": " + t.getMessage());
            }
        }
        try {
            SandboxTransactions.dispatchLaunchTransaction(host, token, intent, info);
            Log.i(TAG, "Launched guest Activity via ClientTransaction: " + info.name);
            return 0; // ActivityManager.START_SUCCESS
        } catch (Throwable t) {
            Log.e(TAG, "ClientTransaction launch failed for " + info.name, t);
            synchronized (SandboxLifecycle.class) {
                for (int i = sStack.size() - 1; i >= 0; --i) {
                    if (sStack.get(i).token == token) sStack.remove(i);
                }
            }
            return -1;
        }
    }

    static boolean finishSubActivityFromBinder(IBinder callerToken, String resultWho, int reqCode) {
        List<Entry> victims = new ArrayList<>();
        synchronized (SandboxLifecycle.class) {
            boolean callerExists = false;
            for (Entry e : sStack) {
                if (e.token == callerToken) {
                    callerExists = true;
                    break;
                }
            }
            if (!callerExists) return false;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                Entry e = sStack.get(i);
                boolean whoOk = (resultWho == null) ? (e.resultWho == null) : resultWho.equals(e.resultWho);
                if (e.callerToken == callerToken && e.requestCode == reqCode && whoOk) {
                    e.callerToken = null;
                    e.requestCode = -1;
                    victims.add(sStack.remove(i));
                }
            }
        }
        for (Entry victim : victims) {
            try {
                SandboxTransactions.dispatchDestroyTransaction(victim.token, true);
            } catch (Throwable t) {
                Log.w(TAG, "finishSubActivity destroy failed for " + victim.className + ": " + t.getMessage());
            }
        }
        resumeTopIfPaused();
        finishEmptyInactiveHosts();
        return true;
    }

    static boolean finishFromBinder(final IBinder token, final int resultCode, final Intent data) {
        Entry entry;
        synchronized (SandboxLifecycle.class) {
            entry = findEntry(token);
            if (entry == null) return false;
            if (sPendingHost != null) {
                final Intent copy = data != null ? new Intent(data) : null;
                sPendingHost.finishes.add(new Runnable() {
                    @Override public void run() {
                        finishFromBinder(token, resultCode, copy);
                    }
                });
                Log.i(TAG, "Deferring guest Activity finish during pending host switch: " + entry.className);
                return true;
            }
        }
        Log.i(TAG, "Finishing guest Activity: " + entry.className);
        try {
            SandboxTransactions.dispatchDestroyTransaction(token, true);
        } catch (Throwable t) {
            Log.w(TAG, "Destroy transaction failed: " + t.getMessage());
        }
        if (entry.callerToken != null && entry.requestCode >= 0) {
            try {
                SandboxTransactions.dispatchActivityResult(entry.callerToken, entry.resultWho,
                        entry.requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
        boolean handled = onDestroyedFromBinder(token);
        resumeTopIfPaused();
        return handled;
    }

    static boolean onDestroyedFromBinder(IBinder token) {
        synchronized (SandboxLifecycle.class) {
            boolean found = false;
            for (int i = sStack.size() - 1; i >= 0; --i) {
                if (sStack.get(i).token == token) {
                    sStack.remove(i);
                    found = true;
                    break;
                }
            }
            if (!found) return false;
        }
        if (!handleEmptyStackAfterRemoval()) {
            finishEmptyInactiveHosts();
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

    static synchronized boolean onStoppedFromBinder(IBinder token) {
        Entry e = findEntry(token);
        if (e == null) return false;
        e.paused = true;
        return true;
    }

    static int requestPermissionsFromBinder(String[] perms, IBinder resultTo,
                                            String resultWho, int reqCode) {
        return SandboxPermissions.requestFromBinder(perms, resultTo, resultWho, reqCode);
    }

    static void onHostRequestPermissionsResult(int requestCode, String[] perms, int[] grants) {
        SandboxPermissions.onHostResult(requestCode, perms, grants);
    }

    static void onHostActivityResult(int requestCode, int resultCode, Intent data) {
        Entry top;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
        }
        if (top != null) {
            try {
                SandboxTransactions.dispatchActivityResult(top.token, null, requestCode, resultCode, data);
            } catch (Throwable ignored) {
            }
        }
    }

    static void onHostPause() {
        Entry top;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (top != null) {
                top.paused = true;
            }
        }
        if (top != null) {
            try {
                SandboxTransactions.dispatchPauseTransaction(top.token);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchPauseTransaction failed: " + t.getMessage());
            }
        }
    }

    static void onHostResume() {
        Entry top;
        boolean shouldResume = false;
        synchronized (SandboxLifecycle.class) {
            top = sStack.isEmpty() ? null : sStack.get(sStack.size() - 1);
            if (top != null && top.paused) {
                top.paused = false;
                shouldResume = true;
            }
        }
        if (shouldResume) {
            try {
                SandboxTransactions.dispatchResumeTransaction(top.token);
                Log.i(TAG, "Resumed guest Activity: " + top.className);
            } catch (Throwable t) {
                Log.w(TAG, "dispatchResumeTransaction failed: " + t.getMessage());
            }
        }
    }
}
