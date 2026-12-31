// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Service;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.Set;

// Adapted from Sanbuff StubService and 923a288e XrStubRoutes. One real
// Android ServiceRecord per active component, all in the same guest process.
public abstract class GuestService extends Service {
    public static final class A extends GuestService {}
    public static final class B extends GuestService {}
    public static final class C extends GuestService {}
    public static final class D extends GuestService {}

    private static final String[] STUBS = {
        A.class.getName(), B.class.getName(), C.class.getName(), D.class.getName()
    };

    static boolean isStub(String name) {
        for (String stub : STUBS) if (stub.equals(name)) return true;
        return false;
    }

    // Android indexes bindings by ServiceConnection identity. Share one
    // adapter for all private targets of the same connection until unbind.
    static final class Connections {
        private final IdentityHashMap<ServiceConnection, Bridge> active = new IdentityHashMap<>();

        synchronized ServiceConnection bind(ServiceConnection client, ComponentName stub, ComponentName original) {
            if (client == null) throw new IllegalArgumentException("Missing service connection");
            Bridge bridge = active.get(client);
            if (bridge == null) {
                bridge = new Bridge(client);
                active.put(client, bridge);
            }
            if (stub != null) bridge.targets.put(stub, original);
            return bridge;
        }

        synchronized ServiceConnection remove(ServiceConnection client) {
            Bridge bridge = active.remove(client);
            return bridge != null ? bridge : client;
        }

        private static final class Bridge implements ServiceConnection {
            final ServiceConnection client;
            final java.util.concurrent.ConcurrentHashMap<ComponentName, ComponentName> targets =
                    new java.util.concurrent.ConcurrentHashMap<>();
            Bridge(ServiceConnection client) { this.client = client; }
            @Override public void onServiceConnected(ComponentName name, IBinder binder) {
                client.onServiceConnected(targets.getOrDefault(name, name), binder);
            }
            @Override public void onServiceDisconnected(ComponentName name) {
                client.onServiceDisconnected(targets.getOrDefault(name, name));
            }
            @Override public void onBindingDied(ComponentName name) {
                client.onBindingDied(targets.getOrDefault(name, name));
            }
            @Override public void onNullBinding(ComponentName name) {
                client.onNullBinding(targets.getOrDefault(name, name));
            }
        }
    }

    static final class Routes {
        private final String game, host;
        private final Set<String> allowed = new HashSet<>();
        private final HashMap<String, String> assigned = new HashMap<>();

        Routes(PackageInfo info, String host) {
            this.host = host;
            game = info.packageName;
            if (info.services == null) return;
            for (ServiceInfo service : info.services) {
                if (service.enabled && !service.exported && service.permission == null
                        && game.equals(service.packageName)
                        && info.applicationInfo.processName.equals(service.processName)
                        && (service.flags & (ServiceInfo.FLAG_ISOLATED_PROCESS | ServiceInfo.FLAG_EXTERNAL_SERVICE)) == 0
                        && service.getForegroundServiceType() == 0)
                    allowed.add(service.name);
            }
        }

        // Do not reassign a name after stopService: pending bind and teardown
        // callbacks still refer to the original ServiceRecord.
        synchronized Intent route(Intent source, boolean allocate) {
            ComponentName target = source.getComponent();
            if (target == null || !allowed.contains(target.getClassName())
                    || !(target.getPackageName().equals(host) || target.getPackageName().equals(game)))
                return source;
            if (source.getSelector() != null || (source.getPackage() != null
                    && !target.getPackageName().equals(source.getPackage()))
                    || (source.getFlags() & (Intent.FLAG_GRANT_READ_URI_PERMISSION
                    | Intent.FLAG_GRANT_WRITE_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
                    | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION)) != 0) return null;
            String stub = assigned.get(target.getClassName());
            if (stub == null) {
                if (!allocate || assigned.size() == STUBS.length) return null;
                stub = STUBS[assigned.size()];
                assigned.put(target.getClassName(), stub);
            }
            return new Intent(source).setPackage(host).setClassName(host, stub);
        }

        synchronized String target(String stub) {
            for (String name : assigned.keySet()) if (stub.equals(assigned.get(name))) return name;
            return null;
        }
    }

    // No current request (e.g. a sticky restart after process death).
    @Override public IBinder onBind(Intent intent) { return null; }
    @Override public int onStartCommand(Intent intent, int flags, int id) {
        stopSelf(id);
        return START_NOT_STICKY;
    }
}
