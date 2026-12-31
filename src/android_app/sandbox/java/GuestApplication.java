// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Handler;
import java.io.File;

/** Used only for games declaring the framework's default Application. */
public final class GuestApplication extends Application {
    private GuestReceiver.Routes routes;
    private GuestService.Routes services;
    private final GuestService.Connections connections = new GuestService.Connections();

    // ActivityThread.handleReceiver expects the framework context here.
    // ContextWrapper delegates file operations through its attached base,
    // so exposing the original context does not change Application storage.
    @Override public Context getBaseContext() {
        Context attached = super.getBaseContext();
        return attached instanceof XrStubContext ? ((XrStubContext) attached).getBaseContext() : attached;
    }

    @Override protected void attachBaseContext(Context base) {
        super.attachBaseContext(XrStubContext.forGame(base));
        File build = GameStore.active(base.getFilesDir());
        PackageInfo info = base.getPackageManager().getPackageArchiveInfo(
                new File(build, "base.apk").getPath(), PackageManager.GET_RECEIVERS | PackageManager.GET_SERVICES);
        if (info == null || !build.getParentFile().getName().equals(info.packageName))
            throw new IllegalStateException("Invalid game receiver manifest");
        routes = new GuestReceiver.Routes(info, base.getPackageName());
        services = new GuestService.Routes(info, base.getPackageName());
    }

    // Called by GuestFactory across the application class-loader boundary.
    public String serviceTarget(String stub) {
        return services.target(stub);
    }

    @Override public ComponentName startService(Intent source) {
        Intent request = services.route(source, true);
        if (request == null) return null;
        ComponentName started = super.startService(request);
        return started == null || request == source ? started : source.getComponent();
    }

    @Override public boolean stopService(Intent source) {
        Intent request = services.route(source, false);
        return request != null && super.stopService(request);
    }

    @Override public boolean bindService(Intent source, ServiceConnection connection, int flags) {
        Intent request = services.route(source, true);
        if (request == null) return false;
        ServiceConnection bridge = connections.bind(connection,
                request == source ? null : request.getComponent(), source.getComponent());
        return super.bindService(request, bridge, flags);
    }

    @Override public boolean bindService(Intent source, int flags, java.util.concurrent.Executor executor,
                                         ServiceConnection connection) {
        Intent request = services.route(source, true);
        if (request == null) return false;
        ServiceConnection bridge = connections.bind(connection,
                request == source ? null : request.getComponent(), source.getComponent());
        return super.bindService(request, flags, executor, bridge);
    }

    @Override public void unbindService(ServiceConnection connection) {
        super.unbindService(connections.remove(connection));
    }

    // XrStubContext (923a288e) send variants. Preserve Android's permission
    // checks, caller-supplied result handler and original Intent instance.
    @Override public void sendBroadcast(Intent intent) {
        super.sendBroadcast(routes.route(intent));
    }

    @Override public void sendBroadcast(Intent intent, String permission) {
        super.sendBroadcast(routes.route(intent), permission);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission) {
        super.sendOrderedBroadcast(routes.route(intent), permission);
    }

    @Override public void sendOrderedBroadcast(Intent intent, String permission, BroadcastReceiver result,
                                               Handler handler, int code, String data, Bundle extras) {
        super.sendOrderedBroadcast(routes.route(intent), permission, result, handler, code, data, extras);
    }
}
