// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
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

    // Activity.requestPermissions calls this virtual method through PackageManager.
    // It is absent from the public SDK stubs. Resolve only the system permission
    // UI through the installed manager, never a handler declared by a guest.
    public String getPermissionControllerPackageName() {
        android.content.Intent request = new android.content.Intent("android.content.pm.action.REQUEST_PERMISSIONS");
        android.content.pm.ResolveInfo result = super.resolveActivity(request, MATCH_SYSTEM_ONLY | MATCH_DEFAULT_ONLY);
        if (result == null || result.activityInfo == null || !result.activityInfo.exported
                || (result.activityInfo.applicationInfo.flags & ApplicationInfo.FLAG_SYSTEM) == 0)
            throw new IllegalStateException("No system permission controller");
        return result.activityInfo.packageName;
    }

    private boolean self(String name) {
        return context.getPackageName().equals(name) || context.archive.packageName.equals(name);
    }

    @Override public ApplicationInfo getApplicationInfo(String name, int flags) throws NameNotFoundException {
        if (!self(name)) return super.getApplicationInfo(name, flags);
        return context.describeApplication(super.getApplicationInfo(context.getPackageName(), flags), flags);
    }

    @Override public ApplicationInfo getApplicationInfo(String name, ApplicationInfoFlags flags)
            throws NameNotFoundException {
        if (!self(name)) return super.getApplicationInfo(name, flags);
        return context.describeApplication(super.getApplicationInfo(context.getPackageName(), flags), flags.getValue());
    }

    private <T extends ComponentInfo> T copy(T source, long flags, java.util.function.Function<T,T> clone) {
        T result = clone.apply(source);
        result.applicationInfo = context.describeApplication(context.getApplicationInfo(), flags);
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

    // NativeActivity reads lib_name and func_name through its installed slot.
    // Keep Android's component identity, swapping only the guest's metadata.
    private ActivityInfo slotMetadata(ComponentName name, ActivityInfo system, long flags) {
        if ((flags & GET_META_DATA) == 0 || !context.getPackageName().equals(name.getPackageName())) return system;
        ActivityInfo target = XrComponentFactory.hostedActivity(name.getClassName());
        if (target == null) return system;
        ActivityInfo copy = new ActivityInfo(system);
        copy.metaData = target.metaData == null ? null : new Bundle(target.metaData);
        return copy;
    }

    @Override public ActivityInfo getActivityInfo(ComponentName name, int flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.activities, Integer.toUnsignedLong(flags), ActivityInfo::new);
        return info != null ? info : slotMetadata(name, super.getActivityInfo(name, flags), flags);
    }
    @Override public ActivityInfo getActivityInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.activities, flags.getValue(), ActivityInfo::new);
        return info != null ? info : slotMetadata(name, super.getActivityInfo(name, flags), flags.getValue());
    }
    @Override public ServiceInfo getServiceInfo(ComponentName name, int flags) throws NameNotFoundException {
        ServiceInfo info = component(name, context.archive.services, Integer.toUnsignedLong(flags), ServiceInfo::new);
        return info != null ? info : super.getServiceInfo(name, flags);
    }
    @Override public ServiceInfo getServiceInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ServiceInfo info = component(name, context.archive.services, flags.getValue(), ServiceInfo::new);
        return info != null ? info : super.getServiceInfo(name, flags);
    }
    private boolean internal(Intent intent) {
        ComponentName target = intent.getComponent();
        String pkg = target == null ? intent.getPackage() : target.getPackageName();
        return pkg != null && self(pkg);
    }

    @Override public List<ResolveInfo> queryIntentActivities(Intent intent, int flags) {
        if (!internal(intent)) return super.queryIntentActivities(intent, flags);
        return queryComponents(context.activities, intent, Integer.toUnsignedLong(flags),
                () -> super.queryIntentActivities(intent, flags));
    }

    @Override public List<ResolveInfo> queryIntentActivities(Intent intent, ResolveInfoFlags flags) {
        if (!internal(intent)) return super.queryIntentActivities(intent, flags);
        return queryComponents(context.activities, intent, flags.getValue(),
                () -> super.queryIntentActivities(intent, flags));
    }

    @Override public ResolveInfo resolveActivity(Intent intent, int flags) {
        if (!internal(intent)) return super.resolveActivity(intent, flags);
        List<ResolveInfo> matches = queryIntentActivities(intent, flags);
        return matches.size() == 1 ? matches.get(0) : null;
    }

    @Override public ResolveInfo resolveActivity(Intent intent, ResolveInfoFlags flags) {
        if (!internal(intent)) return super.resolveActivity(intent, flags);
        List<ResolveInfo> matches = queryIntentActivities(intent, flags);
        return matches.size() == 1 ? matches.get(0) : null;
    }

    @Override public List<ResolveInfo> queryBroadcastReceivers(Intent intent, int flags) {
        return queryComponents(context.receivers, intent, Integer.toUnsignedLong(flags), () -> super.queryBroadcastReceivers(intent, flags));
    }

    @Override public List<ResolveInfo> queryBroadcastReceivers(Intent intent, ResolveInfoFlags flags) {
        return queryComponents(context.receivers, intent, flags.getValue(), () -> super.queryBroadcastReceivers(intent, flags));
    }

    private List<ResolveInfo> queryComponents(XrIntentFilters index, Intent intent, long flags,
                                             java.util.function.Supplier<List<ResolveInfo>> installed) {
        ComponentName target = intent.getComponent();
        String pkg = target == null ? intent.getPackage() : target.getPackageName();
        if (pkg != null && !self(pkg)) return installed.get();
        String mime = target == null ? intent.resolveTypeIfNeeded(context.getContentResolver()) : null;
        ArrayList<ResolveInfo> results = index.query(intent, mime, flags);
        for (ResolveInfo result : results)
            result.activityInfo = copy(result.activityInfo, flags, ActivityInfo::new);

        if (pkg == null) {
            for (ResolveInfo result : installed.get())
                if (result.activityInfo != null && !self(result.activityInfo.packageName)) results.add(result);
        } else if (results.isEmpty() && pkg.equals(context.getPackageName())) {
            return installed.get();
        }
        results.sort(Comparator.comparingInt((ResolveInfo r) -> r.priority)
                .thenComparingInt(r -> r.match).reversed());
        return results;
    }

    @Override public ActivityInfo getReceiverInfo(ComponentName name, int flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.receivers, Integer.toUnsignedLong(flags), ActivityInfo::new);
        return info != null ? info : super.getReceiverInfo(name, flags);
    }
    @Override public ActivityInfo getReceiverInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.archive.receivers, flags.getValue(), ActivityInfo::new);
        return info != null ? info : super.getReceiverInfo(name, flags);
    }
    @Override public ProviderInfo resolveContentProvider(String name, int flags) {
        ProviderInfo info = context.providers.resolve(name);
        return info == null ? super.resolveContentProvider(name, flags)
                : copy(info, Integer.toUnsignedLong(flags), ProviderInfo::new);
    }
    @Override public ProviderInfo resolveContentProvider(String name, ComponentInfoFlags flags) {
        ProviderInfo info = context.providers.resolve(name);
        return info == null ? super.resolveContentProvider(name, flags)
                : copy(info, flags.getValue(), ProviderInfo::new);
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
        if (system.applicationInfo != null) system.applicationInfo = context.describeApplication(system.applicationInfo, flags);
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
