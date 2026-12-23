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

    // getPackageArchiveInfo describes an uninstalled file. Give the private
    // snapshot the same storage owner as LoadedApk without replacing manifest
    // process names with the name of the worker currently answering queries.
    private static void bindOwner(PackageInfo info, ApplicationInfo live) {
        ApplicationInfo owner = new ApplicationInfo(live);
        owner.processName = info.applicationInfo.processName;
        info.applicationInfo = owner;
        for (ComponentInfo[] entries : new ComponentInfo[][]{
                info.activities, info.receivers, info.services, info.providers}) {
            if (entries == null) continue;
            for (ComponentInfo entry : entries)
                if (entry != null) entry.applicationInfo = owner;
        }
    }

    static PackageManager create(Context base, ApplicationInfo app, boolean publish) {
        PackageManager pm = base.getPackageManager();
        try {
            PackageInfo info = pm.getPackageArchiveInfo(app.sourceDir, PackageManager.GET_ACTIVITIES
                    | PackageManager.GET_PROVIDERS | PackageManager.GET_SERVICES
                    | PackageManager.GET_RECEIVERS | PackageManager.GET_META_DATA
                    | PackageManager.GET_PERMISSIONS | PackageManager.MATCH_DISABLED_COMPONENTS);
            if (info == null || info.applicationInfo == null || !app.packageName.equals(info.packageName))
                throw new IllegalStateException("Guest archive unavailable");
            bindOwner(info, app);
            Class<?> type = Class.forName("android.app.ApplicationPackageManager");
            Field field = type.getDeclaredField("mPM");
            field.setAccessible(true);
            Class<?> api = field.getType();
            Object adapter = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                    new XrArchivePackages(field.get(pm), info, info.applicationInfo));
            Context context = base;
            while (context instanceof ContextWrapper)
                context = ((ContextWrapper) context).getBaseContext();
            Constructor<?> constructor = type.getDeclaredConstructor(
                    Class.forName("android.app.ContextImpl"), api);
            constructor.setAccessible(true);
            PackageManager result = (PackageManager) constructor.newInstance(context, adapter);
            if (publish) select(info);
            return result;
        } catch (ReflectiveOperationException | RuntimeException error) {
            Log.e("XrGame", "Cannot prepare archive metadata for " + app.packageName, error);
            return pm;
        }
    }

    // NC1 owns the proxy for the lifetime of the process. A cold slot can
    // precede selection. Until verified metadata exists every call delegates.
    private static volatile PackageInfo selected;

    static void select(PackageInfo info) {
        if (selected == info) return;
        selected = info;
        clearLocalMetadata();
    }

    private static Object processView(Object previous) throws ReflectiveOperationException {
        Method current = android.os.UserHandle.class.getDeclaredMethod("myUserId");
        current.setAccessible(true);
        Integer user = (Integer) current.invoke(null);
        Class<?> api = Class.forName("android.content.pm.IPackageManager");
        return Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                (proxy, method, args) -> {
                    PackageInfo info = selected;
                    if (info != null && args != null && args.length == 3 && user.equals(args[2])
                            && info.packageName.equals(args[0])) {
                        if ("getPackageInfo".equals(method.getName())) return info;
                        if ("getApplicationInfo".equals(method.getName()))
                            return new ApplicationInfo(info.applicationInfo);
                    }
                    try { return method.invoke(previous, args); }
                    catch (InvocationTargetException failure) { throw failure.getCause(); }
                });
    }

    private static void clearLocalMetadata() {
        for (String name : new String[]{"sPackageInfoCache", "sApplicationInfoCache"}) {
            try {
                Field field = PackageManager.class.getDeclaredField(name);
                field.setAccessible(true);
                Object cache = field.get(null);
                if (cache != null) cache.getClass().getMethod("clear").invoke(cache);
            } catch (ReflectiveOperationException | RuntimeException unavailable) {
                Log.w("XrGame", "No local package cache reset for " + name, unavailable);
            }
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
