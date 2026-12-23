// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.pm.*;
import android.os.Binder;
import android.os.IBinder;
import android.os.IInterface;
import android.os.Parcel;
import android.os.RemoteException;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/** Local endpoint for the Framework's generated IPackageManager client. */
final class XrArchivePackages extends Binder {
    private static final String DESCRIPTOR = "android.content.pm.IPackageManager";
    private final IInterface system;
    private final PackageInfo local;
    private final int user;

    private static native void registerQueries();
    private native IBinder newEndpoint();
    private static native XrArchivePackages owner(IBinder binder);
    static { registerQueries(); }

    private XrArchivePackages(IInterface previous, PackageInfo local) throws ReflectiveOperationException {
        attachInterface(null, DESCRIPTOR);
        IBinder binder = previous.asBinder();
        XrArchivePackages parent = binder instanceof XrArchivePackages
                ? (XrArchivePackages) binder : owner(binder);
        system = parent == null ? previous : parent.system;
        this.local = local;
        Method current = android.os.UserHandle.class.getDeclaredMethod("myUserId");
        current.setAccessible(true);
        user = (Integer) current.invoke(null);
    }

    private Object client() throws ReflectiveOperationException {
        Method create = Class.forName(DESCRIPTOR + "$Stub").getDeclaredMethod("asInterface", IBinder.class);
        create.setAccessible(true);
        IBinder endpoint = newEndpoint();
        return create.invoke(null, endpoint != null ? endpoint : this);
    }

    // Android 10/11 lack AParcel_appendFrom. Use the same native callbacks
    // with the Java Binder transport on those releases.
    @Override protected native boolean onTransact(int code, Parcel data, Parcel reply, int flags)
            throws RemoteException;

    private static ComponentName readComponent(Parcel data) {
        return data.readInt() == 0 ? null : ComponentName.CREATOR.createFromParcel(data);
    }

    private static Intent readIntent(Parcel data) {
        return data.readInt() == 0 ? null : Intent.CREATOR.createFromParcel(data);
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
            Object adapter = new XrArchivePackages((IInterface) field.get(pm), info).client();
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
        return new XrArchivePackages((IInterface) previous, null).client();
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
            return entry;
        }
        return null;
    }

    private static ResolveInfo serviceReply(ServiceInfo service, boolean includeDisabled) {
        if (!service.enabled && !includeDisabled) return null;
        ResolveInfo result = new ResolveInfo();
        result.serviceInfo = service;
        result.resolvePackageName = service.packageName;
        return result;
    }

    private static ProviderInfo resolve(ProviderInfo[] providers, String authority) {
        if (providers == null) return null;
        for (ProviderInfo provider : providers) {
            if (provider == null || provider.authority == null) continue;
            for (String declared : provider.authority.split(";"))
                if (!declared.isEmpty() && declared.equals(authority)) return provider;
        }
        return null;
    }
}
