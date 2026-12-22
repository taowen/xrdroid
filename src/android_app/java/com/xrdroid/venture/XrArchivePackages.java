// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.*;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

/** Private PackageManager for a guest context. Only local archive metadata is
 * resolved here. Permissions, UID checks and system operations stay with Android. */
final class XrArchivePackages implements InvocationHandler {
    private final Object system;
    private final PackageInfo archive;
    private final ApplicationInfo application;

    private XrArchivePackages(Object system, PackageInfo archive, ApplicationInfo application) {
        this.system = system;
        this.archive = archive;
        this.application = application;
    }

    static PackageManager create(Context base, ApplicationInfo app) {
        PackageManager pm = base.getPackageManager();
        try {
            PackageInfo info = pm.getPackageArchiveInfo(app.sourceDir, PackageManager.GET_ACTIVITIES
                    | PackageManager.GET_PROVIDERS | PackageManager.GET_SERVICES
                    | PackageManager.GET_RECEIVERS | PackageManager.GET_META_DATA
                    | PackageManager.GET_PERMISSIONS | PackageManager.MATCH_DISABLED_COMPONENTS);
            if (info == null || !app.packageName.equals(info.packageName))
                throw new IllegalStateException("Guest archive unavailable");
            Class<?> type = Class.forName("android.app.ApplicationPackageManager");
            Field field = type.getDeclaredField("mPM");
            field.setAccessible(true);
            Class<?> api = field.getType();
            Object adapter = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                    new XrArchivePackages(field.get(pm), info, app));
            Context context = base;
            while (context instanceof ContextWrapper)
                context = ((ContextWrapper) context).getBaseContext();
            Constructor<?> constructor = type.getDeclaredConstructor(
                    Class.forName("android.app.ContextImpl"), api);
            constructor.setAccessible(true);
            return (PackageManager) constructor.newInstance(context, adapter);
        } catch (ReflectiveOperationException | RuntimeException error) {
            Log.e("XrGame", "Cannot prepare archive metadata for " + app.packageName, error);
            return pm;
        }
    }

    private ComponentInfo find(ComponentInfo[] entries, ComponentName name) {
        if (entries == null) return null;
        for (ComponentInfo entry : entries) {
            if (!name.getClassName().equals(entry.name)) continue;
            ComponentInfo result;
            if (entry instanceof ActivityInfo) result = new ActivityInfo((ActivityInfo) entry);
            else if (entry instanceof ServiceInfo) result = new ServiceInfo((ServiceInfo) entry);
            else result = new ProviderInfo((ProviderInfo) entry);
            result.applicationInfo = new ApplicationInfo(application);
            return result;
        }
        return null;
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        Object key = args != null && args.length > 0 ? args[0] : null;
        String name = method.getName();
        if (archive.packageName.equals(key)) {
            if ("getApplicationInfo".equals(name)) return new ApplicationInfo(application);
            if ("getPackageInfo".equals(name)) return archive;
        }
        if (key instanceof ComponentName) {
            ComponentName component = (ComponentName) key;
            if (archive.packageName.equals(component.getPackageName())) {
                switch (name) {
                    case "getActivityInfo": return find(archive.activities, component);
                    case "getReceiverInfo": return find(archive.receivers, component);
                    case "getServiceInfo": return find(archive.services, component);
                    case "getProviderInfo": return find(archive.providers, component);
                }
            }
        }
        if ("resolveContentProvider".equals(name) && key instanceof String && archive.providers != null) {
            String authority = ((String) key).split(";", 2)[0];
            for (ProviderInfo provider : archive.providers)
                for (String declared : provider.authority.split(";"))
                    if (authority.equals(declared))
                        return find(archive.providers, new ComponentName(archive.packageName, provider.name));
        }
        try { return method.invoke(system, args); }
        catch (InvocationTargetException error) { throw error.getCause(); }
    }
}
