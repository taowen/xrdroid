// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import java.util.ArrayList;
import java.util.List;

/**
 * Self-synchronized coordinator for the live VR (StubActivity) and 2D
 * (StubActivity2D) host windows and their dynamic switch state machine.
 *
 * Lock order invariant: {@link #LOCK} -> {@link SandboxActivityStack}'s private
 * lock (never reversed). All Android IPC, Activity starts/finishes, native token
 * updates, and Handler/Runnable callbacks execute outside {@link #LOCK}.
 */
final class SandboxHostCoordinator {
    private static final String TAG = "XRdroid";
    private static final long SWITCH_TIMEOUT_MS = 15000L;

    static final class LaunchRoute {
        static final int READY = 0;
        static final int QUEUED = 1;
        static final int SWITCH_NEEDED = 2;

        final int action;
        final StubActivity host;

        LaunchRoute(int action, StubActivity host) {
            this.action = action;
            this.host = host;
        }
    }

    static final class PushResult {
        final boolean accepted;
        final SandboxActivityStack.Entry prevTopToPause;

        PushResult(boolean accepted, SandboxActivityStack.Entry prevTopToPause) {
            this.accepted = accepted;
            this.prevTopToPause = prevTopToPause;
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

    private static final Object LOCK = new Object();
    private static boolean sInitialVrMode = true;
    private static Context sAppCtx;
    private static IBinder sActiveHostToken;
    private static volatile StubActivity sActiveHost;
    private static StubActivity sVrHost;
    private static IBinder sVrToken;
    private static StubActivity sPanelHost;
    private static IBinder sPanelToken;
    private static PendingHostSwitch sPendingSwitch;

    private SandboxHostCoordinator() {}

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

    static void updateNativeHostToken(IBinder hostToken) {
        if (hostToken == null) return;
        try {
            SandboxBinderBridge.updateHostToken(hostToken);
        } catch (Throwable ignored) {
            // Packaged tests may exercise SandboxHostCoordinator without loading native libs.
        }
    }

    static void setInitialVrMode(boolean vrMode) {
        synchronized (LOCK) {
            sInitialVrMode = vrMode;
        }
    }

    static boolean isInitialVrMode() {
        synchronized (LOCK) {
            return sInitialVrMode;
        }
    }

    static StubActivity activeHost() {
        return sActiveHost;
    }

    static boolean isActiveHost(StubActivity host) {
        return sActiveHost == host;
    }

    static boolean isIdle() {
        synchronized (LOCK) {
            return isIdleLocked();
        }
    }

    private static boolean isIdleLocked() {
        return SandboxActivityStack.isEmpty() && sPendingSwitch == null;
    }

    static void beginPendingSwitch(boolean targetVr) {
        synchronized (LOCK) {
            sPendingSwitch = new PendingHostSwitch(targetVr);
        }
    }

    static void clear() {
        synchronized (LOCK) {
            SandboxActivityStack.clear();
            sInitialVrMode = true;
            sAppCtx = null;
            sActiveHost = null;
            sActiveHostToken = null;
            sVrHost = null;
            sVrToken = null;
            sPanelHost = null;
            sPanelToken = null;
            sPendingSwitch = null;
        }
    }

    static void onHostCreated(StubActivity host) {
        if (host == null) return;
        IBinder token = SandboxGuestBinder.readActivityToken(host);
        synchronized (LOCK) {
            rememberHostLocked(host, token, false);
        }
    }

    static void attachHost(StubActivity host, IBinder hostToken) {
        synchronized (LOCK) {
            sActiveHost = host;
            sActiveHostToken = hostToken;
            rememberHostLocked(host, hostToken, true);
        }
        updateNativeHostToken(hostToken);
    }

    static LaunchRoute routeLaunch(boolean wantVr, Runnable pendingLaunch) {
        synchronized (LOCK) {
            if (sPendingSwitch != null && sPendingSwitch.targetVr == wantVr) {
                sPendingSwitch.launches.add(pendingLaunch);
                return new LaunchRoute(LaunchRoute.QUEUED, sActiveHost);
            }
            if (sPendingSwitch != null || sActiveHost == null || sActiveHost.isVrMode() != wantVr
                    || sActiveHost.isFinishing() || sActiveHost.isDestroyed()) {
                return new LaunchRoute(LaunchRoute.SWITCH_NEEDED, sActiveHost);
            }
            return new LaunchRoute(LaunchRoute.READY, sActiveHost);
        }
    }

    static PushResult pushIfHostActive(StubActivity expectedHost, IBinder token, ActivityInfo info,
                                       int flags, IBinder resultTo, String resultWho, int reqCode) {
        synchronized (LOCK) {
            if (expectedHost == null || sActiveHost != expectedHost
                    || expectedHost.isFinishing() || expectedHost.isDestroyed()) {
                return new PushResult(false, null);
            }
            SandboxActivityStack.Entry prev = SandboxActivityStack.pushNew(
                    token, sActiveHostToken, info, flags, resultTo, resultWho, reqCode);
            return new PushResult(true, prev);
        }
    }

    static boolean deferFinishIfSwitching(Runnable finishTask) {
        synchronized (LOCK) {
            if (sPendingSwitch == null) return false;
            sPendingSwitch.finishes.add(finishTask);
            return true;
        }
    }

    static int openHostWindow(final StubActivity fromHost, final boolean targetVr,
                              Intent intent, Runnable launch) {
        final Intent play = new Intent(intent);
        final PendingHostSwitch pending = new PendingHostSwitch(targetVr);
        pending.resumePlayback = GuestQuirks.hasVideoAudio(fromHost);
        Log.i(TAG, "Host switch resumePlayback=" + pending.resumePlayback);
        pending.launches.add(launch);
        final Context fallbackCtx;
        synchronized (LOCK) {
            if (sPendingSwitch != null) {
                pending.finishes.addAll(sPendingSwitch.finishes);
            }
            sPendingSwitch = pending;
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
                synchronized (LOCK) {
                    if (sPendingSwitch != pending) return;
                    launcher = fallbackCtx != null ? fallbackCtx : sAppCtx;
                }
                if (launcher == null) {
                    cancelHostSwitch(pending);
                    return;
                }
                try {
                    launcher.startActivity(SandboxHostPolicy.buildHostIntent(launcher, targetVr, !targetVr));
                    main.postDelayed(new Runnable() {
                        @Override public void run() { cancelHostSwitch(pending); }
                    }, SWITCH_TIMEOUT_MS);
                } catch (RuntimeException e) {
                    Log.e(TAG, "Cannot open " + (targetVr ? "VR" : "2D") + " host window", e);
                    cancelHostSwitch(pending);
                }
            }
        });
        return 0;
    }

    private static void cancelHostSwitch(PendingHostSwitch pending) {
        synchronized (LOCK) {
            if (sPendingSwitch != pending) return;
            sPendingSwitch = null;
        }
        for (Runnable fin : pending.finishes) {
            fin.run();
        }
        boolean idle = SandboxActivityStack.isEmpty();
        Log.w(TAG, "Host switch cancelled (targetVr=" + pending.targetVr + ", idle=" + idle + ")");
        if (idle) finishAllHostsIfIdle();
        else SandboxLifecycle.resumeTopIfPaused();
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
        synchronized (LOCK) {
            rememberHostLocked(host, token, false);
            if (sPendingSwitch != null && sPendingSwitch.targetVr == host.isVrMode()) {
                pending = sPendingSwitch;
                sPendingSwitch = null;
                prevHost = sActiveHost;
                prevToken = sActiveHostToken;
                sActiveHost = host;
                sActiveHostToken = token;
                switchMatched = true;
                updatedActiveToken = (token != null);
            } else if (sActiveHost == host) {
                if (token != null && sActiveHostToken != token) {
                    sActiveHostToken = token;
                    updatedActiveToken = true;
                }
                callResume = true;
            } else if (sActiveHost == null || sActiveHost.isFinishing() || sActiveHost.isDestroyed()
                    || (!SandboxActivityStack.isEmpty() && token != null
                        && SandboxActivityStack.hostTokenFor(SandboxActivityStack.topToken()) == token)) {
                sActiveHost = host;
                sActiveHostToken = token;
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
            synchronized (LOCK) {
                finishPrev = prevHost != null && prevHost != host
                        && !prevHost.isFinishing() && !prevHost.isDestroyed()
                        && !SandboxActivityStack.hasEntriesForHostToken(prevToken);
                idle = isIdleLocked();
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
            SandboxLifecycle.onHostResume();
        }
    }

    static boolean onHostDestroyed(StubActivity host) {
        List<SandboxActivityStack.Entry> removed = new ArrayList<>();
        boolean keepAlive;
        boolean shouldResume = false;
        IBinder newHostToken = null;
        synchronized (LOCK) {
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
            SandboxActivityStack.removeForHostToken(myToken, removed);
            StubActivity other = host.isVrMode() ? sPanelHost : sVrHost;
            IBinder otherToken = host.isVrMode() ? sPanelToken : sVrToken;
            StubActivity survivor = (other != null && !other.isDestroyed()) ? other : null;
            keepAlive = (survivor != null) || (sPendingSwitch != null);
            if (keepAlive) {
                if (sActiveHost == host) {
                    sActiveHost = survivor;
                    sActiveHostToken = survivor != null ? otherToken : null;
                    newHostToken = sActiveHostToken;
                }
                shouldResume = (survivor != null && !SandboxActivityStack.isEmpty());
            } else {
                SandboxActivityStack.drainAll(removed);
                sActiveHost = null;
                sActiveHostToken = null;
                sPendingSwitch = null;
            }
        }
        if (newHostToken != null) {
            updateNativeHostToken(newHostToken);
        }
        SandboxLifecycle.destroyEntries(removed, "Destroy child on host teardown failed");
        if (keepAlive && shouldResume) {
            SandboxLifecycle.resumeTopIfPaused();
        } else if (!keepAlive) {
            Log.i(TAG, "Last host destroyed; exiting guest sandbox");
        } else {
            Log.i(TAG, "Host destroyed during transition/switch; keeping sandbox alive");
        }
        return !keepAlive;
    }

    static void restoreHostForToken(IBinder virtualToken) {
        if (virtualToken == null) return;
        StubActivity restoreHost = null;
        IBinder restoreToken = null;
        StubActivity oldHostToFinish = null;
        boolean bringToFront = false;
        synchronized (LOCK) {
            IBinder topHostToken = SandboxActivityStack.hostTokenFor(virtualToken);
            if (topHostToken != null && topHostToken != sActiveHostToken) {
                if (topHostToken == sPanelToken && sPanelHost != null && !sPanelHost.isDestroyed()) {
                    restoreHost = sPanelHost;
                    restoreToken = sPanelToken;
                } else if (topHostToken == sVrToken && sVrHost != null && !sVrHost.isDestroyed()) {
                    restoreHost = sVrHost;
                    restoreToken = sVrToken;
                }
                if (restoreHost != null) {
                    if (sActiveHost != null && sActiveHost != restoreHost
                            && !sActiveHost.isFinishing() && !sActiveHost.isDestroyed()
                            && !SandboxActivityStack.hasEntriesForHostToken(sActiveHostToken)) {
                        oldHostToFinish = sActiveHost;
                    }
                    sActiveHost = restoreHost;
                    sActiveHostToken = restoreToken;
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
                            target.startActivity(
                                    SandboxHostPolicy.buildHostIntent(target, target.isVrMode(), true));
                        } catch (RuntimeException e) {
                            Log.w(TAG, "Bring restored host to front failed: " + e.getMessage());
                        }
                    }
                });
            }
        }
    }

    static void finishAllHostsIfIdle() {
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                StubActivity vr;
                StubActivity panel;
                synchronized (LOCK) {
                    if (!isIdleLocked()) return;
                    vr = sVrHost;
                    panel = sPanelHost;
                }
                if (vr != null) StubActivity.finishActivity(vr);
                if (panel != null && panel != vr) StubActivity.finishActivity(panel);
            }
        });
    }

    static void finishEmptyInactiveHosts() {
        final StubActivity inactive;
        synchronized (LOCK) {
            if (sPendingSwitch != null || SandboxActivityStack.isEmpty() || sActiveHost == null) return;
            inactive = sActiveHost.isVrMode() ? sPanelHost : sVrHost;
            if (!isEmptyInactiveHostLocked(inactive)) return;
        }
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                synchronized (LOCK) {
                    if (!isEmptyInactiveHostLocked(inactive)) return;
                }
                StubActivity.finishActivity(inactive);
            }
        });
    }

    // Recheck after posting in case the window was reused for a new launch.
    private static boolean isEmptyInactiveHostLocked(StubActivity host) {
        if (host == null || host == sActiveHost || sPendingSwitch != null
                || host.isFinishing() || host.isDestroyed()) return false;
        return host.isVrMode()
                ? host == sVrHost && !SandboxActivityStack.hasEntriesForHostToken(sVrToken)
                : host == sPanelHost && !SandboxActivityStack.hasEntriesForHostToken(sPanelToken);
    }

    static boolean handleEmptyStackAfterRemoval() {
        boolean shouldShutdown;
        boolean emptyPending;
        synchronized (LOCK) {
            if (!SandboxActivityStack.isEmpty()) return false;
            emptyPending = sPendingSwitch != null;
            shouldShutdown = sPendingSwitch == null;
        }
        if (shouldShutdown) {
            finishAllHostsIfIdle();
        } else if (emptyPending) {
            Log.i(TAG, "Guest stack empty during pending host switch; keeping sandbox alive");
        }
        return true;
    }
}
