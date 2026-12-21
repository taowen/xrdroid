// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.ActivityManager;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import java.lang.ref.WeakReference;
import java.util.HashMap;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import java.util.ArrayList;

/** Only explicit bindings to services declared in this private application are routed. */
final class XrServices {
    private final HashMap<String, ServiceInfo> targets = new HashMap<>();
    private final String host, guest;
    private final XrComponentSlots slots;

    private final XrProcesses processes;

    String allocate(String name) {
        ServiceInfo info = targets.get(name);
        if (!available(info)) throw new IllegalStateException("Unavailable service " + name);
        if (processes.current >= 0) return slots.service(info, processes.index(info));
        synchronized (bindings) {
            return closing ? null : slots.service(info, processes.index(info));
        }
    }

    XrServices(String host, PackageInfo archive, XrComponentSlots slots, XrProcesses processes) {
        this.processes = processes;
        this.host = host;
        this.guest = archive.packageName;
        this.slots = slots;
        if (archive.services != null) for (ServiceInfo service : archive.services)
            targets.put(service.name, service);
        android.util.Log.i("XrGame", "Declared private services: " + targets.size());
    }

    private ServiceInfo classify(Intent intent) {
        ComponentName component = intent.getComponent();
        if (component == null) return null;
        String pkg = component.getPackageName();
        if (!host.equals(pkg) && !guest.equals(pkg)) return null;
        String name = component.getClassName();
        ServiceInfo info = targets.get(name);
        if (info == null && pkg.equals(host)) return null;
        if (!available(info)) throw new SecurityException("Unavailable private service: " + name);
        return info;
    }

    private Intent route(Intent intent, ServiceInfo info, boolean allocate) {
        String slot = allocate ? allocate(info.name) : slots.assigned(info.name);
        if (slot == null) return null;
        Intent routed = new Intent(intent).setClassName(host, slot);
        if (guest.equals(intent.getPackage())) routed.setPackage(host);
        return routed;
    }

    private static boolean available(ServiceInfo info) {
        return info != null && info.enabled && (info.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) == 0;
    }

    // Android keys bindings by the actual context and connection. Don't keep
    // destroyed Activities alive, or interfere with bindings to system services.
    // Android keeps the dispatcher alive until unbind or component teardown.
    // Keep only a weak reference here so an abandoned Activity can be collected.
    private static final class Dispatcher implements ServiceConnection {
        final ServiceConnection client;
        final java.util.concurrent.ConcurrentHashMap<ComponentName, ComponentName> names =
                new java.util.concurrent.ConcurrentHashMap<>();

        Dispatcher(ServiceConnection client) { this.client = client; }
        private ComponentName original(ComponentName name) { return names.getOrDefault(name, name); }

        @Override public void onServiceConnected(ComponentName name, android.os.IBinder binder) {
            client.onServiceConnected(original(name), binder);
        }
        @Override public void onServiceDisconnected(ComponentName name) {
            client.onServiceDisconnected(original(name));
        }
        @Override public void onBindingDied(ComponentName name) { client.onBindingDied(original(name)); }
        @Override public void onNullBinding(ComponentName name) { client.onNullBinding(original(name)); }
    }

    private static final class Binding {
        final WeakReference<Context> owner;
        final WeakReference<Dispatcher> dispatcher;
        final WeakReference<ServiceConnection> connection;
        int inflight;
        boolean registered, released;
        Binding(Context owner, Dispatcher dispatcher) {
            this.owner = new WeakReference<>(owner);
            this.dispatcher = new WeakReference<>(dispatcher);
            this.connection = new WeakReference<>(dispatcher.client);
        }
    }
    private final ArrayList<Binding> bindings = new ArrayList<>();
    // Reserve a request before calling Android, but never hold our lock over Binder.
    // The exit path waits for late completions and undoes their effects.
    private boolean closing;
    private int pending;

    boolean beginClose() {
        synchronized (bindings) {
            if (closing) return false;
            closing = true;
            android.util.Log.i("XrGame", "Closing services: pending=" + pending + " bindings=" + bindings.size());
        }
        slots.workers.closeWorkers();
        return true;
    }

    private boolean reserve() {
        synchronized (bindings) {
            if (closing) return false;
            ++pending;
            return true;
        }
    }

    private void complete() {
        synchronized (bindings) { --pending; }
    }

    ComponentName start(Context owner, Intent source, boolean foreground) {
        ServiceInfo info = classify(source);
        if (info == null) return foreground ? owner.startForegroundService(source) : owner.startService(source);
        if (!reserve()) return null;
        try {
            Intent target = route(source, info, true);
            if (target == null) return null;
            ComponentName started = foreground ? owner.startForegroundService(target) : owner.startService(target);
            if (started == null) return null;
            synchronized (bindings) {
                if (!closing) return source.getComponent();
            }
            owner.stopService(target);
            return null;
        } finally {
            complete();
        }
    }

    boolean stop(Context owner, Intent source) {
        ServiceInfo info = classify(source);
        Intent target = info == null ? source : route(source, info, false);
        return target != null && owner.stopService(target);
    }

    interface BindRequest { boolean execute(Intent target, ServiceConnection callback); }

    // Called under bindings. One Android unbind releases all requests made
    // with the same context/connection pair, including concurrent requests.
    private Binding find(Context owner, ServiceConnection connection) {
        bindings.removeIf(b -> b.owner.get() == null || b.connection.get() == null);
        for (Binding b : bindings) {
            if (b.owner.get() == owner && b.connection.get() == connection) return b;
        }
        return null;
    }

    boolean bind(Context owner, Intent source, ServiceConnection connection, BindRequest request) {
        ServiceInfo info = classify(source);
        if (connection == null) throw new IllegalArgumentException("Missing ServiceConnection");
        Binding binding;
        Dispatcher dispatcher;
        synchronized (bindings) {
            binding = find(owner, connection);
            dispatcher = binding == null ? null : binding.dispatcher.get();
            if (dispatcher == null) {
                dispatcher = new Dispatcher(connection);
                binding = new Binding(owner, dispatcher);
                bindings.add(binding);
            }
            if (closing || binding.released) {
                binding.released = true;
                return false;
            }
            ++binding.inflight;
            ++pending;
        }
        boolean returned = false;
        try {
            Intent target = info == null ? source : route(source, info, true);
            if (target == null) return false;
            if (info != null) dispatcher.names.put(target.getComponent(), source.getComponent());
            boolean bound = request.execute(target, dispatcher);
            returned = true;
            synchronized (bindings) { return bound && !closing && !binding.released; }
        } finally {
            boolean detach;
            synchronized (bindings) {
                // Even a false result may have registered a framework dispatcher.
                binding.registered |= returned;
                --binding.inflight;
                detach = (closing || binding.released) && release(binding);
                if (!closing && binding.inflight == 0 && !binding.registered) bindings.remove(binding);
            }
            try {
                if (detach) detach(binding);
            } finally { complete(); }
        }
    }

    // Claim the single unbind under the lock, then issue it outside the lock.
    private boolean release(Binding binding) {
        binding.released = true;
        if (binding.inflight != 0 || !binding.registered) return false;
        binding.registered = false;
        return true;
    }

    void unbind(Context owner, ServiceConnection connection) {
        Binding binding;
        synchronized (bindings) {
            binding = find(owner, connection);
            if (binding != null) {
                if (!release(binding)) return;
                if (!closing) bindings.remove(binding);
                ++pending;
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

    void disconnect() {
        ArrayList<Binding> claimed = new ArrayList<>();
        synchronized (bindings) {
            closing = true;
            for (Binding b : bindings) if (release(b)) claimed.add(b);
        }
        for (Binding b : claimed) detach(b);
    }

    @SuppressWarnings("deprecation") // Since API 26 only our own services are returned.
    boolean running(Context context, boolean stop) {
        boolean active = slots.workers.waitingForWorkers();
        synchronized (bindings) { active |= pending != 0; }
        ActivityManager manager = context.getSystemService(ActivityManager.class);
        for (ActivityManager.RunningServiceInfo info : manager.getRunningServices(Integer.MAX_VALUE)) {
            if (!host.equals(info.service.getPackageName()) || !info.service.getClassName().startsWith(XrComponentSlots.SERVICE))
                continue;
            if (stop && info.started) context.stopService(new Intent().setComponent(info.service));
            active |= info.started || info.clientCount > 0 || info.restarting != 0;
        }
        synchronized (bindings) { return active || pending != 0; }
    }

    Intent deliver(Intent intent) {
        if (intent == null) return null; // START_STICKY restart
        ComponentName target = intent.getComponent();
        if (target == null || !host.equals(target.getPackageName())
                || !target.getClassName().startsWith(XrComponentSlots.SERVICE)) return intent;
        String name = slots.target(target.getClassName());
        if (!available(targets.get(name))) throw new IllegalStateException("Expired private service " + target);
        return new Intent(intent).setClassName(host, name);
    }

    String resolve(String slot) throws ClassNotFoundException {
        String name = slots.target(slot);
        if (!available(targets.get(name))) throw new ClassNotFoundException("Expired private service " + slot);
        return name;
    }
}
