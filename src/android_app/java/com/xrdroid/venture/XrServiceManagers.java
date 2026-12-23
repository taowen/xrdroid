// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Application;
import android.app.Service;
import android.content.Context;
import android.os.Build;
import android.util.Log;

import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.Map;

/** Service.attach supplies the Application before onCreate, but CREATE
 * completion comes too late for a manager acquired during onCreate. */
final class XrServiceManagers {
    private XrServiceManagers() {}

    private static final String[] SERVICES = {
            Context.CONNECTIVITY_SERVICE, Context.NOTIFICATION_SERVICE, Context.ALARM_SERVICE
    };

    // Connectivity uses the operation package. Notification and alarm
    // managers also use their creating Context's package name.
    static Context source(String service, Context base, Context owner, Context installed) {
        Context source = Context.CONNECTIVITY_SERVICE.equals(service) ? owner : installed;
        if (Build.VERSION.SDK_INT >= 30 && base.getAttributionTag() != null)
            source = source.createAttributionContext(base.getAttributionTag());
        return source;
    }

    @SuppressWarnings("unchecked")
    static boolean install(Context host, Application app, Object loaded) {
        try {
            Context owner = app.getBaseContext();
            Context application = host.getApplicationContext();
            if (!(application instanceof Application)) return false;
            Context installed = ((Application) application).getBaseContext();
            Class<?> impl = Class.forName("android.app.ContextImpl");
            Field apk = impl.getDeclaredField("mPackageInfo");
            Field outer = impl.getDeclaredField("mOuterContext");
            apk.setAccessible(true);
            outer.setAccessible(true);
            if (!impl.isInstance(owner) || apk.get(owner) != loaded
                    || !impl.isInstance(installed) || !installed.getPackageName().equals(host.getOpPackageName())
                    || !host.getOpPackageName().equals(owner.getOpPackageName())) return false;

            Class<?> registry = Class.forName("android.app.SystemServiceRegistry");
            Class<?> api = Class.forName("android.app.SystemServiceRegistry$ServiceFetcher");
            Method get = api.getDeclaredMethod("getService", impl);
            get.setAccessible(true);
            Field field = registry.getDeclaredField("SYSTEM_SERVICE_FETCHERS");
            field.setAccessible(true);
            Map<String,Object> fetchers = (Map<String,Object>) field.get(null);
            Map<String,Object> originals = new java.util.LinkedHashMap<>();
            Map<String,Object> adapters = new java.util.LinkedHashMap<>();
            for (String service : SERVICES) {
                Object original = fetchers.get(service);
                if (!api.isInstance(original)) return false;
                originals.put(service, original);
                adapters.put(service, Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                    (proxy, method, args) -> {
                        if (method.equals(get) && args[0] != owner && impl.isInstance(args[0])
                                && apk.get(args[0]) == loaded) {
                            Context base = (Context) args[0];
                            Object component = outer.get(base);
                            if (component instanceof Service && ((Service) component).getApplication() == app
                                    && !owner.getOpPackageName().equals(base.getOpPackageName())) {
                                args[0] = source(service, base, owner, installed);
                            }
                        }
                        try {
                            return (method.equals(get) ? get : method).invoke(original, args);
                        } catch (InvocationTargetException failure) {
                            throw failure.getCause();
                        }
                    }));
            }
            // One worker per process. Leave other registry entries untouched.
            synchronized (fetchers) {
                for (String service : SERVICES)
                    if (fetchers.get(service) != originals.get(service)) return false;
                for (String service : SERVICES) fetchers.put(service, adapters.get(service));
            }
            return true;
        } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
            Log.w("XrGame", "Early service managers unavailable", error);
            return false;
        }
    }
}
