// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.View;
import android.view.ViewTreeObserver;
import java.io.File;
import java.io.IOException;

/** Host bootstrap for an original Sanbuff stub process (StubActivityActN,
 * StubServiceSvcN, StubReceiverRcvN/SvcN).
 *
 * The stub components themselves are created by Android from
 * com.sanbuff.stub. Before the original native reentry (nativeStubReentry /
 * nativeExc(22) / receiver dispatch) this class prepares the guest layout,
 * path table, native target binding and seccomp filter from the same
 * TARGET_* launch extras StubActivity carries. It also records staged startup
 * checkpoints instead of declaring success as soon as resume happens. */
public final class XrStubRuntime {
    private static final String TAG = "XrGame";
    private static final java.util.concurrent.atomic.AtomicLong sMainTick =
            new java.util.concurrent.atomic.AtomicLong();
    private static boolean sWatchdogStarted;
    private static boolean sRestricted;
    private static String sPreparedKey;

    private XrStubRuntime() {}

    private static synchronized void startWatchdog() {
        if (sWatchdogStarted) return;
        sWatchdogStarted = true;
        final Handler main = new Handler(Looper.getMainLooper());
        final Runnable beat = new Runnable() {
            @Override public void run() {
                sMainTick.set(SystemClock.uptimeMillis());
                main.postDelayed(this, 1000);
            }
        };
        main.post(beat);
        Thread thread = new Thread(new Runnable() {
            @Override public void run() {
                long lastWarn = 0;
                for (;;) {
                    try { Thread.sleep(1000); }
                    catch (InterruptedException stop) { return; }
                    long now = SystemClock.uptimeMillis();
                    long tick = sMainTick.get();
                    if (tick <= 0) continue;
                    long blocked = now - tick;
                    if (blocked > 10000 && now - lastWarn > 60000) {
                        lastWarn = now;
                        Log.w(TAG, "Main thread unresponsive for " + blocked + " ms");
                    }
                }
            }
        }, "XrMainWatchdog");
        thread.setDaemon(true);
        thread.start();
    }

    private static String extra(Intent intent, String key) {
        if (intent == null) return null;
        try { return intent.getStringExtra(key); }
        catch (RuntimeException error) { return null; }
    }

    private static String nonNull(String value) { return value == null ? "" : value; }

    /** Shared stub-process configuration from TARGET_* extras. */
    private static void configureTarget(Context host, String pkg, String apk, String libDir,
            String appClass, String profileId, String processName, String role,
            boolean reportStatus, String sessionId) {
        if (reportStatus) XrLaunchStatus.enter("准备应用目录");
        File folder = new File(new File(host.getFilesDir(), "xrdroid"), pkg);
        XrGuestLayout layout = XrGuestLayout.resolve(host, pkg, folder);
        XrComponentFactory.configureGuest(pkg, layout.dataRoot.getPath(),
                layout.deviceRoot.getPath(),
                layout.externalFilesRoot == null ? "" : layout.externalFilesRoot.getPath(),
                layout.externalCacheRoot == null ? "" : layout.externalCacheRoot.getPath(),
                layout.obbRoot.getPath());

        if (reportStatus) XrLaunchStatus.enter("配置原生目标");
        String application = appClass == null || appClass.isEmpty()
                ? "android.app.Application" : appClass;
        if (!XrRuntime.configureEngineTarget(pkg, apk, libDir, application,
                layout.dataRoot.getPath(), host.getPackageName(),
                host.getApplicationInfo().dataDir, profileId))
            throw new IllegalStateException("Cannot configure native engine target");
        XrStubRoutes.setConfig(pkg, apk, application, nonNull(libDir),
                profileId, host.getPackageName(), processName, sessionId);
        XrComponentFactory.applyGuestConfig(folder);
        try { XrRuntime.setProcessCmdline(processName); }
        catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Cannot set process cmdline: " + error);
        }

        if (reportStatus) XrLaunchStatus.enter("进程限制");
        XrRuntime.prepareArt(nonNull(libDir));
        if (!sRestricted) {
            XrRuntime.restrict(role + " " + pkg);
            sRestricted = true;
        }
        if (reportStatus) XrLaunchStatus.enter("启动目标组件");
    }

    /** Shared stub-process preparation for service and receiver stubs. */
    private static synchronized boolean prepareStubProcess(Context host, Intent intent,
                                                           String role) {
        String pkg = extra(intent, "TARGET_PACKAGE");
        String apk = extra(intent, "TARGET_APK");
        if (pkg == null || pkg.isEmpty() || apk == null || apk.isEmpty()) {
            Log.e(TAG, role + " intent misses TARGET_PACKAGE/TARGET_APK");
            return false;
        }
        String libDir = nonNull(extra(intent, "TARGET_NATIVE_DIR"));
        String appClass = extra(intent, "TARGET_APP_CLASS");
        String profile = extra(intent, "TARGET_PROFILE");
        String processName = extra(intent, "TARGET_GUEST_PROCESS");
        String profileId = profile == null || profile.isEmpty() ? "default" : profile;
        String guestProcess = processName == null || processName.isEmpty() ? pkg : processName;
        String sessionId = extra(intent, "TARGET_SESSION");
        if (sessionId == null || sessionId.isEmpty()) return false;
        String key = sessionId + "|" + role + "|" + pkg + "|" + profileId + "|" + apk + "|" + guestProcess;
        if (sPreparedKey != null && !key.equals(sPreparedKey)) {
            Log.e(TAG, "Refusing to reuse a stub with a different guest process");
            return false;
        }
        if (key.equals(sPreparedKey)) return true;
        try {
            if ("svcstub".equals(role)) {
                String name = host.getClass().getSimpleName();
                int slot = Integer.parseInt(name.substring("StubServiceSvc".length()));
                if (!XrRuntime.claimServiceSlot(host.getNoBackupFilesDir().getPath(),
                        sessionId, guestProcess, slot)) {
                    Log.e(TAG, "Expired service reservation for " + guestProcess);
                    return false;
                }
            }
            configureTarget(host, pkg, apk, libDir, appClass, profileId, guestProcess,
                    role, false, sessionId);
            sPreparedKey = key;
            Log.i(TAG, "Stub process ready role=" + role + " pkg=" + pkg
                    + " profile=" + profileId + " process=" + guestProcess);
            return true;
        } catch (RuntimeException | LinkageError error) {
            Log.e(TAG, "Stub bootstrap failed role=" + role + " for " + pkg, error);
            return false;
        }
    }

    private static boolean webViewReady;


    // The headset can start WebView on its 3D-preload thread during Activity
    // creation. Chromium must read the installed host identity before rebind.
    public static void prepareWebView(Activity stub) {
        if (webViewReady || stub.getIntent() == null) return;
        String pkg = extra(stub.getIntent(), "TARGET_PACKAGE");
        if (pkg == null || !pkg.matches("[a-zA-Z0-9_.]+")) return;
        try {
            android.webkit.WebView.setDataDirectorySuffix("xr-" + pkg + "-"
                    + stub.getClass().getSimpleName());
            android.webkit.CookieManager.getInstance();
            webViewReady = true;
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "WebView initialization unavailable", error);
        }
    }

    public static boolean prepare(Activity stub) {
        Intent intent = stub.getIntent();
        if (intent == null) {
            Log.e(TAG, "StubActivity has no launch intent");
            return false;
        }
        String pkg = extra(intent, "TARGET_PACKAGE");
        String apk = extra(intent, "TARGET_APK");
        if (pkg == null || pkg.isEmpty() || apk == null || apk.isEmpty()) {
            Log.e(TAG, "StubActivity intent misses TARGET_PACKAGE/TARGET_APK");
            return false;
        }
        String libDir = nonNull(extra(intent, "TARGET_NATIVE_DIR"));
        String appClass = extra(intent, "TARGET_APP_CLASS");
        String profile = extra(intent, "TARGET_PROFILE");
        XrRuntime.Session session = null;
        String sessionId = null;
        try {
            session = XrRuntime.selected(stub);
            sessionId = session.id;
        } catch (IOException | RuntimeException error) {
            Log.w(TAG, "Cannot read selected session for " + pkg + ": " + error);
        }
        if (sessionId == null || sessionId.isEmpty()) sessionId = pkg;
        XrLaunchStatus.begin(stub.getFilesDir(), sessionId);
        try {
            String profileId = profile == null || profile.isEmpty()
                    ? (session == null ? "default" : session.profile) : profile;
            configureTarget(stub, pkg, apk, libDir, appClass, profileId, pkg,
                    "actstub", true, sessionId);
            Log.i(TAG, "Stub bootstrap pkg=" + pkg + " profile=" + profileId
                    + " apk=" + apk + " slot=" + stub.getClass().getSimpleName());
            startWatchdog();
            return true;
        } catch (RuntimeException | LinkageError error) {
            Log.e(TAG, "Stub bootstrap failed for " + pkg, error);
            XrLaunchStatus.failed(error);
            return false;
        }
    }

    /** Prepares StubServiceSvcN before StubService calls nativeExc(22). */
    public static boolean prepareService(Service service, Intent intent) {
        return prepareStubProcess(service, intent, "svcstub");
    }

    /** Prepares StubReceiverRcvN/SvcN and dispatches the target receiver. */
    public static void receive(Context context, Intent envelope) {
        if (context == null || envelope == null) return;
        String receiver = extra(envelope, "TARGET_RECEIVER_CLASS");
        Object original = null;
        try { original = envelope.getParcelableExtra("VDSK_ORIG_INTENT"); }
        catch (RuntimeException error) { Log.w(TAG, "Cannot read VDSK_ORIG_INTENT: " + error); }
        if (!prepareStubProcess(context, envelope, "rcvstub")) return;
        if (receiver == null || receiver.isEmpty()) {
            Log.w(TAG, "Stub receiver without TARGET_RECEIVER_CLASS action="
                    + envelope.getAction());
            return;
        }
        Intent originalIntent = original instanceof Intent ? (Intent) original
                : new Intent(envelope.getAction());
        try {
            boolean delivered = XrRuntime.dispatchStubReceiver(context, receiver,
                    originalIntent, envelope);
            Log.i(TAG, "Stub receiver " + receiver + " delivered=" + delivered);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Stub receiver dispatch failed for " + receiver, error);
        }
    }

    public static boolean launchSucceeded() {
        try {
            return XrRuntime.stubLaunchOk();
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "stubLaunchOk unavailable: " + error);
            return false;
        }
    }

    /** Records first draw, then main-thread round trips; only a responsive
     * UI marks the launch successful and clears the startup record. */
    public static void afterReentry(final Activity stub, boolean ok) {
        if (!ok) {
            XrLaunchStatus.failed(new IllegalStateException("原生宿主创建目标组件失败"));
            return;
        }
        XrLaunchStatus.enter("首个页面已创建");
        if (stub == null || stub.getWindow() == null) return;
        final View decor = stub.getWindow().getDecorView();
        if (decor == null) return;
        final boolean[] handled = {false};
        final ViewTreeObserver.OnDrawListener listener = new ViewTreeObserver.OnDrawListener() {
            @Override public void onDraw() {
                if (handled[0]) return;
                handled[0] = true;
                final Handler main = new Handler(Looper.getMainLooper());
                main.post(new Runnable() {
                    @Override public void run() {
                        if (stub.isFinishing() || stub.isDestroyed()) return;
                        XrLaunchStatus.enter("等待界面响应");
                        main.postDelayed(new Runnable() {
                            @Override public void run() {
                                if (stub.isFinishing() || stub.isDestroyed()) return;
                                XrLaunchStatus.enter("界面可交互");
                                main.postDelayed(new Runnable() {
                                    @Override public void run() {
                                        if (stub.isFinishing() || stub.isDestroyed()) return;
                                        XrLaunchStatus.ready();
                                        Log.i(TAG, "Stub launch ready");
                                    }
                                }, 1500);
                            }
                        }, 500);
                    }
                });
            }
        };
        decor.getViewTreeObserver().addOnDrawListener(listener);
    }
}
