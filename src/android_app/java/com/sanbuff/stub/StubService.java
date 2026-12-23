// SPDX-License-Identifier: GPL-3.0-or-later
package com.sanbuff.stub;

import android.app.Service;
import android.content.Intent;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import com.sanbuff.virtual.VApp;
import com.xrdroid.venture.XrStubRuntime;
import java.util.Map;

/** One Android service per guest process. Synchronous binds may arrive on a guest worker. */
public class StubService extends Service {
    private volatile boolean destroyed;
    // ActivityThread removes the mServices entry before onDestroy.
    private volatile IBinder registeredToken;
    private int lastHostStartId;  // main looper, shared by all classes in this stub

    // The monitor owns the command. Java only transfers its sequence to Android's main looper.
    private static boolean postPoolStop(long sequence) {
        return new Handler(Looper.getMainLooper()).post(() -> {
            if (sequence != -1) {
                consumePoolStop(sequence);
                return;
            }
            if (!advanceExit(1, 2)) return;
            int state = 4;
            try {
                int count = com.xrdroid.venture.XrServiceConnection.releaseWorker();
                Log.i("XrGame", "Service worker released connections=" + count);
                state = 3;
            } catch (RuntimeException error) {
                Log.w("XrGame", "Worker connection cleanup failed", error);
            } finally {
                acknowledgeExit(state, 4);
            }
        });
    }

    private static native boolean advanceExit(int from, int to);
    private static void acknowledgeExit(int state, int retries) {
        if (!advanceExit(2, state) && retries > 0)
            new Handler(Looper.getMainLooper()).postDelayed(
                    () -> acknowledgeExit(state, retries - 1), 25);
    }
    private static native void consumePoolStop(long sequence);

    private native boolean hasTargets(IBinder registration);

    // The target STOP is already queued. Wait for its onDestroy before
    // deciding whether to release the Android start of this registration.
    private void checkIdleAfterStop() {
        final int id = lastHostStartId;
        final IBinder registration = registeredToken;
        if (destroyed || id <= 0 || registration == null) return;
        new Handler(Looper.getMainLooper()).post(() -> {
            if (destroyed || id != lastHostStartId || registration != registeredToken
                    || hasTargets(registration)) return;
            boolean accepted = stopSelfResult(id);
            Log.i("XrGame", "Idle stub stop id=" + id + " accepted=" + accepted);
            if (accepted && lastHostStartId == id) lastHostStartId = 0;
        });
    }

    // ActivityThread supplies its live Service instances to the native start
    // dispatcher. Only the explicitly addressed stub may own this envelope.
    private static Object[] findOwner(Map<?, ?> services, Intent intent) {
        if (services == null || intent.getComponent() == null
                || Looper.myLooper() != Looper.getMainLooper()) return null;
        String name = intent.getComponent().getClassName();
        for (Map.Entry<?, ?> entry : services.entrySet()) {
            Object candidate = entry.getValue();
            Object token = entry.getKey();
            if (!(token instanceof IBinder) || !(candidate instanceof StubService)
                    || !name.equals(candidate.getClass().getName())) continue;
            StubService owner = (StubService) candidate;
            if (owner.destroyed || !intent.getComponent().getPackageName().equals(owner.getPackageName())
                    || !XrStubRuntime.prepareService(owner, intent)) return null;
            // Preparation can reenter application code. Never pair a retired
            // instance with a replacement registered against the same key.
            if (owner.destroyed || services.get(token) != owner) return null;
            owner.registeredToken = (IBinder) token;
            return new Object[] {owner, token};
        }
        return null;
    }

    private native void unbindTarget(Intent request);
    private native void retireOwner(IBinder registration);
    private native IBinder beginBinding(Intent envelope, IBinder registration);
    private native boolean finishBinding(Intent envelope, IBinder token,
            java.util.function.Consumer<IBinder> reply);
    private static native void bindingBarrier(IBinder token, Intent request);
    private static boolean postBindingBarrier(IBinder token, Intent request) {
        return new Handler(Looper.getMainLooper()).post(() -> bindingBarrier(token, request));
    }

    private Intent pendingPublication;
    // Only covers cancellation between CREATE and the posted BIND.
    // BindingTable owns all client membership once the queue accepts BIND.
    private final java.util.HashSet<String> pendingBinds = new java.util.HashSet<>();

    @Override public IBinder onBind(Intent intent) {
        pendingPublication = null;
        if (destroyed || intent == null || intent.getIdentifier() == null
                || intent.getIdentifier().isEmpty() || intent.getComponent() == null
                || !getClass().getName().equals(intent.getComponent().getClassName())
                || !getPackageName().equals(intent.getComponent().getPackageName())
                || Looper.myLooper() != Looper.getMainLooper()) return null;
        if (XrStubRuntime.prepareService(this, intent) && XrStubRuntime.usesFrameworkPublication())
            pendingPublication = intent;
        return null;
    }

    // Complete Android's original publishService once the guest BIND returns.
    // The client receives the actual guest Binder, including a null result.
    public boolean publishBinding(IBinder registration, Intent request,
            java.util.function.Consumer<IBinder> publish) {
        if (destroyed || registration == null || request == null || request != pendingPublication
                || Looper.myLooper() != Looper.getMainLooper()) return false;
        pendingPublication = null;
        String key = request.getIdentifier();
        Intent copy = new Intent(request);
        IBinder token = beginBinding(copy, registration);
        if (token == null) return false;
        registeredToken = registration;
        pendingBinds.add(key);
        if (new Handler(Looper.getMainLooper()).post(() -> {
            boolean live = pendingBinds.remove(key) && !destroyed;
            if (!finishBinding(copy, token, live ? publish : null)) publish.accept(null);
        })) return true;
        pendingBinds.remove(key);
        finishBinding(copy, token, null);
        return false;
    }

    @Override public boolean onUnbind(Intent intent) {
        String key = intent == null ? null : intent.getIdentifier();
        if (!destroyed && key != null && !key.isEmpty() && !pendingBinds.remove(key)) {
            try {
                unbindTarget(intent);
            } catch (RuntimeException | LinkageError error) {
                Log.e("XrGame", "Service unbind failed", error);
            }
        }
        return false;
    }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (destroyed || intent == null) return START_NOT_STICKY;
        boolean main = Looper.myLooper() == Looper.getMainLooper();
        Log.i("XrGame", "Stub start received id=" + startId + " main=" + main
                + " class=" + intent.getStringExtra("TARGET_SERVICE_CLASS"));
        if (!main) {
            // ActivityThread.mServices is owned by the main looper. Never block
            // the calling worker waiting for the guest's main thread.
            Intent copy = new Intent(intent);
            if (!new Handler(Looper.getMainLooper()).post(() -> {
                if (destroyed) return;
                if (Looper.myLooper() != Looper.getMainLooper()) {
                    Log.e("XrGame", "Stub start rerouted off main id=" + startId);
                    return;
                }
                onStartCommand(copy, flags, startId);
            })) Log.e("XrGame", "Stub start rejected by looper id=" + startId);
            return START_NOT_STICKY;
        }
        lastHostStartId = startId;
        // Register START before ActivityThread reports the host startId.
        // A pending client Binder request must not delay this transaction.
        try {
            Object value = VApp.nativeExc(VApp.NC_STUB_SVC_ARGS, this, intent, startId);
            if (value instanceof Integer) return (Integer) value;
        } catch (RuntimeException | LinkageError error) {
            Log.e("StubService", "Service command failed", error);
        }
        return START_NOT_STICKY;
    }

    @Override public void onDestroy() {
        destroyed = true;
        pendingPublication = null;
        pendingBinds.clear();
        try {
            // ActivityThread reports STOP after onDestroy. Give that transaction
            // the first chance to retire the actual registration.
            Runnable fallback = () -> {
                try {
                    retireOwner(registeredToken);
                } catch (RuntimeException | LinkageError error) {
                    Log.e("XrGame", "Service retirement failed", error);
                }
            };
            if (!new Handler(Looper.getMainLooper()).post(fallback)) fallback.run();
        }
        finally { super.onDestroy(); }
    }
}
