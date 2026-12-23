// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.*;
import android.os.Parcel;
import android.os.Parcelable;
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
    private final PackageInfo local;
    private final Integer user;

    private XrArchivePackages(Object system, PackageInfo local) throws ReflectiveOperationException {
        this.system = system;
        this.local = local;
        Method current = android.os.UserHandle.class.getDeclaredMethod("myUserId");
        current.setAccessible(true);
        user = (Integer) current.invoke(null);
    }

    // The in-process proxy skips Binder's normal reply serialization. Restore
    // that boundary for mutable arrays, component metadata and nested Bundles.
    private static <T extends Parcelable> T reply(T value, Parcelable.Creator<T> creator) {
        Parcel parcel = Parcel.obtain();
        try {
            value.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            return creator.createFromParcel(parcel);
        } finally {
            parcel.recycle();
        }
    }

    private static Object packageReply(PackageInfo info, String method) {
        switch (method) {
            case "getPackageInfo": return reply(info, PackageInfo.CREATOR);
            case "getApplicationInfo": return reply(info.applicationInfo, ApplicationInfo.CREATOR);
            default: return null;
        }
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
                    new XrArchivePackages(field.get(pm), info));
            Context context = base;
            while (context instanceof ContextWrapper)
                context = ((ContextWrapper) context).getBaseContext();
            Constructor<?> constructor = type.getDeclaredConstructor(
                    Class.forName("android.app.ContextImpl"), api);
            constructor.setAccessible(true);
            PackageManager result = (PackageManager) constructor.newInstance(context, adapter);
            if (publish) bindApplication(info);
            return result;
        } catch (ReflectiveOperationException | RuntimeException error) {
            Log.e("XrGame", "Cannot prepare archive metadata for " + app.packageName, error);
            return pm;
        }
    }

    // NC1 owns the proxy for the lifetime of the process. A cold slot can
    // precede selection. Until verified metadata exists every call delegates.
    private static volatile PackageInfo selected;
    private static boolean bound;

    // A later component envelope can repeat NC1's archive selection. Keep
    // the storage owner established by LoadedApk until that Application retires.
    static synchronized boolean selectArchive(PackageInfo info, String apk) {
        if (bound) return info.packageName.equals(selected.packageName)
                && apk.equals(selected.applicationInfo.sourceDir);
        replace(info);
        return true;
    }

    static synchronized void bindApplication(PackageInfo info) {
        bound = info != null;
        replace(info);
    }

    private static void replace(PackageInfo info) {
        if (selected == info) return;
        selected = info;
        clearLocalMetadata();
    }

    private static Object processView(Object previous) throws ReflectiveOperationException {
        Class<?> api = Class.forName("android.content.pm.IPackageManager");
        return Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                new XrArchivePackages(previous, null));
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

    private static ComponentInfo find(ComponentInfo[] entries, ComponentName name, boolean includeDisabled) {
        if (entries == null) return null;
        String target = name.getClassName();
        if (target.startsWith(".")) target = name.getPackageName() + target;
        for (ComponentInfo entry : entries) {
            if (entry == null || !target.equals(entry.name)) continue;
            if (!entry.enabled && !includeDisabled) return null;
            if (entry instanceof ActivityInfo) return reply((ActivityInfo) entry, ActivityInfo.CREATOR);
            if (entry instanceof ServiceInfo) return reply((ServiceInfo) entry, ServiceInfo.CREATOR);
            return reply((ProviderInfo) entry, ProviderInfo.CREATOR);
        }
        return null;
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        // NC1 follows selection. A context retains its own LoadedApk snapshot.
        PackageInfo archive = local == null ? selected : local;
        if (archive == null || args == null || args.length == 0) return delegate(method, args);
        Object key = args[0];
        String name = method.getName();
        ComponentName component = key instanceof ComponentName ? (ComponentName) key : null;
        boolean own = component != null && archive.packageName.equals(component.getPackageName());
        // libnative 0x1474dc and 0x147578 acknowledge single-component
        // settings without changing the installed package or the manifest.
        if (own && "getComponentEnabledSetting".equals(name) && args.length == 2 && user.equals(args[1]))
            return PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;
        if (own && "setComponentEnabledSetting".equals(name) && (args.length == 4 || args.length == 5)
                && user.equals(args[3])) return null;
        if (args.length != 3 || !user.equals(args[2]) || !(args[1] instanceof Number))
            return delegate(method, args);
        boolean includeDisabled = (((Number) args[1]).longValue() & PackageManager.MATCH_DISABLED_COMPONENTS) != 0;
        if (archive.packageName.equals(key)) {
            Object result = packageReply(archive, name);
            if (result != null) return result;
        }
        if (own) {
            switch (name) {
                case "getActivityInfo": return find(archive.activities, component, includeDisabled);
                case "getReceiverInfo": return find(archive.receivers, component, includeDisabled);
                case "getServiceInfo": return find(archive.services, component, includeDisabled);
                case "getProviderInfo": return find(archive.providers, component, includeDisabled);
            }
        }
        if ("resolveContentProvider".equals(name) && key instanceof String && archive.providers != null) {
            for (ProviderInfo provider : archive.providers) {
                if (provider == null || provider.authority == null) continue;
                for (String declared : provider.authority.split(";")) {
                    if (!declared.isEmpty() && declared.equals(key))
                        return provider.enabled || includeDisabled ? reply(provider, ProviderInfo.CREATOR) : null;
                }
            }
        }
        return delegate(method, args);
    }

    private Object delegate(Method method, Object[] args) throws Throwable {
        try { return method.invoke(system, args); }
        catch (InvocationTargetException error) { throw error.getCause(); }
    }
}
