// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageInfo;
import android.content.pm.ResolveInfo;
import android.content.pm.ServiceInfo;
import java.lang.ref.WeakReference;
import java.util.ArrayList;
import java.util.List;

/** Route explicit and package-scoped services within the current import. */
final class XrServices {
    final XrIntentFilters<ServiceInfo> filters;
    private final String host, guest;
    private final XrComponentSlots slots;

    private final XrProcesses processes;

    String allocate(String name) {
        ServiceInfo info = filters.declared(name);
        if (!available(info)) throw new IllegalStateException("Unavailable service " + name);
        if (processes.current >= 0) return slots.service(info, processes.index(info));
        synchronized (bindings) {
            return XrRuntime.servicesClosing() ? null : slots.service(info, processes.index(info));
        }
    }

    XrServices(String host, PackageInfo archive, XrComponentSlots slots, XrProcesses processes) {
        this.processes = processes;
        this.host = host;
        this.guest = archive.packageName;
        this.slots = slots;
        filters = new XrIntentFilters<>(XrComponents.Kind.SERVICE, archive.services);
    }

    private ServiceInfo classify(Context owner, Intent intent) {
        ComponentName component = intent.getComponent();
        String pkg = component == null ? intent.getPackage() : component.getPackageName();
        if (!host.equals(pkg) && !guest.equals(pkg)) return null;
        ServiceInfo info;
        if (component != null) {
            info = filters.declared(component.getClassName());
        } else {
            String mime = intent.resolveTypeIfNeeded(owner.getContentResolver());
            List<ResolveInfo> matches = filters.query(intent, mime, 0);
            if (matches.isEmpty()) return null;
            info = matches.get(0).serviceInfo;
        }
        if (info == null && pkg.equals(host)) return null;
        if (!available(info)) throw new SecurityException("Unavailable private service: " + intent);
        return info;
    }

    // A miss in the archive must not start a separately installed copy.
    private boolean missing(ServiceInfo info, Intent intent) {
        return info == null && guest.equals(intent.getPackage());
    }

    private static ComponentName original(Intent source, ServiceInfo info) {
        return source.getComponent() != null ? source.getComponent() : new ComponentName(info.packageName, info.name);
    }

    private Intent route(Intent intent, ServiceInfo info, boolean allocate) {
        String slot = allocate ? allocate(info.name) : slots.assigned(info.name);
        if (slot == null) return null;
        return XrComponentFactory.routeComponent(intent, slot, info.name);
    }

    private static final java.util.HashSet<String> isolatedWarned = new java.util.HashSet<>();

    private static boolean available(ServiceInfo info) {
        if (info == null || !info.enabled) return false;
        // Isolated-process services are hosted in the regular same-UID worker
        // slot: guest code works, but Android's isolated UID cannot be
        // reproduced without a manifest-declared isolated host service.
        // Report the degradation once per service instead of silently
        // downgrading or spamming logcat.
        if ((info.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) {
            boolean warn;
            synchronized (isolatedWarned) { warn = isolatedWarned.add(info.name); }
            if (warn) android.util.Log.w("XrGame",
                    "Isolated service degraded to shared-UID worker: " + info.name);
        }
        return true;
    }

    // Android holds the dispatcher until unbind or teardown. A new bind after
    // unbind gets a separate dispatcher, even while an old Binder call returns.
    private static final class Dispatcher implements ServiceConnection {
        final long id;
        final ServiceConnection client;
        final java.util.concurrent.ConcurrentHashMap<ComponentName, ComponentName> names =
                new java.util.concurrent.ConcurrentHashMap<>();

        Dispatcher(long id, ServiceConnection client) { this.id = id; this.client = client; }
        private ComponentName original(ComponentName name) { return names.getOrDefault(name, name); }

        @Override public void onServiceConnected(ComponentName name, android.os.IBinder binder) {
            if (XrRuntime.bindingActive(id)) client.onServiceConnected(original(name), binder);
        }
        @Override public void onServiceDisconnected(ComponentName name) {
            if (XrRuntime.bindingActive(id)) client.onServiceDisconnected(original(name));
        }
        @Override public void onBindingDied(ComponentName name) { if (XrRuntime.bindingActive(id)) client.onBindingDied(original(name)); }
        @Override public void onNullBinding(ComponentName name) { if (XrRuntime.bindingActive(id)) client.onNullBinding(original(name)); }
    }

    private static final class Binding {
        final WeakReference<Context> owner;
        final WeakReference<Dispatcher> dispatcher;
        final WeakReference<ServiceConnection> connection;
        final long id;
        Binding(Context owner, Dispatcher dispatcher) {
            id = dispatcher.id;
            this.owner = new WeakReference<>(owner);
            this.dispatcher = new WeakReference<>(dispatcher);
            this.connection = new WeakReference<>(dispatcher.client);
        }
    }
    private final ArrayList<Binding> bindings = new ArrayList<>();
    // Reserve a request before calling Android, but never hold our lock over Binder.
    // The exit path waits for late completions and undoes their effects.
    private Runnable drained;

    boolean beginClose(String session) {
        synchronized (bindings) {
            if (!XrRuntime.requestExit(session)) return false;
            android.util.Log.i("XrGame", "Closing services: pending=" + XrRuntime.pendingServices() + " bindings=" + bindings.size());
        }
        slots.workers.closeWorkers();
        return true;
    }

    private void complete() {
        Runnable notify;
        synchronized (bindings) {
            if (!XrRuntime.completeService()) return;
            notify = drained;
            drained = null;
        }
        if (notify != null) notify.run();
    }

    ComponentName start(Context owner, Intent source, boolean foreground) {
        ServiceInfo info = classify(owner, source);
        if (missing(info, source)) return null;
        if (info == null) return foreground ? owner.startForegroundService(source) : owner.startService(source);
        if (!XrRuntime.reserveStart()) return null;
        try {
            Intent target = route(source, info, true);
            if (target == null) return null;
            ComponentName started = foreground ? owner.startForegroundService(target) : owner.startService(target);
            if (started == null) return null;
            synchronized (bindings) {
                if (!XrRuntime.servicesClosing()) return original(source, info);
            }
            owner.stopService(target);
            return null;
        } finally {
            complete();
        }
    }

    boolean stop(Context owner, Intent source) {
        ServiceInfo info = classify(owner, source);
        if (missing(info, source)) return false;
        Intent target = info == null ? source : route(source, info, false);
        return target != null && owner.stopService(target);
    }

    interface BindRequest { boolean execute(Intent target, ServiceConnection callback); }

    // Called under bindings. One Android unbind releases all requests made
    // with the same context/connection pair, including concurrent requests.
    private Binding find(Context owner, ServiceConnection connection) {
        bindings.removeIf(b -> {
            if (b.owner.get() != null && b.dispatcher.get() != null) return false;
            XrRuntime.bindingCollected(b.id);
            return true;
        });
        for (Binding b : bindings) {
            if (b.owner.get() == owner && b.connection.get() == connection) return b;
        }
        return null;
    }

    boolean bind(Context owner, Intent source, ServiceConnection connection, BindRequest request) {
        ServiceInfo info = classify(owner, source);
        if (missing(info, source)) return false;
        if (connection == null) throw new IllegalArgumentException("Missing ServiceConnection");
        Binding binding;
        Dispatcher dispatcher;
        synchronized (bindings) {
            binding = find(owner, connection);
            dispatcher = binding == null ? null : binding.dispatcher.get();
            long id = XrRuntime.beginBind(dispatcher == null ? 0 : dispatcher.id);
            if (id == 0) return false;
            if (dispatcher == null) {
                dispatcher = new Dispatcher(id, connection);
                binding = new Binding(owner, dispatcher);
                bindings.add(binding);
            }
        }
        boolean returned = false;
        try {
            Intent target = info == null ? source : route(source, info, true);
            if (target == null || !XrRuntime.bindingActive(binding.id)) return false;
            if (info != null) dispatcher.names.put(target.getComponent(), original(source, info));
            boolean bound = request.execute(target, dispatcher);
            returned = true;
            return bound && XrRuntime.bindingActive(binding.id);
        } finally {
            int action;
            synchronized (bindings) {
                action = XrRuntime.finishBind(binding.id, returned);
                if (action != XrRuntime.RETAIN) bindings.remove(binding);
            }
            try {
                if (action == XrRuntime.DETACH) detach(binding);
            } finally { complete(); }
        }
    }

    void unbind(Context owner, ServiceConnection connection) {
        Binding binding;
        synchronized (bindings) {
            binding = find(owner, connection);
            if (binding != null) {
                bindings.remove(binding);
                if (!XrRuntime.releaseBinding(binding.id, true)) return;
            } else if (XrRuntime.servicesClosing()) {
                return;
            }
        }
        if (binding == null) {
            owner.unbindService(connection);
            return;
        }
        try {
            Dispatcher dispatcher = binding.dispatcher.get();
            if (dispatcher != null) owner.unbindService(dispatcher);
        } finally { complete(); }
    }

    private static void detach(Binding binding) {
        Context owner = binding.owner.get();
        ServiceConnection connection = binding.dispatcher.get();
        if (owner == null || connection == null) return;
        try { owner.unbindService(connection); }
        catch (IllegalArgumentException ignored) { /* The owning component was already destroyed. */ }
    }

    void disconnect(Runnable onDrained) {
        ArrayList<Binding> claimed = new ArrayList<>();
        synchronized (bindings) {
            for (Binding b : bindings) if (XrRuntime.releaseBinding(b.id, false)) claimed.add(b);
            bindings.clear();
        }
        for (Binding b : claimed) detach(b);
        if (onDrained == null) return;
        synchronized (bindings) {
            if (XrRuntime.pendingServices() != 0) {
                drained = onDrained;
                return;
            }
        }
        onDrained.run();
    }

    @SuppressWarnings("deprecation") // Since API 26 only our own services are returned.
    boolean running(Context context, boolean stop) {
        boolean active = slots.workers.waitingForWorkers();
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        for (ActivityManager.RunningServiceInfo info : manager.getRunningServices(Integer.MAX_VALUE)) {
            if (!host.equals(info.service.getPackageName()) || !info.service.getClassName().startsWith(XrComponentSlots.SERVICE))
                continue;
            if (stop && info.started) context.stopService(new Intent().setComponent(info.service));
            active |= info.started || info.clientCount > 0 || info.restarting != 0;
        }
        return active;
    }

    String resolve(String slot) throws ClassNotFoundException {
        String name = slots.target(slot);
        if (!available(filters.declared(name))) throw new ClassNotFoundException("Expired private service " + slot);
        return name;
    }
}
