// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.net.Uri;
import android.os.IBinder;
import android.os.IInterface;
import android.util.Log;
import java.lang.reflect.Field;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Set;

/** Secondary stub Activities for multi-Activity Quest games in :stub1. */
public abstract class GuestActivity extends Activity {
    public static final class A extends GuestActivity {}
    public static final class B extends GuestActivity {}

    private static final String ATM_STUB = "android.app.IActivityTaskManager$Stub";
    private static final String[] STUBS = {
        A.class.getName(), B.class.getName()
    };
    private static volatile Routes activeRoutes;
    private static boolean hooked;

    static boolean isStub(String name) {
        for (String stub : STUBS) if (stub.equals(name)) return true;
        return false;
    }

    // Invoked from native binder_proxy.c for IActivityTaskManager startActivity*.
    static Intent routeIntent(Intent source) {
        Routes routes = activeRoutes;
        return routes != null ? routes.route(source) : source;
    }

    static synchronized void installHook(Routes routes) {
        if (hooked || routes == null) return;
        try {
            Class<?> manager = Class.forName("android.app.ActivityTaskManager");
            Field singletonField = manager.getDeclaredField("IActivityTaskManagerSingleton");
            singletonField.setAccessible(true);
            Object singleton = singletonField.get(null);
            Class<?> singletonClass = Class.forName("android.util.Singleton");
            Field instanceField = singletonClass.getDeclaredField("mInstance");
            instanceField.setAccessible(true);
            synchronized (singleton) {
                Object current = singletonClass.getMethod("get").invoke(singleton);
                if (!(current instanceof IInterface)) return;
                IBinder realBinder = ((IInterface) current).asBinder();
                if (realBinder == null) return;
                int txStart = GuestBinderProxy.resolveTransactionCode(ATM_STUB, "startActivity");
                int txStartAsUser = GuestBinderProxy.resolveTransactionCode(ATM_STUB, "startActivityAsUser");
                activeRoutes = routes;
                IBinder proxyBinder = GuestBinderProxy.wrapActivityTaskManager(
                        realBinder, routes.game, routes.host, txStart, txStartAsUser);
                Object stubProxy = GuestBinderProxy.asInterface(ATM_STUB, proxyBinder);
                if (stubProxy == null || java.lang.reflect.Proxy.isProxyClass(stubProxy.getClass())) {
                    Log.w("XRdroid", "GuestActivity AIBinder proxy rejected: "
                            + (stubProxy == null ? "null" : stubProxy.getClass().getName()));
                    return;
                }
                instanceField.set(singleton, stubProxy);
                GuestBinderProxy.cacheServiceBinder("activity_task", proxyBinder);
                hooked = true;
                Log.i("XRdroid", "GuestActivity AIBinder proxy installed: "
                        + stubProxy.getClass().getName()
                        + " (txStart=" + txStart + ", txStartAsUser=" + txStartAsUser + ")");
            }
        } catch (Throwable t) {
            Log.w("XRdroid", "GuestActivity AIBinder hook unavailable: " + t.getMessage());
        }
    }

    static final class Routes {
        final String game, host;
        private final Set<String> allowed = new HashSet<>();
        private final HashMap<String, String> assigned = new HashMap<>();

        Routes(PackageInfo info, String host, String primaryActivity) {
            this.host = host;
            this.game = info.packageName;
            if (info.activities == null) return;
            for (ActivityInfo activity : info.activities) {
                if (activity.enabled && game.equals(activity.packageName)
                        && !activity.name.equals(primaryActivity)
                        && (activity.processName == null
                        || (info.applicationInfo != null
                        && info.applicationInfo.processName.equals(activity.processName)))) {
                    allowed.add(activity.name);
                }
            }
        }

        synchronized Intent route(Intent source) {
            if (source == null) return null;
            Uri data = source.getData();
            if (data != null && "package".equals(data.getScheme())
                    && game.equals(data.getSchemeSpecificPart())) {
                Log.i("XRdroid", "Rewrote package URI intent " + source.getAction() + " -> " + host);
                return new Intent(source).setData(Uri.fromParts("package", host, data.getFragment()));
            }
            ComponentName target = source.getComponent();
            if (target == null || !allowed.contains(target.getClassName())
                    || !(game.equals(target.getPackageName()) || host.equals(target.getPackageName())))
                return source;
            String stub = assigned.get(target.getClassName());
            if (stub == null) {
                if (assigned.size() == STUBS.length) return source;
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
}
