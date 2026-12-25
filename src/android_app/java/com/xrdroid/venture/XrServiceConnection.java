// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;

/** Guest component names for host-originated fixture connections. */
public final class XrServiceConnection implements ServiceConnection {
    final Context host;
    final ServiceConnection client;
    final ComponentName guest;
    private native ComponentName register(String pkg, String service);
    private native boolean finish(boolean accepted);
    private static native IBinder reserveLocal(Intent request, boolean allowCreate);
    private static native boolean dispatchLocal(Intent request, IBinder token, boolean bind,
                                                java.util.function.Consumer<IBinder> reply);
    private native void publish(int event, IBinder binder, ComponentName actual);

    private static native XrServiceConnection[] detach(Context host, Object client);

    XrServiceConnection(Context host, ServiceConnection client, String pkg, String service) {
        this.host = host;
        this.client = java.util.Objects.requireNonNull(client);
        this.guest = register(pkg, service);
    }

    // A direct executor can call unbindService before bindService returns.
    void complete(boolean accepted) {
        if (!finish(accepted) && accepted) {
            try {
                host.unbindService(this);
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

    private static int releaseRegistrations(Context host, Object client) {
        XrServiceConnection[] registrations = detach(host, client);
        if (registrations == null) return -1;
        RuntimeException failure = null;
        for (XrServiceConnection registration : registrations) {
            try {
                registration.host.unbindService(registration);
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
