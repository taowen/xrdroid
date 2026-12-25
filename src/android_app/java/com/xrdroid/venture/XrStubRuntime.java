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
    private static String sPreparedKey;
    private static volatile String sIsolation;
    private static volatile int panelSlot;
    static boolean inPanelProcess() { return panelSlot > 0; }
    static String serviceIsolation() { return sIsolation; }

    static void preparePanelMailbox(Context host) {
        if (panelSlot > 0) XrStubRoutes.registerPanelMailbox(host.getApplicationContext(), panelSlot);
    }

    static void discardPanel() {
        panelSlot = 0;
        XrStubRoutes.discardPanelMailbox();
    }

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
            boolean reportStatus, String sessionId, String imageId) {
        if (reportStatus) XrLaunchStatus.enter("准备应用目录");
        File folder = new File(new File(host.getFilesDir(), "xrdroid"), pkg);
        if (new File(folder, ".runtime/game.apk").getPath().equals(apk)) {
            if (imageId == null || imageId.isEmpty())
                throw new IllegalStateException("Missing private image identity");
            XrComponentFactory.pinGame(folder.getPath(), imageId);
        }
        XrGuestLayout layout = XrGuestLayout.resolve(host, pkg, folder, profileId);
        if (reportStatus) XrLaunchStatus.enter("配置原生目标");
        String application = appClass == null || appClass.isEmpty()
                ? "android.app.Application" : appClass;
        if (!XrRuntime.configureEngineTarget(pkg, apk, libDir, application,
                layout.dataRoot.getPath(), host.getPackageName(),
                host.getApplicationInfo().dataDir, profileId,
                layout.deviceRoot.getPath(),
                layout.externalFilesRoot == null ? "" : layout.externalFilesRoot.getPath(),
                layout.externalCacheRoot == null ? "" : layout.externalCacheRoot.getPath(),
                layout.obbRoot.getPath()))
            throw new IllegalStateException("Cannot configure native engine target");
        XrStubRoutes.setConfig(pkg, apk, application, nonNull(libDir),
                profileId, host.getPackageName(), processName, sessionId, imageId);
        if (!(host instanceof XrImmersiveActivity) && !XrStubRoutes.selectArchive(host, pkg, apk))
            throw new IllegalStateException("Missing selected package metadata");
        XrComponentFactory.applyGuestConfig(folder);
        try { XrRuntime.setProcessCmdline(processName); }
        catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Cannot set process cmdline: " + error);
        }

        if (reportStatus) XrLaunchStatus.enter("配置组件路由");
        // 0x2e0a5c already installed the endpoint during nativeExc(1). A host
        // process running its panel Activity has no slot record during that
        // first pass, so activate its guest identity now.
        if (!XrActivityManager.published()) {
            boolean installed = XrActivityManager.nativeInstallHooks(host, pkg);
            if (!installed && XrActivityManager.published())
                throw new IllegalStateException("Conflicting ActivityManager routing owner");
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
        String imageId = extra(intent, "TARGET_IMAGE_ID");
        String isolation = "svcstub".equals(role) ? extra(intent, "XR_SERVICE_ISOLATION") : null;
        String key = sessionId + "|" + imageId + "|" + role + "|" + pkg + "|" + profileId + "|" + apk + "|" + guestProcess
                + "|" + (isolation == null ? "" : isolation);
        if (sPreparedKey != null && !key.equals(sPreparedKey)) {
            Log.e(TAG, "Refusing to reuse a stub with a different guest process");
            return false;
        }
        if (key.equals(sPreparedKey)) {
            if ("svcstub".equals(role)) sIsolation = isolation;
            return XrProcessProviders.refresh(intent, sessionId);
        }
        try {
            if ("svcstub".equals(role)) {
                String name = host.getClass().getSimpleName();
                int slot = Integer.parseInt(name.substring("StubServiceSvc".length()));
                if (!XrRuntime.claimServiceReservation(host.getFilesDir().getPath(),
                        sessionId, pkg, profileId, guestProcess, extra(intent, "TARGET_SERVICE_CLASS"), slot, isolation)) {
                    Log.e(TAG, "Expired service reservation for " + guestProcess);
                    return false;
                }
            }
            configureTarget(host, pkg, apk, libDir, appClass, profileId, guestProcess,
                    role, false, sessionId, imageId);
            sPreparedKey = key;
            if ("svcstub".equals(role)) sIsolation = isolation;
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
        String requested = extra(intent, "TARGET_SESSION");
        String component = stub.getClass().getName();
        String prefix = XrStubRoutes.ACTIVITY;
        // The launcher selection can change while this Android task is alive.
        // A child inherits the verified parent envelope. Reconfiguring the
        // process here would also reset the established WebView route.
        if (panelSlot > 0 && XrActivityManager.published()) {
            String application = appClass == null || appClass.isEmpty() ? "android.app.Application" : appClass;
            if (!component.equals(prefix + panelSlot) || !XrStubRoutes.ownsPanelLaunch(stub,
                    panelSlot, pkg, apk, libDir, application, profile, requested)) {
                Log.e(TAG, "Activity does not belong to the live panel");
                return false;
            }
            return true;
        }
        XrRuntime.Session session;
        try {
            session = XrRuntime.selected(stub);
        } catch (IOException | RuntimeException error) {
            Log.w(TAG, "Cannot read selected session for " + pkg + ": " + error);
            return false;
        }
        if (session == null || session.id == null || session.id.isEmpty()
                || (requested != null && !requested.equals(session.id))) {
            Log.e(TAG, "Missing or stale Activity session");
            return false;
        }
        String sessionId = session.id;
        XrLaunchStatus.begin(stub.getFilesDir(), sessionId);
        try {
            String profileId = profile == null || profile.isEmpty() ? session.profile : profile;
            if (!pkg.equals(session.pkg) || !profileId.equals(session.profile)
                    || !component.equals(session.root))
                throw new IllegalStateException("Activity does not match selection");
            if (component.startsWith(prefix) || stub instanceof XrImmersiveActivity) {
                int slot = stub instanceof XrImmersiveActivity ? 1
                        : Integer.parseInt(component.substring(prefix.length()));
                if (!XrRuntime.confirmActivitySlot(stub.getFilesDir().getPath(),
                        slot, pkg, profileId, sessionId, component.startsWith(prefix))) {
                    throw new IllegalStateException("Activity reservation does not match selection");
                }
            }
            configureTarget(stub, pkg, apk, libDir, appClass, profileId, pkg,
                    "actstub", true, sessionId, session.imageId);
            if (component.startsWith(prefix)) {
                intent.putExtra("TARGET_SESSION", sessionId).putExtra("TARGET_PROFILE", profileId);
                panelSlot = Integer.parseInt(component.substring(prefix.length()));
            }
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

    public static boolean usesFrameworkPublication() { return XrActivityManager.published(); }

    public static boolean prepareService(Service service, Intent intent) {
        if (service.getClass().getName().startsWith(XrStubRoutes.PANEL_SERVICE))
            return panelSlot > 0 && XrStubRoutes.ownsPanelRequest(service, intent, panelSlot, true)
                    && XrProcessProviders.refresh(intent, XrStubRoutes.sessionId());
        return prepareStubProcess(service, intent, "svcstub");
    }

    private static synchronized boolean prepareReceiver(Context host, Intent envelope) {
        String name = envelope.getComponent() == null ? "" : envelope.getComponent().getClassName();
        if (panelSlot > 0 && name.equals(XrStubRoutes.ACTIVITY + panelSlot))
            return XrStubRoutes.sessionId().equals(extra(envelope, "TARGET_SESSION"));
        if (panelSlot > 0 && name.equals(XrStubRoutes.PANEL_RECEIVER + panelSlot))
            return XrStubRoutes.ownsPanelRequest(host, envelope, panelSlot, false)
                    && XrProcessProviders.refresh(envelope, XrStubRoutes.sessionId());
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
            int actual = XrRuntime.receiverSlot(host.getFilesDir().getPath(),
                    session, pkg, profile, extra(envelope, "TARGET_GUEST_PROCESS"),
                    extra(envelope, "TARGET_RECEIVER_CLASS"), slot, null);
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
        long live = XrRuntime.receiverWorker(host.getFilesDir().getPath(),
                extra(envelope, "TARGET_SESSION"), extra(envelope, "TARGET_PACKAGE"),
                extra(envelope, "TARGET_PROFILE"), extra(envelope, "TARGET_GUEST_PROCESS"), null, null);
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

    // scheduleReceiver posts the same ActivityInfo to the main Handler.
    // Native scheduling cancels rejected deliveries. A message discarded by
    // the looper must not keep its ActivityInfo alive either.
    private static final java.util.Map<android.content.pm.ActivityInfo, OrderedToken> deliveries =
            new java.util.WeakHashMap<>();

    private static void cancelReceiverInfo(android.content.pm.ActivityInfo info) {
        synchronized (deliveries) { deliveries.remove(info); }
    }

    private static native boolean scheduleNextReceiver(android.content.BroadcastReceiver.PendingResult pending,
            android.app.Application app, android.content.pm.ApplicationInfo info, String name,
            Intent intent, String[] remaining, String abortKey);

    // Local identity only. No Binder transaction is sent to this object.
    // The system token is shared by multiple deliveries in the same process.
    static final class OrderedToken extends android.os.Binder {
        final android.app.Application app;
        final Intent original;
        final String[] remaining;
        final String abortKey;
        android.os.IBinder system;
        android.content.BroadcastReceiver.PendingResult pending;

        OrderedToken(android.app.Application app, Intent original, String[] remaining, String abortKey) {
            this.app = app;
            this.original = new Intent(original);
            this.remaining = remaining;
            this.abortKey = abortKey;
        }

        void attach(Object data) throws ReflectiveOperationException {
            java.lang.reflect.Field field = android.content.BroadcastReceiver.PendingResult.class
                    .getDeclaredField("mToken");
            field.setAccessible(true);
            system = (android.os.IBinder) field.get(data);
            pending = (android.content.BroadcastReceiver.PendingResult) data;
            field.set(data, this);
        }

        synchronized boolean advance(boolean abort) {
            if (pending == null) return true;
            android.content.BroadcastReceiver.PendingResult current = pending;
            pending = null;
            if (abort && (original.getFlags() & Intent.FLAG_RECEIVER_NO_ABORT) == 0) return false;
            if (remaining == null || remaining.length == 0) return false;
            try {
                return scheduleNextReceiver(current, app, receiverOwner, remaining[0], original,
                        java.util.Arrays.copyOfRange(remaining, 1, remaining.length), abortKey);
            } catch (RuntimeException | LinkageError error) {
                Log.e(TAG, "Ordered receiver scheduling failed", error);
                return false;
            }
        }
    }

    private static android.content.pm.ApplicationInfo copyReceiverApplication(
            android.content.pm.ApplicationInfo selected, android.content.pm.ApplicationInfo owner) {
        // The installed package can coexist with a private import. Never use
        // its UID or paths for a delivery in the imported worker.
        if (selected.uid != owner.uid || !owner.packageName.equals(selected.packageName)
                || !owner.sourceDir.equals(selected.sourceDir) || !owner.processName.equals(selected.processName)
                || !java.util.Objects.equals(owner.dataDir, selected.dataDir)) selected = owner;
        return new android.content.pm.ApplicationInfo(selected);
    }

    // Observe completed guest exceptions only. Never change the application's
    // context or replace the ReceiverData passed to ActivityThread.
    private static boolean prepareReceiverInfo(Object thread,
            android.app.Application app, android.content.pm.ApplicationInfo ai,
            android.content.pm.ActivityInfo info, Intent intent, String[] remaining, String abortKey) throws ReflectiveOperationException {
        if (!XrStubRoutes.resolveReceiver(app, info, ai)) return false;
        Context base = app.getBaseContext();
        if (!Class.forName("android.app.ContextImpl").isInstance(base)
                || base.getApplicationContext() != app || base.getClassLoader() != app.getClassLoader())
            return false;
        if (receiverOwner != null && receiverOwner != ai) return false;
        OrderedToken continuation = abortKey != null || (remaining != null && remaining.length != 0)
                ? new OrderedToken(app, intent, remaining, abortKey) : null;
        if (receiverOwner == null) observeReceiverMessages(thread, ai);
        synchronized (deliveries) { deliveries.put(info, continuation); }
        return true;
    }

    private static void observeReceiverMessages(Object thread, android.content.pm.ApplicationInfo ai)
            throws ReflectiveOperationException {
        java.lang.reflect.Field h = thread.getClass().getDeclaredField("mH");
        h.setAccessible(true);
        Handler handler = (Handler) h.get(thread);
        java.lang.reflect.Field callback = Handler.class.getDeclaredField("mCallback");
        callback.setAccessible(true);
        Handler.Callback prior = (Handler.Callback) callback.get(handler);
        java.lang.reflect.Field metadata =
                Class.forName("android.app.ActivityThread$ReceiverData").getDeclaredField("info");
        metadata.setAccessible(true);
        Handler.Callback observer = new Handler.Callback() {
            public boolean handleMessage(android.os.Message message) {
                try {
                    android.content.pm.ActivityInfo current = null;
                    OrderedToken token = null;
                    if (metadata.getDeclaringClass().isInstance(message.obj)) {
                        android.content.pm.ActivityInfo info =
                                (android.content.pm.ActivityInfo) metadata.get(message.obj);
                        synchronized (deliveries) {
                            if (deliveries.containsKey(info)) {
                                current = info;
                                token = deliveries.remove(info);
                            }
                        }
                    }
                    if (current == null) return prior != null && prior.handleMessage(message);
                    // A prior callback can synchronously call H.handleMessage
                    // and return true. Its receiver must already own the chain.
                    if (token != null) token.attach(message.obj);
                    try {
                        if (prior == null || !prior.handleMessage(message)) handler.handleMessage(message);
                    } catch (RuntimeException failure) {
                        if (!finishedReceiverFailure(message.obj, failure)) throw failure;
                        Log.e(TAG, "Guest receiver failed after result " + current.name, failure);
                    }
                    return true;
                } catch (ReflectiveOperationException failure) {
                    throw new IllegalStateException(failure);
                }
            }
        };
        callback.set(handler, observer);
        receiverOwner = ai;
    }

    // The reference copies the routed Intent. A flat delivery must retain
    // application extras, but never the private XR routing and provider data.
    private static Intent receiverPayload(Intent envelope) {
        Object nested = envelope.getParcelableExtra("VDSK_ORIG_INTENT");
        if (nested != null) return nested instanceof Intent ? new Intent((Intent) nested) : null;
        Intent payload = new Intent(envelope);
        for (String key : new String[]{"TARGET_PACKAGE", "TARGET_APK", "TARGET_APP_CLASS",
                "TARGET_NATIVE_DIR", "TARGET_PROFILE", "TARGET_SESSION", "TARGET_IMAGE_ID", "TARGET_RECEIVER_CLASS",
                "TARGET_GUEST_PROCESS", "XR_RECEIVER_WORKER", "XR_ORDERED_RECEIVERS", XrStubRoutes.ABORT_KEY, "VDSK_ORIG_INTENT", XrProcessProviders.EXTRA})
            payload.removeExtra(key);
        return payload;
    }

    public static synchronized Intent processBroadcast(Context host, Intent intent, String name,
                                                        int slot, boolean service) {
        boolean panel = panelSlot > 0 && panelSlot == slot;
        if (!panel && sPreparedKey == null) return null;
        return XrStubRoutes.processBroadcast(host, intent, name, slot, service, panel);
    }

    /** Prepares StubReceiverRcvN/SvcN and dispatches the target receiver. */
    public static boolean receive(Context context, Intent envelope,
                               android.content.BroadcastReceiver stub) {
        if (context == null || envelope == null) return false;
        String receiver = extra(envelope, "TARGET_RECEIVER_CLASS");
        if ((receiver == null || receiver.isEmpty())
                && (envelope.getAction() == null || envelope.getAction().isEmpty())) return false;
        if (!prepareReceiver(context, envelope)) return false;
        try {
            Intent original = receiverPayload(envelope);
            if (original == null) return false;
            return XrRuntime.dispatchStubReceiver(context, receiver, original, envelope, stub);
        } catch (RuntimeException | LinkageError error) {
            Log.w(TAG, "Stub receiver dispatch failed for " + receiver, error);
            return false;
        }
    }

    public static boolean awaitReceiverFinish(android.content.BroadcastReceiver stub) {
        return XrActivityManager.observesReceiverFinish() && XrRuntime.receiverFinishMatches(stub, null);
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
        final XrLaunchStatus launch = XrLaunchStatus.active();
        if (launch == null) return;
        if (!ok) {
            XrLaunchStatus.failed(new IllegalStateException("原生宿主创建目标组件失败"));
            return;
        }
        XrLaunchStatus.enter("首个页面已创建");
        if (stub == null || stub.getWindow() == null) return;
        final View decor = stub.getWindow().getDecorView();
        if (decor == null) return;
        final ViewTreeObserver.OnDrawListener listener = new ViewTreeObserver.OnDrawListener() {
            private boolean handled;

            private boolean active() {
                return XrLaunchStatus.active() == launch && !stub.isFinishing() && !stub.isDestroyed();
            }

            @Override public void onDraw() {
                if (handled) return;
                handled = true;
                final Handler main = new Handler(Looper.getMainLooper());
                main.post(() -> {
                    // Android forbids removing this listener inside onDraw.
                    decor.getViewTreeObserver().removeOnDrawListener(this);
                    if (!active()) return;
                    XrLaunchStatus.enter("等待界面响应");
                    main.postDelayed(() -> {
                        if (!active()) return;
                        XrLaunchStatus.enter("界面可交互");
                        main.postDelayed(() -> {
                            if (!active()) return;
                            launch.ready();
                            Log.i(TAG, "Stub launch ready");
                        }, 1500);
                    }, 500);
                });
            }
        };
        decor.getViewTreeObserver().addOnDrawListener(listener);
    }
}
