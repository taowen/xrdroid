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
 * Lock order invariant: {@link #lock} -> {@link SandboxActivityStack}'s private
 * lock (never reversed). All Android IPC, Activity starts/finishes, native token
 * updates, and Handler/Runnable callbacks execute outside {@link #lock}.
 */
final class SandboxHostCoordinator {
    private static final String TAG = "XRdroid";
    private static final long SWITCH_TIMEOUT_MS = 15000L;

    interface DestroyChildren {
        void destroy(List<SandboxActivityStack.Entry> entries);
    }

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

    private final Object lock = new Object();
    private final SandboxActivityStack stack;
    private boolean initialVrMode = true;
    private Context appCtx;
    private IBinder activeHostToken;
    private volatile StubActivity activeHost;
    private StubActivity vrHost;
    private IBinder vrToken;
    private StubActivity panelHost;
    private IBinder panelToken;
    private PendingHostSwitch pendingSwitch;

    SandboxHostCoordinator(SandboxActivityStack stack) {
        this.stack = stack;
    }

    private void rememberHostLocked(StubActivity host, IBinder token, boolean overwriteNullToken) {
        if (host == null) return;
        if (appCtx == null) {
            try {
                appCtx = host.getApplicationContext();
            } catch (Throwable ignored) {
            }
        }
        if (host.isVrMode()) {
            vrHost = host;
            if (overwriteNullToken || token != null) vrToken = token;
        } else {
            panelHost = host;
            if (overwriteNullToken || token != null) panelToken = token;
        }
    }

    void updateNativeHostToken(IBinder hostToken) {
        if (hostToken == null) return;
        try {
            SandboxBinderBridge.updateHostToken(hostToken);
        } catch (Throwable ignored) {
            // Packaged tests may exercise SandboxLifecycle without loading native libs.
        }
    }

    void setInitialVrMode(boolean vrMode) {
        synchronized (lock) {
            initialVrMode = vrMode;
        }
    }

    boolean isInitialVrMode() {
        synchronized (lock) {
            return initialVrMode;
        }
    }

    StubActivity activeHost() {
        return activeHost;
    }

    boolean isActiveHost(StubActivity host) {
        return activeHost == host;
    }

    boolean isIdle() {
        synchronized (lock) {
            return isIdleLocked();
        }
    }

    private boolean isIdleLocked() {
        return stack.isEmpty() && pendingSwitch == null;
    }

    void beginPendingSwitch(boolean targetVr) {
        synchronized (lock) {
            pendingSwitch = new PendingHostSwitch(targetVr);
        }
    }

    void clear() {
        synchronized (lock) {
            stack.clear();
            initialVrMode = true;
            appCtx = null;
            activeHost = null;
            activeHostToken = null;
            vrHost = null;
            vrToken = null;
            panelHost = null;
            panelToken = null;
            pendingSwitch = null;
        }
    }

    void onHostCreated(StubActivity host) {
        if (host == null) return;
        IBinder token = SandboxGuestBinder.readActivityToken(host);
        synchronized (lock) {
            rememberHostLocked(host, token, false);
        }
    }

    void attachHost(StubActivity host, IBinder hostToken) {
        synchronized (lock) {
            activeHost = host;
            activeHostToken = hostToken;
            rememberHostLocked(host, hostToken, true);
        }
        updateNativeHostToken(hostToken);
    }

    LaunchRoute routeLaunch(boolean wantVr, Runnable pendingLaunch) {
        synchronized (lock) {
            if (pendingSwitch != null && pendingSwitch.targetVr == wantVr) {
                pendingSwitch.launches.add(pendingLaunch);
                return new LaunchRoute(LaunchRoute.QUEUED, activeHost);
            }
            if (pendingSwitch != null || activeHost == null || activeHost.isVrMode() != wantVr
                    || activeHost.isFinishing() || activeHost.isDestroyed()) {
                return new LaunchRoute(LaunchRoute.SWITCH_NEEDED, activeHost);
            }
            return new LaunchRoute(LaunchRoute.READY, activeHost);
        }
    }

    PushResult pushIfHostActive(StubActivity expectedHost, IBinder token, ActivityInfo info,
                                int flags, IBinder resultTo, String resultWho, int reqCode) {
        synchronized (lock) {
            if (expectedHost == null || activeHost != expectedHost
                    || expectedHost.isFinishing() || expectedHost.isDestroyed()) {
                return new PushResult(false, null);
            }
            SandboxActivityStack.Entry prev = stack.pushNew(
                    token, activeHostToken, info, flags, resultTo, resultWho, reqCode);
            return new PushResult(true, prev);
        }
    }

    boolean deferFinishIfSwitching(Runnable finishTask) {
        synchronized (lock) {
            if (pendingSwitch == null) return false;
            pendingSwitch.finishes.add(finishTask);
            return true;
        }
    }

    int openHostWindow(final StubActivity fromHost, final boolean targetVr,
                       Intent intent, Runnable launch) {
        final Intent play = new Intent(intent);
        final PendingHostSwitch pending = new PendingHostSwitch(targetVr);
        pending.resumePlayback = GuestQuirks.hasVideoAudio(fromHost);
        Log.i(TAG, "Host switch resumePlayback=" + pending.resumePlayback);
        pending.launches.add(launch);
        final Context fallbackCtx;
        synchronized (lock) {
            if (pendingSwitch != null) {
                pending.finishes.addAll(pendingSwitch.finishes);
            }
            pendingSwitch = pending;
            if (fromHost != null && !fromHost.isFinishing() && !fromHost.isDestroyed()) {
                fallbackCtx = fromHost;
            } else if (vrHost != null && !vrHost.isFinishing() && !vrHost.isDestroyed()) {
                fallbackCtx = vrHost;
            } else if (panelHost != null && !panelHost.isFinishing() && !panelHost.isDestroyed()) {
                fallbackCtx = panelHost;
            } else {
                fallbackCtx = appCtx;
            }
        }
        Log.i(TAG, "Scheduling host switch -> " + (targetVr ? "VR(StubActivity)" : "2D(StubActivity2D)")
                + " for " + play.getComponent());
        final Handler main = new Handler(Looper.getMainLooper());
        main.post(new Runnable() {
            @Override public void run() {
                final Context launcher;
                synchronized (lock) {
                    if (pendingSwitch != pending) return;
                    launcher = fallbackCtx != null ? fallbackCtx : appCtx;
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

    private void cancelHostSwitch(PendingHostSwitch pending) {
        synchronized (lock) {
            if (pendingSwitch != pending) return;
            pendingSwitch = null;
        }
        for (Runnable fin : pending.finishes) {
            fin.run();
        }
        boolean idle = stack.isEmpty();
        Log.w(TAG, "Host switch cancelled (targetVr=" + pending.targetVr + ", idle=" + idle + ")");
        if (idle) finishAllHostsIfIdle();
        else SandboxLifecycle.resumeTopIfPaused();
    }

    void onHostResumed(StubActivity host, Runnable onSimpleResume) {
        if (host == null) return;
        IBinder token = SandboxGuestBinder.readActivityToken(host);
        PendingHostSwitch pending = null;
        StubActivity prevHost = null;
        IBinder prevToken = null;
        boolean switchMatched = false;
        boolean callResume = false;
        boolean updatedActiveToken = false;
        synchronized (lock) {
            rememberHostLocked(host, token, false);
            if (pendingSwitch != null && pendingSwitch.targetVr == host.isVrMode()) {
                pending = pendingSwitch;
                pendingSwitch = null;
                prevHost = activeHost;
                prevToken = activeHostToken;
                activeHost = host;
                activeHostToken = token;
                switchMatched = true;
                updatedActiveToken = (token != null);
            } else if (activeHost == host) {
                if (token != null && activeHostToken != token) {
                    activeHostToken = token;
                    updatedActiveToken = true;
                }
                callResume = true;
            } else if (activeHost == null || activeHost.isFinishing() || activeHost.isDestroyed()
                    || (!stack.isEmpty() && token != null && stack.hostTokenFor(stack.topToken()) == token)) {
                activeHost = host;
                activeHostToken = token;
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
            synchronized (lock) {
                finishPrev = prevHost != null && prevHost != host
                        && !prevHost.isFinishing() && !prevHost.isDestroyed()
                        && !stack.hasEntriesForHostToken(prevToken);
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
            onSimpleResume.run();
        }
    }

    boolean onHostDestroyed(StubActivity host, DestroyChildren destroyChildren, Runnable resumeTop) {
        List<SandboxActivityStack.Entry> removed = new ArrayList<>();
        boolean keepAlive;
        boolean shouldResume = false;
        IBinder newHostToken = null;
        synchronized (lock) {
            IBinder myToken = SandboxGuestBinder.readActivityToken(host);
            if (host.isVrMode()) {
                if (myToken == null) myToken = vrToken;
                if (vrHost == host) {
                    vrHost = null;
                    vrToken = null;
                }
            } else {
                if (myToken == null) myToken = panelToken;
                if (panelHost == host) {
                    panelHost = null;
                    panelToken = null;
                }
            }
            stack.removeForHostToken(myToken, removed);
            StubActivity other = host.isVrMode() ? panelHost : vrHost;
            IBinder otherToken = host.isVrMode() ? panelToken : vrToken;
            StubActivity survivor = (other != null && !other.isDestroyed()) ? other : null;
            keepAlive = (survivor != null) || (pendingSwitch != null);
            if (keepAlive) {
                if (activeHost == host) {
                    activeHost = survivor;
                    activeHostToken = survivor != null ? otherToken : null;
                    newHostToken = activeHostToken;
                }
                shouldResume = (survivor != null && !stack.isEmpty());
            } else {
                stack.drainAll(removed);
                activeHost = null;
                activeHostToken = null;
                pendingSwitch = null;
            }
        }
        if (newHostToken != null) {
            updateNativeHostToken(newHostToken);
        }
        destroyChildren.destroy(removed);
        if (keepAlive && shouldResume) {
            resumeTop.run();
        } else if (!keepAlive) {
            Log.i(TAG, "Last host destroyed; exiting guest sandbox");
        } else {
            Log.i(TAG, "Host destroyed during transition/switch; keeping sandbox alive");
        }
        return !keepAlive;
    }

    void restoreHostForToken(IBinder virtualToken) {
        if (virtualToken == null) return;
        StubActivity restoreHost = null;
        IBinder restoreToken = null;
        StubActivity oldHostToFinish = null;
        boolean bringToFront = false;
        synchronized (lock) {
            IBinder topHostToken = stack.hostTokenFor(virtualToken);
            if (topHostToken != null && topHostToken != activeHostToken) {
                if (topHostToken == panelToken && panelHost != null && !panelHost.isDestroyed()) {
                    restoreHost = panelHost;
                    restoreToken = panelToken;
                } else if (topHostToken == vrToken && vrHost != null && !vrHost.isDestroyed()) {
                    restoreHost = vrHost;
                    restoreToken = vrToken;
                }
                if (restoreHost != null) {
                    if (activeHost != null && activeHost != restoreHost
                            && !activeHost.isFinishing() && !activeHost.isDestroyed()
                            && !stack.hasEntriesForHostToken(activeHostToken)) {
                        oldHostToFinish = activeHost;
                    }
                    activeHost = restoreHost;
                    activeHostToken = restoreToken;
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

    void finishAllHostsIfIdle() {
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                StubActivity vr;
                StubActivity panel;
                synchronized (lock) {
                    if (!isIdleLocked()) return;
                    vr = vrHost;
                    panel = panelHost;
                }
                if (vr != null) StubActivity.finishActivity(vr);
                if (panel != null && panel != vr) StubActivity.finishActivity(panel);
            }
        });
    }

    void finishEmptyInactiveHosts() {
        final StubActivity inactive;
        synchronized (lock) {
            if (pendingSwitch != null || stack.isEmpty() || activeHost == null) return;
            inactive = activeHost.isVrMode() ? panelHost : vrHost;
            if (!isEmptyInactiveHostLocked(inactive)) return;
        }
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                synchronized (lock) {
                    if (!isEmptyInactiveHostLocked(inactive)) return;
                }
                StubActivity.finishActivity(inactive);
            }
        });
    }

    // Recheck after posting in case the window was reused for a new launch.
    private boolean isEmptyInactiveHostLocked(StubActivity host) {
        if (host == null || host == activeHost || pendingSwitch != null
                || host.isFinishing() || host.isDestroyed()) return false;
        return host.isVrMode()
                ? host == vrHost && !stack.hasEntriesForHostToken(vrToken)
                : host == panelHost && !stack.hasEntriesForHostToken(panelToken);
    }

    boolean handleEmptyStackAfterRemoval() {
        boolean shouldShutdown;
        boolean emptyPending;
        synchronized (lock) {
            if (!stack.isEmpty()) return false;
            emptyPending = pendingSwitch != null;
            shouldShutdown = pendingSwitch == null;
        }
        if (shouldShutdown) {
            finishAllHostsIfIdle();
        } else if (emptyPending) {
            Log.i(TAG, "Guest stack empty during pending host switch; keeping sandbox alive");
        }
        return true;
    }
}
