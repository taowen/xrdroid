// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import java.lang.ref.WeakReference;
import java.util.concurrent.Executor;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import java.util.ArrayList;
import java.util.Collections;

/** Android may recreate a slot without a start Intent. Derive the same mapping
 * from the pinned APK in every process, independent of bind/start/stop order. */
final class XrServices {
    static final String PREFIX = "com.xrdroid.venture.XrService";
    private final ArrayList<String> targets = new ArrayList<>();
    private final String host;
    private final PackageInfo archive;

    XrServices(String host, PackageInfo archive) {
        this.host = host;
        this.archive = archive;
        if (archive.services != null) for (ServiceInfo service : archive.services) {
            if (service.enabled && (service.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) == 0)
                targets.add(service.name);
        }
        Collections.sort(targets);
        android.util.Log.i("XrGame", "Declared private services: " + targets.size());
    }

    Intent route(Intent intent) {
        ComponentName component = intent.getComponent();
        if (component == null) return intent;
        String pkg = component.getPackageName();
        if (!host.equals(pkg) && !archive.packageName.equals(pkg)) return intent;
        String name = component.getClassName();
        int slot = Collections.binarySearch(targets, name);
        if (slot >= 0 && slot < XrSlots.COUNT)
            return new Intent(intent).setClassName(host, PREFIX + slot);
        if (pkg.equals(host) && slot < 0) {
            if (archive.services != null) for (ServiceInfo service : archive.services)
                if (name.equals(service.name)) throw new SecurityException("Unavailable private service: " + name);
            return intent;
        }
        throw new SecurityException("Unmapped private service: " + name);
    }

    // Android keys bindings by the actual context and connection. Don't keep
    // destroyed Activities alive, or interfere with bindings to system services.
    private static final class Binding {
        final WeakReference<Context> owner;
        final WeakReference<ServiceConnection> connection;
        Binding(Context owner, ServiceConnection connection) {
            this.owner = new WeakReference<>(owner);
            this.connection = new WeakReference<>(connection);
        }
    }
    private final ArrayList<Binding> bindings = new ArrayList<>();
    private boolean closing;

    boolean bind(Context owner, Intent source, ServiceConnection connection, int flags, Executor executor) {
        Intent target = route(source);
        boolean internal = target != source;
        synchronized (bindings) {
            if (internal && closing) return false;
        }
        boolean bound = executor == null ? owner.bindService(target, connection, flags)
                : owner.bindService(target, flags, executor, connection);
        if (!bound || !internal) return bound;
        synchronized (bindings) {
            if (!closing) {
                forget(owner, connection);
                bindings.add(new Binding(owner, connection));
                return true;
            }
        }
        owner.unbindService(connection);
        return false;
    }

    void forget(Context owner, ServiceConnection connection) {
        synchronized (bindings) {
            bindings.removeIf(b -> b.owner.get() == null || b.connection.get() == null
                    || (b.owner.get() == owner && b.connection.get() == connection));
        }
    }

    void disconnect() {
        ArrayList<Binding> pending;
        synchronized (bindings) {
            closing = true;
            pending = new ArrayList<>(bindings);
            bindings.clear();
        }
        for (Binding binding : pending) {
            Context owner = binding.owner.get();
            ServiceConnection connection = binding.connection.get();
            if (owner == null || connection == null) continue;
            try { owner.unbindService(connection); }
            catch (IllegalArgumentException ignored) { /* Android already detached this component. */ }
        }
    }

    @SuppressWarnings("deprecation") // Since API 26 only our own services are returned.
    boolean running(Context context, boolean stop) {
        boolean active = false;
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        for (ActivityManager.RunningServiceInfo info : manager.getRunningServices(Integer.MAX_VALUE)) {
            if (!host.equals(info.service.getPackageName()) || !info.service.getClassName().startsWith(PREFIX))
                continue;
            if (stop && info.started) context.stopService(new Intent().setComponent(info.service));
            active |= info.started || info.clientCount > 0 || info.restarting != 0;
        }
        return active;
    }

    String resolve(String slot) throws ClassNotFoundException {
        int index = Integer.parseInt(slot.substring(PREFIX.length()));
        if (index < 0 || index >= targets.size() || index >= XrSlots.COUNT)
            throw new ClassNotFoundException("Expired private service " + slot);
        return targets.get(index);
    }
}
