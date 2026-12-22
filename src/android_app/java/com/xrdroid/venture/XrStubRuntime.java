// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Activity;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.View;
import android.view.ViewTreeObserver;
import java.io.File;
import java.io.IOException;

/** Host bootstrap for an original Sanbuff StubActivity process.
 *
 * The stub Activity itself is created by Android from com.sanbuff.stub.
 * Before it calls VApp.nativeStubReentry() this class prepares the guest
 * layout, path table, native target binding and seccomp filter so the native
 * target host can create the real target Application/Activity from the
 * TARGET_* Intent extras.  It also records staged startup checkpoints instead
 * of declaring success as soon as the Activity is resumed. */
public final class XrStubRuntime {
    private static final String TAG = "XrGame";
    private static final java.util.concurrent.atomic.AtomicLong sMainTick =
            new java.util.concurrent.atomic.AtomicLong();
    private static boolean sWatchdogStarted;

    private XrStubRuntime() {}

    // Independent watchdog matching the original DiagWatchdog idea: a main
    // looper heartbeat is compared from a separate thread so a blocked main
    // thread (for example runBlocking) is observed even when no main-thread
    // callback can run.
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

    public static boolean prepare(Activity stub) {
        Intent intent = stub.getIntent();
        if (intent == null) {
            Log.e(TAG, "StubActivity has no launch intent");
            return false;
        }
        String pkg = intent.getStringExtra("TARGET_PACKAGE");
        String apk = intent.getStringExtra("TARGET_APK");
        String libDir = intent.getStringExtra("TARGET_NATIVE_DIR");
        String appClass = intent.getStringExtra("TARGET_APP_CLASS");
        String profile = intent.getStringExtra("TARGET_PROFILE");
        if (pkg == null || pkg.isEmpty() || apk == null || apk.isEmpty()) {
            Log.e(TAG, "StubActivity intent misses TARGET_PACKAGE/TARGET_APK");
            return false;
        }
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
            XrLaunchStatus.enter("准备应用目录");
            File files = stub.getFilesDir();
            File folder = new File(new File(files, "xrdroid"), pkg);
            XrGuestLayout layout = XrGuestLayout.resolve(stub, pkg, folder);
            XrComponentFactory.configureGuest(pkg, layout.dataRoot.getPath(),
                    layout.deviceRoot.getPath(),
                    layout.externalFilesRoot == null ? "" : layout.externalFilesRoot.getPath(),
                    layout.externalCacheRoot == null ? "" : layout.externalCacheRoot.getPath(),
                    layout.obbRoot.getPath());
            XrLaunchStatus.enter("配置原生目标");
            String application = appClass == null || appClass.isEmpty()
                    ? "android.app.Application" : appClass;
            String profileId = profile == null || profile.isEmpty()
                    ? (session == null ? "default" : session.profile) : profile;
            if (!XrRuntime.configureEngineTarget(pkg, apk, libDir, application,
                    layout.dataRoot.getPath(), stub.getPackageName(),
                    stub.getApplicationInfo().dataDir, profileId))
                throw new IllegalStateException("Cannot configure native engine target");
            XrComponentFactory.applyGuestConfig(folder);
            String processName = pkg;
            try { XrRuntime.setProcessCmdline(processName); }
            catch (RuntimeException | LinkageError error) {
                Log.w(TAG, "Cannot set process cmdline: " + error);
            }
            XrLaunchStatus.enter("进程限制");
            XrRuntime.prepareArt(libDir == null ? "" : libDir);
            XrRuntime.restrict("actstub " + pkg);
            XrLaunchStatus.enter("启动目标组件");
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
