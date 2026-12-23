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
final class XrServiceConnectivity {
    private XrServiceConnectivity() {}

    @SuppressWarnings("unchecked")
    static boolean install(Context host, Application app, Object loaded) {
        try {
            Context owner = app.getBaseContext();
            Class<?> impl = Class.forName("android.app.ContextImpl");
            Field apk = impl.getDeclaredField("mPackageInfo");
            Field outer = impl.getDeclaredField("mOuterContext");
            apk.setAccessible(true);
            outer.setAccessible(true);
            if (!impl.isInstance(owner) || apk.get(owner) != loaded
                    || !host.getOpPackageName().equals(owner.getOpPackageName())) return false;

            Class<?> registry = Class.forName("android.app.SystemServiceRegistry");
            Class<?> api = Class.forName("android.app.SystemServiceRegistry$ServiceFetcher");
            Method get = api.getDeclaredMethod("getService", impl);
            get.setAccessible(true);
            Field field = registry.getDeclaredField("SYSTEM_SERVICE_FETCHERS");
            field.setAccessible(true);
            Map<String,Object> fetchers = (Map<String,Object>) field.get(null);
            Object original = fetchers.get(Context.CONNECTIVITY_SERVICE);
            if (!api.isInstance(original)) return false;
            Object adapter = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                    (proxy, method, args) -> {
                        if (method.equals(get) && args[0] != owner && impl.isInstance(args[0])
                                && apk.get(args[0]) == loaded) {
                            Context base = (Context) args[0];
                            Object component = outer.get(base);
                            if (component instanceof Service && ((Service) component).getApplication() == app
                                    && !owner.getOpPackageName().equals(base.getOpPackageName())) {
                                Context source = owner;
                                if (Build.VERSION.SDK_INT >= 30 && base.getAttributionTag() != null)
                                    source = owner.createAttributionContext(base.getAttributionTag());
                                args[0] = source;
                            }
                        }
                        try {
                            return (method.equals(get) ? get : method).invoke(original, args);
                        } catch (InvocationTargetException failure) {
                            throw failure.getCause();
                        }
                    });
            // One worker per process. Replace only the entry we inspected.
            synchronized (fetchers) {
                if (fetchers.get(Context.CONNECTIVITY_SERVICE) != original) return false;
                fetchers.put(Context.CONNECTIVITY_SERVICE, adapter);
            }
            return true;
        } catch (ReflectiveOperationException | RuntimeException | LinkageError error) {
            Log.w("XrGame", "Early service connectivity unavailable", error);
            return false;
        }
    }
}
