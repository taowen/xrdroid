// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.appwidget.AppWidgetManager;
import android.content.ComponentName;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Proxy;

/** Keep widget queries on the guest context. The host manager is shared
 * with Android and must never have its service replaced in place. */
final class XrGuestWidgets {
    private XrGuestWidgets() {}

    static AppWidgetManager create(android.content.Context context, String guest,
                                   AppWidgetManager manager) {
        String host = XrStubRoutes.hostPackage();
        if (host.isEmpty() || host.equals(guest)) return manager;
        try {
            Field field = AppWidgetManager.class.getDeclaredField("mService");
            field.setAccessible(true);
            Object service = field.get(manager);
            if (service == null) return manager;
            Class<?> api = field.getType();
            Object proxy = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                    (ignored, method, args) -> {
                        // 1.6 ARM64 0x141610 returns an empty ID array for
                        // the guest. Never substitute a host widget ID.
                        if ("getAppWidgetIds".equals(method.getName()) && args != null
                                && args.length == 1 && args[0] instanceof ComponentName
                                && guest.equals(((ComponentName) args[0]).getPackageName())
                                && method.getReturnType() == int[].class)
                            return new int[0];
                        // 0x1414ac preserves category and profile. A null
                        // filter or an unrelated provider passes through.
                        if ("getInstalledProvidersForProfile".equals(method.getName())
                                && args != null && args.length == 3 && args[0] instanceof Integer
                                && args[1] instanceof Integer && guest.equals(args[2])) {
                            args = args.clone();
                            args[2] = host;
                        }
                        try { return method.invoke(service, args); }
                        catch (InvocationTargetException error) { throw error.getCause(); }
                    });
            Constructor<AppWidgetManager> ctor = AppWidgetManager.class.getDeclaredConstructor(
                    android.content.Context.class, api);
            ctor.setAccessible(true);
            return ctor.newInstance(context, proxy);
        } catch (ReflectiveOperationException | RuntimeException | LinkageError failure) {
            Log.w("XrGame", "Guest widget manager unavailable", failure);
            return manager;
        }
    }
}
