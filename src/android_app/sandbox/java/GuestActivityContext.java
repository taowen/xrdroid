// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import java.util.concurrent.Executor;

/**
 * Wraps a guest Activity's base Context to route explicit broadcasts, services,
 * and secondary Activity launches through Venture's private :stub1 components
 * and default API 33+ receivers to RECEIVER_NOT_EXPORTED.
 */
final class GuestActivityContext extends ContextWrapper {
    private final GuestFactory.JavaGuest guest;

    GuestActivityContext(Context base, GuestFactory.JavaGuest guest) {
        super(base);
        this.guest = guest;
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
        if (Build.VERSION.SDK_INT >= 33 && receiver != null)
            return super.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED);
        return super.registerReceiver(receiver, filter);
    }

    @Override public Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter,
                                             String broadcastPermission, Handler scheduler) {
        if (Build.VERSION.SDK_INT >= 33 && receiver != null)
            return super.registerReceiver(receiver, filter, broadcastPermission, scheduler,
                    Context.RECEIVER_NOT_EXPORTED);
        return super.registerReceiver(receiver, filter, broadcastPermission, scheduler);
    }

    @Override public void sendBroadcast(Intent intent) {
        super.sendBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent);
    }

    @Override public void sendBroadcast(Intent intent, String permission) {
        super.sendBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent, permission);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        super.sendOrderedBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent, permission);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission, BroadcastReceiver result,
                                               Handler handler, int code, String data, Bundle extras) {
        super.sendOrderedBroadcast(guest.receivers != null ? guest.receivers.route(intent) : intent,
                permission, result, handler, code, data, extras);
    }

    @Override public ComponentName startService(Intent source) {
        if (guest.services == null) return super.startService(source);
        Intent request = guest.services.route(source, true);
        if (request == null) return null;
        ComponentName started = super.startService(request);
        return started == null || request == source ? started : source.getComponent();
    }

    @Override public boolean stopService(Intent source) {
        if (guest.services == null) return super.stopService(source);
        Intent request = guest.services.route(source, false);
        return request != null && super.stopService(request);
    }

    @Override public boolean bindService(Intent source, ServiceConnection connection, int flags) {
        if (guest.services == null) return super.bindService(source, connection, flags);
        Intent request = guest.services.route(source, true);
        if (request == null) return false;
        ServiceConnection bridge = guest.connections.bind(connection,
                request == source ? null : request.getComponent(), source.getComponent());
        return super.bindService(request, bridge, flags);
    }

    @Override public boolean bindService(Intent source, int flags,
                                         Executor executor, ServiceConnection connection) {
        if (guest.services == null) return super.bindService(source, flags, executor, connection);
        Intent request = guest.services.route(source, true);
        if (request == null) return false;
        ServiceConnection bridge = guest.connections.bind(connection,
                request == source ? null : request.getComponent(), source.getComponent());
        return super.bindService(request, flags, executor, bridge);
    }

    @Override public void unbindService(ServiceConnection connection) {
        super.unbindService(guest.connections.remove(connection));
    }

    @Override public void startActivity(Intent intent) {
        super.startActivity(guest.activities != null ? guest.activities.route(intent) : intent);
    }

    @Override public void startActivity(Intent intent, Bundle options) {
        super.startActivity(guest.activities != null ? guest.activities.route(intent) : intent, options);
    }
}
