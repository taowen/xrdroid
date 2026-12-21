// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.content.ComponentName;
import android.content.pm.ComponentInfo;
import android.content.pm.ActivityInfo;
import android.content.pm.ServiceInfo;
import android.content.pm.ProviderInfo;

/** Use archive metadata only for self lookups. Permission and signing APIs
 * continue to use Android's installed identity. */
final class XrPackageManager extends ForwardingPackageManager {
    private final XrGuestContext context;

    XrPackageManager(XrGuestContext context, PackageManager system) {
        super(system);
        this.context = context;
    }

    private boolean self(String name) {
        return context.getPackageName().equals(name) || context.archive.packageName.equals(name);
    }

    private ApplicationInfo describe(ApplicationInfo system, long flags) {
        ApplicationInfo info = new ApplicationInfo(system);
        ApplicationInfo guest = context.archive.applicationInfo;
        info.metaData = (flags & GET_META_DATA) != 0 && guest.metaData != null ? new Bundle(guest.metaData) : null;
        info.sourceDir = info.publicSourceDir = context.getPackageCodePath();
        info.nativeLibraryDir = context.getApplicationInfo().nativeLibraryDir;
        info.dataDir = context.getDataDir().getPath();
        info.className = guest.className;
        info.theme = guest.theme;
        return info;
    }

    @Override public ApplicationInfo getApplicationInfo(String name, int flags) throws NameNotFoundException {
        if (!self(name)) return super.getApplicationInfo(name, flags);
        return describe(super.getApplicationInfo(context.getPackageName(), flags), flags);
    }

    @Override public ApplicationInfo getApplicationInfo(String name, ApplicationInfoFlags flags)
            throws NameNotFoundException {
        if (!self(name)) return super.getApplicationInfo(name, flags);
        return describe(super.getApplicationInfo(context.getPackageName(), flags), flags.getValue());
    }

    private <T extends ComponentInfo> T copy(T source, long flags, java.util.function.Function<T,T> clone) {
        T result = clone.apply(source);
        result.applicationInfo = describe(context.getApplicationInfo(), flags);
        result.metaData = (flags & GET_META_DATA) != 0 && source.metaData != null ? new Bundle(source.metaData) : null;
        return result;
    }

    private <T extends ComponentInfo> T component(ComponentName name, T[] items, long flags,
            java.util.function.Function<T,T> clone) throws NameNotFoundException {
        if (!self(name.getPackageName())) return null;
        if (items != null) for (T item : items)
            if (name.getClassName().equals(item.name)) return copy(item, flags, clone);
        if (context.archive.packageName.equals(name.getPackageName())) throw new NameNotFoundException(name.toString());
        return null;
    }

    private <T extends ComponentInfo> T[] components(T[] items, long flags,
            java.util.function.Function<T,T> clone, java.util.function.IntFunction<T[]> array) {
        if (items == null) return null;
        return java.util.Arrays.stream(items).map(item -> copy(item, flags, clone)).toArray(array);
    }

    @Override public ActivityInfo getActivityInfo(ComponentName name, int flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.activities, Integer.toUnsignedLong(flags), ActivityInfo::new);
        return info != null ? info : super.getActivityInfo(name, flags);
    }
    @Override public ActivityInfo getActivityInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.activities, flags.getValue(), ActivityInfo::new);
        return info != null ? info : super.getActivityInfo(name, flags);
    }
    @Override public ServiceInfo getServiceInfo(ComponentName name, int flags) throws NameNotFoundException {
        ServiceInfo info = component(name, context.archive.services, Integer.toUnsignedLong(flags), ServiceInfo::new);
        return info != null ? info : super.getServiceInfo(name, flags);
    }
    @Override public ServiceInfo getServiceInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ServiceInfo info = component(name, context.archive.services, flags.getValue(), ServiceInfo::new);
        return info != null ? info : super.getServiceInfo(name, flags);
    }
    @Override public ActivityInfo getReceiverInfo(ComponentName name, int flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.receivers, Integer.toUnsignedLong(flags), ActivityInfo::new);
        return info != null ? info : super.getReceiverInfo(name, flags);
    }
    @Override public ActivityInfo getReceiverInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.receivers, flags.getValue(), ActivityInfo::new);
        return info != null ? info : super.getReceiverInfo(name, flags);
    }
    @Override public ProviderInfo getProviderInfo(ComponentName name, int flags) throws NameNotFoundException {
        ProviderInfo info = component(name, context.archive.providers, Integer.toUnsignedLong(flags), ProviderInfo::new);
        return info != null ? info : super.getProviderInfo(name, flags);
    }
    @Override public ProviderInfo getProviderInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ProviderInfo info = component(name, context.archive.providers, flags.getValue(), ProviderInfo::new);
        return info != null ? info : super.getProviderInfo(name, flags);
    }

    private PackageInfo describe(PackageInfo system, long flags) {
        // PackageManager may return cached instances shared by unrelated callers.
        android.os.Parcel data = android.os.Parcel.obtain();
        try {
            system.writeToParcel(data, 0);
            data.setDataPosition(0);
            system = PackageInfo.CREATOR.createFromParcel(data);
        } finally { data.recycle(); }
        system.activities = (flags & GET_ACTIVITIES) == 0 ? null :
                components(context.archive.activities, flags, ActivityInfo::new, ActivityInfo[]::new);
        system.services = (flags & GET_SERVICES) == 0 ? null :
                components(context.archive.services, flags, ServiceInfo::new, ServiceInfo[]::new);
        system.receivers = (flags & GET_RECEIVERS) == 0 ? null :
                components(context.archive.receivers, flags, ActivityInfo::new, ActivityInfo[]::new);
        system.providers = (flags & GET_PROVIDERS) == 0 ? null :
                components(context.archive.providers, flags, ProviderInfo::new, ProviderInfo[]::new);
        system.versionName = context.archive.versionName;
        system.setLongVersionCode(context.archive.getLongVersionCode());
        if (system.applicationInfo != null) system.applicationInfo = describe(system.applicationInfo, flags);
        return system;
    }

    @Override public PackageInfo getPackageInfo(String name, int flags) throws NameNotFoundException {
        if (!self(name)) return super.getPackageInfo(name, flags);
        return describe(super.getPackageInfo(context.getPackageName(), flags), flags);
    }

    @Override public PackageInfo getPackageInfo(String name, PackageInfoFlags flags) throws NameNotFoundException {
        if (!self(name)) return super.getPackageInfo(name, flags);
        return describe(super.getPackageInfo(context.getPackageName(), flags), flags.getValue());
    }
}
