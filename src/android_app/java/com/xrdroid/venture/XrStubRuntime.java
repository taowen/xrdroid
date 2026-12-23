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
        // Bound the initial launch too, even if the first beat never runs.
        sMainTick.set(SystemClock.uptimeMillis());
        main.post(beat);
        final Handler probe = android.os.Build.VERSION.SDK_INT >= 28
                ? Handler.createAsync(main.getLooper()) : null;
        final java.util.concurrent.atomic.AtomicLong probeDelivered =
                new java.util.concurrent.atomic.AtomicLong(-1);
        Thread thread = new Thread(new Runnable() {
            @Override public void run() {
                long lastWarn = 0;
                long stalledTick = -1;
                long probeTick = -1;
                long probeAt = 0;
                for (;;) {
                    try { Thread.sleep(1000); }
                    catch (InterruptedException stop) { return; }
                    long now = SystemClock.uptimeMillis();
                    long tick = sMainTick.get();
                    if (tick <= 0) continue;
                    long blocked = now - tick;
                    if (stalledTick != -1 && tick != stalledTick) {
                        Log.i(TAG, "Main thread resumed after " + (tick - stalledTick) + " ms");
                        stalledTick = -1;
                    }
                    // One asynchronous message per late heartbeat. A sync
                    // barrier can defer the ordinary beat while this still runs.
                    if (probe != null && blocked >= 3000 && probeTick != tick) {
                        probeTick = tick;
                        probeAt = now;
                        if (!probe.post(() -> probeDelivered.set(tick))) return;
                        StackTraceElement[] early = main.getLooper().getThread().getStackTrace();
                        Log.w(TAG, "Main probe queued tick=" + tick + " ageMs=" + blocked);
                        for (int i = 0; i < Math.min(early.length, 16); i++)
                            Log.w(TAG, "Main probe frame " + i + " " + early[i]);
                    }
                    if (blocked > 10000 && (lastWarn == 0 || now - lastWarn > 60000)) {
                        lastWarn = now;
                        stalledTick = tick;
                        if (probe != null && probeTick == tick)
                            Log.w(TAG, "Main probe tick=" + tick + " elapsedMs=" + (now - probeAt)
                                    + " asyncDelivered=" + (probeDelivered.get() == tick));
                        Thread ui = main.getLooper().getThread();
                        Log.w(TAG, "Main thread unresponsive for " + blocked + " ms state=" + ui.getState());
                        // Sample off the main thread. Only emit stack frames, never
                        // messages, intent contents or guest object values.
                        StackTraceElement[] stack = ui.getStackTrace();
                        for (int i = 0; i < Math.min(stack.length, 32); ++i)
                            Log.w(TAG, "Main frame " + i + " " + stack[i]);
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
        frameworkPublication = XrExitHistory.install(pkg, host.getPackageName());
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
                        sessionId, pkg, profileId, guestProcess, extra(intent, "TARGET_SERVICE_CLASS"), slot)) {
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
            String component = stub.getClass().getName();
            String prefix = "com.sanbuff.stub.StubActivityAct";
            if (session == null || !pkg.equals(session.pkg) || !profileId.equals(session.profile)
                    || !component.equals(session.root))
                throw new IllegalStateException("Activity does not match selection");
            if (component.startsWith(prefix) || stub instanceof XrImmersiveActivity) {
                int slot = stub instanceof XrImmersiveActivity ? 1
                        : Integer.parseInt(component.substring(prefix.length()));
                if (!XrRuntime.confirmActivitySlot(stub.getNoBackupFilesDir().getPath(),
                        slot, pkg, profileId)) {
                    throw new IllegalStateException("Activity reservation does not match selection");
                }
            }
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

    private static volatile boolean frameworkPublication;

    public static boolean usesFrameworkPublication() { return frameworkPublication; }

    public static boolean prepareService(Service service, Intent intent) {
        return prepareStubProcess(service, intent, "svcstub");
    }

    private static synchronized boolean prepareReceiver(Context host, Intent envelope) {
        String name = envelope.getComponent() == null ? "" : envelope.getComponent().getClassName();
        if (name.startsWith(XrStubRoutes.STUB_RECEIVER)) {
            int slot;
            try {
                slot = Integer.parseInt(name.substring(XrStubRoutes.STUB_RECEIVER.length()));
            } catch (NumberFormatException invalid) {
                return false;
            }
            if (slot < 1 || !name.equals(XrStubRoutes.STUB_RECEIVER + slot)) return false;
            String session = extra(envelope, "TARGET_SESSION");
            String pkg = extra(envelope, "TARGET_PACKAGE");
            String profile = extra(envelope, "TARGET_PROFILE");
            if (sPreparedKey == null) {
                try {
                    XrRuntime.Session selected = XrRuntime.selected(host);
                    if (selected == null || !selected.id.equals(session) || !selected.pkg.equals(pkg)
                            || !selected.profile.equals(profile)) return false;
                } catch (IOException | RuntimeException unavailable) {
                    Log.w(TAG, "Receiver selection unavailable", unavailable);
                    return false;
                }
            }
            // Recheck the lease even when the Application is already prepared.
            int actual = XrRuntime.receiverSlot(host.getNoBackupFilesDir().getPath(),
                    session, pkg, profile, extra(envelope, "TARGET_GUEST_PROCESS"),
                    extra(envelope, "TARGET_RECEIVER_CLASS"), slot);
            if (actual != slot) {
                Log.w(TAG, "Receiver reservation mismatch slot=" + slot);
                return false;
            }
            Log.i(TAG, "Receiver confirmed dedicated slot=" + slot);
            return prepareStubProcess(host, envelope, "rcvstub");
        }
        if (!name.startsWith(XrStubRoutes.SERVICE_RECEIVER)) return false;

        // A broadcast cannot reserve a service slot or initialize its replacement.
        long expected = envelope.getLongExtra("XR_RECEIVER_WORKER", 0);
        if (expected == 0 || sPreparedKey == null
                || (expected >>> 32) != android.os.Process.myPid()
                || !name.equals(XrStubRoutes.SERVICE_RECEIVER + (int) expected)
                || !prepareStubProcess(host, envelope, "svcstub")) return false;
        long live = XrRuntime.receiverWorker(host.getNoBackupFilesDir().getPath(),
                extra(envelope, "TARGET_SESSION"), extra(envelope, "TARGET_PACKAGE"),
                extra(envelope, "TARGET_PROFILE"), extra(envelope, "TARGET_GUEST_PROCESS"));
        if (live != expected) return false;
        Log.i(TAG, "Receiver reusing service worker slot=" + (int) live);
        return true;
    }

    private static android.content.pm.ApplicationInfo receiverOwner;

    // A guest exception reaches us only after handleReceiver has called
    // sendFinished. Never finish again or intercept unrelated handler errors.
    private static boolean finishedReceiverFailure(Object data, RuntimeException failure)
            throws ReflectiveOperationException {
        StackTraceElement[] stack = failure.getStackTrace();
        if (stack.length == 0) return false;
        StackTraceElement top = stack[0];
        boolean callback = failure.getCause() instanceof RuntimeException
                && "android.app.ActivityThread".equals(top.getClassName())
                && "handleReceiver".equals(top.getMethodName());
        boolean duplicate = failure instanceof IllegalStateException
                && "android.content.BroadcastReceiver$PendingResult".equals(top.getClassName())
                && "sendFinished".equals(top.getMethodName());
        if (!callback && !duplicate) return false;
        java.lang.reflect.Field finished = android.content.BroadcastReceiver.PendingResult.class
                .getDeclaredField("mFinished");
        finished.setAccessible(true);
        synchronized (data) { return finished.getBoolean(data); }
    }

    // handleReceiver casts Application.getBaseContext() to ContextImpl.
    // Scope that base to this exact Framework message. No proxy receiver
    // participates in factory lookup, PendingResult ownership or onReceive.
    private static android.content.pm.ActivityInfo prepareReceiverInfo(Object thread,
            Object loaded, android.app.Application app, android.content.pm.ApplicationInfo ai,
            String name) throws ReflectiveOperationException {
        android.content.pm.ActivityInfo info = XrStubRoutes.receiverInfo(app, name, ai);
        if (info == null) return null;
        if (receiverOwner != null) return receiverOwner == ai ? info : null;
        Class<?> impl = Class.forName("android.app.ContextImpl");
        if (impl.isInstance(app.getBaseContext())) return info;
        java.lang.reflect.Method create = impl.getDeclaredMethod("createAppContext",
                thread.getClass(), loaded.getClass());
        create.setAccessible(true);
        Context base = (Context) create.invoke(null, thread, loaded);
        if (base.getApplicationContext() != app || base.getClassLoader() != app.getClassLoader())
            return null;
        // Match LoadedApk.makeApplicationInner before any per-context
        // services (notably LayoutInflater) cache their owning Context.
        java.lang.reflect.Method setOuter = impl.getDeclaredMethod("setOuterContext", Context.class);
        setOuter.setAccessible(true);
        setOuter.invoke(base, app);
        java.lang.reflect.Field h = thread.getClass().getDeclaredField("mH");
        h.setAccessible(true);
        Handler handler = (Handler) h.get(thread);
        java.lang.reflect.Field callback = Handler.class.getDeclaredField("mCallback");
        callback.setAccessible(true);
        Handler.Callback prior = (Handler.Callback) callback.get(handler);
        java.lang.reflect.Field appBase = android.content.ContextWrapper.class.getDeclaredField("mBase");
        appBase.setAccessible(true);
        java.lang.reflect.Field metadata =
                Class.forName("android.app.ActivityThread$ReceiverData").getDeclaredField("info");
        metadata.setAccessible(true);
        Handler.Callback scoped = new Handler.Callback() {
            public boolean handleMessage(android.os.Message message) {
                try {
                    if (prior != null && prior.handleMessage(message)) return true;
                    if (!metadata.getDeclaringClass().isInstance(message.obj)) return false;
                    android.content.pm.ActivityInfo current =
                            (android.content.pm.ActivityInfo) metadata.get(message.obj);
                    if (current == null || current.applicationInfo != ai) return false;
                    Object previous = appBase.get(app);
                    appBase.set(app, base);
                    try {
                        handler.handleMessage(message);
                    } catch (RuntimeException failure) {
                        if (!finishedReceiverFailure(message.obj, failure)) throw failure;
                        Log.e(TAG, "Guest receiver failed after result " + current.name, failure);
                    } finally {
                        if (appBase.get(app) == base) appBase.set(app, previous);
                    }
                    return true;
                } catch (ReflectiveOperationException failure) {
                    throw new IllegalStateException(failure);
                }
            }
        };
        callback.set(handler, scoped);
        receiverOwner = ai;
        return info;
    }

    // The reference copies the routed Intent. A flat delivery must retain
    // application extras, but never the private XR routing and provider data.
    private static Intent receiverPayload(Intent envelope) {
        Object nested = envelope.getParcelableExtra("VDSK_ORIG_INTENT");
        if (nested != null) return nested instanceof Intent ? new Intent((Intent) nested) : null;
        Intent payload = new Intent(envelope);
        for (String key : new String[]{"TARGET_PACKAGE", "TARGET_APK", "TARGET_APP_CLASS",
                "TARGET_NATIVE_DIR", "TARGET_PROFILE", "TARGET_SESSION", "TARGET_RECEIVER_CLASS",
                "TARGET_GUEST_PROCESS", "XR_RECEIVER_WORKER", "VDSK_ORIG_INTENT", XrProcessProviders.EXTRA})
            payload.removeExtra(key);
        return payload;
    }

    /** Prepares StubReceiverRcvN/SvcN and dispatches the target receiver. */
    public static void receive(Context context, Intent envelope,
                               android.content.BroadcastReceiver stub) {
        if (context == null || envelope == null) return;
        String receiver = extra(envelope, "TARGET_RECEIVER_CLASS");
        if ((receiver == null || receiver.isEmpty())
                && (envelope.getAction() == null || envelope.getAction().isEmpty())) return;
        if (!prepareReceiver(context, envelope)) return;
        try {
            Intent original = receiverPayload(envelope);
            if (original == null) return;
            XrRuntime.dispatchStubReceiver(context, receiver, original, envelope, stub);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Stub receiver dispatch failed for " + receiver, error);
        }
    }

    public static boolean dispatchActivity(Activity stub) {
        return XrRuntime.dispatchActivity(stub);
    }

    public static Intent claimReceiver(android.content.BroadcastReceiver stub) {
        return XrRuntime.claimReceiver(stub);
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
