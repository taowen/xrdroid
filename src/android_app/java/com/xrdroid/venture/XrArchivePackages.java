// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.content.Intent;
import android.content.IntentFilter;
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
import java.util.List;
import java.util.Map;

/** Local endpoint for the Framework's generated IPackageManager client. */
final class XrArchivePackages extends Binder {
    private static final String DESCRIPTOR = "android.content.pm.IPackageManager";
    private final IInterface system;
    private final Snapshot local;

    // XrStubRoutes replaces both maps before parsing a new manifest. Retain
    // the maps with their PackageInfo so a Binder request never mixes owners.
    static final class Snapshot {
        final PackageInfo info;
        final String hostPackage;
        final Map<String, ComponentName> activityActions;
        final Map<String, List<IntentFilter>> services, receivers;

        Snapshot(PackageInfo info, String hostPackage, Map<String, ComponentName> activityActions,
                 Map<String, List<IntentFilter>> services,
                 Map<String, List<IntentFilter>> receivers) {
            this.info = info;
            this.hostPackage = hostPackage;
            this.activityActions = activityActions;
            this.services = services;
            this.receivers = receivers;
        }

        private boolean accepts(ComponentInfo entry, ComponentName key, String action) {
            if (key != null) {
                String name = key.getClassName();
                if (name.startsWith(".")) name = key.getPackageName() + name;
                if (!name.equals(entry.name)) return false;
            }
            Map<String, List<IntentFilter>> index = entry instanceof ServiceInfo ? services : receivers;
            if (action == null || action.isEmpty()) return true;
            List<IntentFilter> filters = index.get(entry.name);
            if (filters != null)
                for (IntentFilter filter : filters) if (filter.hasAction(action)) return true;
            return false;
        }
    }
    private final int user;

    private static native void registerQueries();
    private native IBinder newEndpoint();
    private static native XrArchivePackages owner(IBinder binder);
    static { registerQueries(); }

    private XrArchivePackages(IInterface previous, Snapshot local) throws ReflectiveOperationException {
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

    private static synchronized Snapshot boundSnapshot(ApplicationInfo app) {
        if (!bound || selected == null || app == null) return null;
        ApplicationInfo owner = selected.info.applicationInfo;
        return app.uid == owner.uid && app.packageName.equals(owner.packageName)
                && app.sourceDir != null && app.sourceDir.equals(owner.sourceDir)
                && app.dataDir != null && app.dataDir.equals(owner.dataDir) ? selected : null;
    }

    // A warm launch only needs one component. ActivityInfo's copy constructor
    // shares nested metadata, so detach that row before exposing it to the guest.
    private static ActivityInfo warmActivity(ApplicationInfo app, String name) {
        Snapshot snapshot = boundSnapshot(app);
        if (snapshot == null) return null;
        ActivityInfo row = (ActivityInfo) find(snapshot.info.activities,
                new ComponentName(app.packageName, name), false);
        if (row == null) return null;
        Parcel parcel = Parcel.obtain();
        try {
            row.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            return ActivityInfo.CREATOR.createFromParcel(parcel);
        } finally {
            parcel.recycle();
        }
    }

    private static Snapshot loadSnapshot(Context base, PackageManager pm, ApplicationInfo app) {
        Snapshot existing = boundSnapshot(app);
        if (existing != null) return existing;
        PackageInfo info = pm.getPackageArchiveInfo(app.sourceDir, PackageManager.GET_ACTIVITIES
                | PackageManager.GET_PROVIDERS | PackageManager.GET_SERVICES
                | PackageManager.GET_RECEIVERS | PackageManager.GET_META_DATA
                | PackageManager.GET_PERMISSIONS | PackageManager.MATCH_DISABLED_COMPONENTS);
        if (info == null || info.applicationInfo == null || !app.packageName.equals(info.packageName))
            throw new IllegalStateException("Guest archive unavailable");
        bindOwner(info, app);
        return XrStubRoutes.packageSnapshot(base, info, app.sourceDir);
    }

    static PackageManager create(Context base, ApplicationInfo app, boolean publish) {
        PackageManager pm = base.getPackageManager();
        try {
            Snapshot snapshot = loadSnapshot(base, pm, app);
            Class<?> type = Class.forName("android.app.ApplicationPackageManager");
            Field field = type.getDeclaredField("mPM");
            field.setAccessible(true);
            Class<?> api = field.getType();
            Object adapter = new XrArchivePackages((IInterface) field.get(pm), snapshot).client();
            Context context = base;
            while (context instanceof ContextWrapper)
                context = ((ContextWrapper) context).getBaseContext();
            Constructor<?> constructor = type.getDeclaredConstructor(
                    Class.forName("android.app.ContextImpl"), api);
            constructor.setAccessible(true);
            PackageManager result = (PackageManager) constructor.newInstance(context, adapter);
            if (publish) bindApplication(snapshot);
            return result;
        } catch (ReflectiveOperationException | RuntimeException error) {
            Log.e("XrGame", "Cannot prepare archive metadata for " + app.packageName, error);
            return pm;
        }
    }

    // NC1 owns the endpoint for the lifetime of the process. A cold slot can
    // precede selection. Until verified metadata exists every call delegates.
    private static volatile Snapshot selected;
    private static boolean bound;

    // A later component envelope can repeat NC1's archive selection. Keep
    // the storage owner established by LoadedApk until that Application retires.
    static synchronized boolean selectArchive(Snapshot snapshot, String apk) {
        if (bound) {
            String owner = selected.info.applicationInfo == null
                    ? null : selected.info.applicationInfo.sourceDir;
            boolean sameSource = apk.equals(owner)
                    || (owner != null && owner.equals(
                            "/data/app/" + selected.info.packageName + "-1/base.apk")
                        && apk.equals("/data/app/" + selected.info.packageName + "-1/base.apk")
                        || (owner != null && snapshot.info.applicationInfo != null
                            && apk.equals(snapshot.info.applicationInfo.sourceDir)));
            return snapshot.info.packageName.equals(selected.info.packageName) && sameSource;
        }
        replace(snapshot);
        return true;
    }

    static synchronized void bindApplication(Snapshot snapshot) {
        bound = snapshot != null;
        replace(snapshot);
    }

    private static void replace(Snapshot next) {
        if (selected == next || (selected != null && next != null && selected.info == next.info)) return;
        selected = next;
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

    private static ResolveInfo resolveReply(ComponentInfo entry, boolean includeDisabled) {
        if (!entry.enabled && !includeDisabled) return null;
        ResolveInfo result = new ResolveInfo();
        if (entry instanceof ServiceInfo) result.serviceInfo = (ServiceInfo) entry;
        else if (entry instanceof ProviderInfo) result.providerInfo = (ProviderInfo) entry;
        else result.activityInfo = (ActivityInfo) entry;
        result.resolvePackageName = entry.packageName;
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
