// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.AppComponentFactory;
import android.app.Service;
import android.content.Intent;
import android.content.ComponentName;
import android.content.ServiceConnection;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import java.util.HashSet;

/** Exercise Android Intent and factory semantics without starting a system service. */
public final class ServiceRoutesTest {
    private static final String GAME = "org.example.game", HOST = "org.example.host";

    public static final class Example extends Service {
        @Override public IBinder onBind(Intent intent) { return null; }
    }

    private static void check(boolean ok) {
        if (!ok) throw new AssertionError();
    }

    public static void main(String[] args) throws Exception {
        PackageInfo info = new PackageInfo();
        info.packageName = GAME;
        info.applicationInfo = new ApplicationInfo();
        info.applicationInfo.processName = GAME;
        info.services = new ServiceInfo[11];
        for (int i = 0; i < info.services.length; ++i) {
            ServiceInfo service = info.services[i] = new ServiceInfo();
            service.name = i == 0 ? Example.class.getName() : GAME + ".S" + i;
            service.packageName = GAME;
            service.processName = i == 5 ? GAME + ":other" : GAME;
            service.enabled = i != 6;
            service.exported = i == 7;
            service.permission = i == 8 ? "org.example.RESTRICTED" : null;
            if (i == 9) service.flags = ServiceInfo.FLAG_ISOLATED_PROCESS;
            if (i == 10) service.flags = ServiceInfo.FLAG_EXTERNAL_SERVICE;
        }
        GuestService.Routes routes = new GuestService.Routes(info, HOST);
        if (args.length > 0) {
            check(routes.target(GuestService.A.class.getName()) == null);
            System.out.println("PASS fresh registry pid=" + android.os.Process.myPid());
            return;
        }
        GuestService.Connections connections = new GuestService.Connections();
        final ComponentName original = new ComponentName(GAME, Example.class.getName());
        final ComponentName mapped = new ComponentName(HOST, GuestService.A.class.getName());
        final int[] callbacks = {0};
        ServiceConnection client = new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName name, IBinder binder) {
                check(name.equals(original));
                callbacks[0]++;
            }
            @Override public void onServiceDisconnected(ComponentName name) {
                check(name.equals(original));
                callbacks[0]++;
            }
            @Override public void onBindingDied(ComponentName name) {
                check(name.equals(original));
                callbacks[0]++;
            }
            @Override public void onNullBinding(ComponentName name) {
                check(name.equals(original));
                callbacks[0]++;
            }
        };
        ServiceConnection bridge = connections.bind(client, null, null);
        check(bridge == connections.bind(client, mapped, original));
        bridge.onServiceConnected(mapped, null);
        bridge.onServiceDisconnected(mapped);
        bridge.onBindingDied(mapped);
        bridge.onNullBinding(mapped);
        check(callbacks[0] == 4 && connections.remove(client) == bridge && connections.remove(client) == client);
        HashSet<String> names = new HashSet<>();
        for (int i = 0; i < info.services.length; i++) {
            String target = info.services[i].name;
            Intent source = new Intent("test").setClassName(GAME, target).putExtra("key", i);
            if (i >= 5) {
                check(routes.route(source, true) == source);
                continue;
            }
            check(routes.route(source, false) == null);
            Intent routed = routes.route(source, true);
            if (i == 4) {
                check(routed == null);
                continue;
            }
            check(routed != null && HOST.equals(routed.getPackage()) && "test".equals(routed.getAction()));
            check(routed.getIntExtra("key", -1) == i && source.getPackage() == null);
            check(source.getComponent().getClassName().equals(target));
            String stub = routed.getComponent().getClassName();
            check(GuestService.isStub(stub) && names.add(stub));
            check(target.equals(routes.target(stub)));
            check(new GuestService.Routes(info, HOST).target(stub) == null);
            check(routes.route(new Intent().setClassName(HOST, target), false)
                    .getComponent().equals(routed.getComponent()));
            if (i == 0) {
                Service instance = new AppComponentFactory().instantiateService(
                        Example.class.getClassLoader(), routes.target(stub), null);
                check(instance instanceof Example);
            }
        }
        Intent external = new Intent().setClassName("org.example.other", Example.class.getName());
        check(routes.route(external, true) == external);
        Intent grant = new Intent().setClassName(GAME, Example.class.getName())
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        check(routes.route(grant, true) == null);
        System.out.println("PASS stable assignments, factory, capacity, exclusions, connection callbacks and unbind pid="
                + android.os.Process.myPid());
    }
}
