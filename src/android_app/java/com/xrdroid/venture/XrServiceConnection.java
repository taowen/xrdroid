// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.content.ServiceConnection;
import android.os.IBinder;

/** Android dispatches system connections. In-process binds retain the guest
 * token and post through the same native registration and callback checks. */
public final class XrServiceConnection implements ServiceConnection {
    final Context host;
    final ServiceConnection client;
    final ComponentName guest;
    private native ComponentName register(String pkg, String service);
    private native boolean finish(boolean accepted, boolean local);
    private static native IBinder reserveLocal(Intent request, boolean allowCreate);
    private static native boolean dispatchLocal(Intent request, IBinder token, boolean bind,
                                                java.util.function.Consumer<IBinder> reply);
    private Intent localRequest;
    private IBinder localToken;

    boolean bindLocal(Intent request, java.util.concurrent.Executor executor, boolean create) {
        IBinder token = reserveLocal(request, create && Looper.myLooper() == Looper.getMainLooper());
        if (token == null) return false;
        localRequest = request;
        localToken = token;
        Handler main = new Handler(Looper.getMainLooper());
        if (main.post(() -> {
            java.util.function.Consumer<IBinder> reply = value -> {
                Runnable callback = () -> publish(value == null ? 4 : 1, value, null);
                if (executor != null) executor.execute(callback);
                else main.post(callback);
            };
            if (!dispatchLocal(request, token, true, reply)) reply.accept(null);
        })) return true;
        dispatchLocal(request, token, true, null);
        localRequest = null;
        localToken = null;
        return false;
    }

    private void disconnect() {
        if (localToken == null) host.unbindService(this);
        else new Handler(Looper.getMainLooper()).post(
                () -> dispatchLocal(localRequest, localToken, false, null));
    }
    private native void publish(int event, IBinder binder, ComponentName actual);
    private static native XrServiceConnection[] detach(Context host, ServiceConnection client);

    XrServiceConnection(Context host, ServiceConnection client, String pkg, String service) {
        this.host = host;
        this.client = java.util.Objects.requireNonNull(client);
        this.guest = register(pkg, service);
    }

    // Preserve the system-supplied component, flags and executor. The adapter
    // only supplies an identity that can be detached with its owning context.
    static boolean bindDirect(Context host, ServiceConnection client,
            java.util.function.Predicate<ServiceConnection> bind) {
        XrServiceConnection registration =
                new XrServiceConnection(host, client, null, null);
        boolean accepted = false;
        try {
            accepted = bind.test(registration);
            return accepted;
        } finally {
            registration.complete(accepted);
        }
    }

    // A direct executor can call unbindService before bindService returns.
    void complete(boolean accepted) {
        if (!finish(accepted, localToken != null) && accepted) {
            try {
                disconnect();
            } catch (IllegalArgumentException ignored) {
                // Android did not retain this registration.
            }
        }
    }

    static boolean release(Context host, ServiceConnection client) {
        return releaseRegistrations(host, java.util.Objects.requireNonNull(client)) >= 0;
    }

    /** Only the retiring Activity's registrations, after guest lifecycle callbacks. */
    public static int releaseHost(Context host) {
        return Math.max(0, releaseRegistrations(java.util.Objects.requireNonNull(host), null));
    }

    // Called only after validating this service worker's lease and exit request.
    public static int releaseWorker() {
        return Math.max(0, releaseRegistrations(null, null));
    }

    private static int releaseRegistrations(Context host, ServiceConnection client) {
        XrServiceConnection[] registrations = detach(host, client);
        if (registrations == null) return -1;
        RuntimeException failure = null;
        for (XrServiceConnection registration : registrations) {
            try {
                registration.disconnect();
            } catch (RuntimeException error) {
                if (failure == null) failure = error;
            }
        }
        if (failure != null) throw failure;
        return registrations.length;
    }

    @Override public void onServiceConnected(ComponentName actual, IBinder binder) {
        publish(1, binder, actual);
    }
    @Override public void onServiceDisconnected(ComponentName actual) { publish(2, null, actual); }
    @Override public void onBindingDied(ComponentName actual) { publish(3, null, actual); }
    @Override public void onNullBinding(ComponentName actual) { publish(4, null, actual); }
}
