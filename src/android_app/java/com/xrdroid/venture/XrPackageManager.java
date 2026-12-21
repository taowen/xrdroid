// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.VersionedPackage;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.graphics.drawable.Drawable;
import android.os.Bundle;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import java.util.ArrayList;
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
        return context.isSelf(name);
    }

    @Override public Resources getResourcesForApplication(String name) throws NameNotFoundException {
        return self(name) ? context.getResources() : super.getResourcesForApplication(name);
    }

    @Override public Resources getResourcesForApplication(ApplicationInfo info) throws NameNotFoundException {
        return self(info.packageName) ? context.getResources() : super.getResourcesForApplication(info);
    }

    @Override public Resources getResourcesForApplication(ApplicationInfo info, Configuration config)
            throws NameNotFoundException {
        if (!self(info.packageName)) return super.getResourcesForApplication(info, config);
        return config == null ? context.getResources() : context.createConfigurationContext(config).getResources();
    }

    @Override public Resources getResourcesForActivity(ComponentName name) throws NameNotFoundException {
        if (!self(name.getPackageName())) return super.getResourcesForActivity(name);
        getActivityInfo(name, 0);
        return context.getResources();
    }

    @Override public CharSequence getApplicationLabel(ApplicationInfo info) {
        return self(info.packageName) ? info.loadLabel(this) : super.getApplicationLabel(info);
    }

    @Override public CharSequence getText(String name, int id, ApplicationInfo info) {
        if (!self(name)) return super.getText(name, id, info);
        try { return context.getResources().getText(id); }
        catch (Resources.NotFoundException ignored) { return null; }
    }

    @Override public Drawable getDrawable(String name, int id, ApplicationInfo info) {
        if (!self(name)) return super.getDrawable(name, id, info);
        try { return context.getResources().getDrawable(id, null); }
        catch (Resources.NotFoundException ignored) { return null; }
    }

    @Override public XmlResourceParser getXml(String name, int id, ApplicationInfo info) {
        if (!self(name)) return super.getXml(name, id, info);
        try { return context.getResources().getXml(id); }
        catch (Resources.NotFoundException ignored) { return null; }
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

    private <T extends ComponentInfo> T component(ComponentName name, XrComponents<T> index, long flags,
            java.util.function.Function<T,T> clone) throws NameNotFoundException {
        if (!self(name.getPackageName())) return null;
        T item = index.lookup(name.getClassName(), flags);
        if (item != null) return copy(item, flags, clone);
        if (context.archive.packageName.equals(name.getPackageName())) throw new NameNotFoundException(name.toString());
        return null;
    }

    private <T extends ComponentInfo> T[] components(T[] items, long flags,
            java.util.function.Function<T,T> clone, java.util.function.IntFunction<T[]> array) {
        if (items == null) return null;
        if ((flags & MATCH_SYSTEM_ONLY) != 0) return null;
        T[] visible = java.util.Arrays.stream(items)
                .filter(item -> item.enabled || (flags & MATCH_DISABLED_COMPONENTS) != 0)
                .map(item -> copy(item, flags, clone)).toArray(array);
        return visible.length == 0 ? null : visible;
    }

    // NativeActivity reads lib_name and func_name through its installed slot.
    // Keep the installed component identity alongside the guest application and metadata.
    private ActivityInfo slotMetadata(ComponentName name, ActivityInfo system, long flags) {
        if (!context.getPackageName().equals(name.getPackageName())) return system;
        ActivityInfo target = XrComponentFactory.hostedActivity(name.getClassName());
        if (target == null) return system;
        ActivityInfo copy = new ActivityInfo(system);
        copy.applicationInfo = context.describeApplication(system.applicationInfo, flags);
        copy.metaData = (flags & GET_META_DATA) != 0 && target.metaData != null ? new Bundle(target.metaData) : null;
        return copy;
    }

    @Override public ActivityInfo getActivityInfo(ComponentName name, int flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.activities, Integer.toUnsignedLong(flags), ActivityInfo::new);
        return info != null ? info : slotMetadata(name, super.getActivityInfo(name, flags), flags);
    }
    @Override public ActivityInfo getActivityInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.activities, flags.getValue(), ActivityInfo::new);
        return info != null ? info : slotMetadata(name, super.getActivityInfo(name, flags), flags.getValue());
    }
    @Override public ServiceInfo getServiceInfo(ComponentName name, int flags) throws NameNotFoundException {
        ServiceInfo info = component(name, context.services.filters, Integer.toUnsignedLong(flags), ServiceInfo::new);
        return info != null ? info : super.getServiceInfo(name, flags);
    }
    @Override public ServiceInfo getServiceInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ServiceInfo info = component(name, context.services.filters, flags.getValue(), ServiceInfo::new);
        return info != null ? info : super.getServiceInfo(name, flags);
    }
    // Search only the archive. Falling back to the installed launcher here
    // would open the private library when an app tries to restart itself.
    private Intent launcher(String category) {
        String pkg = context.archive.packageName;
        Intent request = new Intent(Intent.ACTION_MAIN).addCategory(category).setPackage(pkg);
        List<ResolveInfo> matches = context.activities.query(request, null, 0);
        if (matches.isEmpty()) return null;
        return request.setClassName(pkg, matches.get(0).activityInfo.name)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    }

    @Override public Intent getLaunchIntentForPackage(String name) {
        if (!self(name)) return super.getLaunchIntentForPackage(name);
        Intent info = launcher(Intent.CATEGORY_INFO);
        return info != null ? info : launcher(Intent.CATEGORY_LAUNCHER);
    }

    @Override public Intent getLeanbackLaunchIntentForPackage(String name) {
        return self(name) ? launcher(Intent.CATEGORY_LEANBACK_LAUNCHER)
                : super.getLeanbackLaunchIntentForPackage(name);
    }

    private boolean internal(Intent intent) {
        ComponentName target = intent.getComponent();
        String pkg = target == null ? intent.getPackage() : target.getPackageName();
        return pkg != null && self(pkg);
    }

    @Override public List<ResolveInfo> queryIntentActivities(Intent intent, int flags) {
        if (!internal(XrIntentFilters.target(intent))) return super.queryIntentActivities(intent, flags);
        return queryComponents(context.activities, XrIntentFilters.target(intent), Integer.toUnsignedLong(flags),
                () -> super.queryIntentActivities(intent, flags));
    }

    @Override public List<ResolveInfo> queryIntentActivities(Intent intent, ResolveInfoFlags flags) {
        if (!internal(XrIntentFilters.target(intent))) return super.queryIntentActivities(intent, flags);
        return queryComponents(context.activities, XrIntentFilters.target(intent), flags.getValue(),
                () -> super.queryIntentActivities(intent, flags));
    }

    @Override public ResolveInfo resolveActivity(Intent intent, int flags) {
        if (!internal(XrIntentFilters.target(intent))) return super.resolveActivity(intent, flags);
        return XrIntentFilters.resolve(queryIntentActivities(intent, flags));
    }

    @Override public ResolveInfo resolveActivity(Intent intent, ResolveInfoFlags flags) {
        if (!internal(XrIntentFilters.target(intent))) return super.resolveActivity(intent, flags);
        return XrIntentFilters.resolve(queryIntentActivities(intent, flags));
    }

    @Override public List<ResolveInfo> queryIntentServices(Intent intent, int flags) {
        if (!internal(intent)) return super.queryIntentServices(intent, flags);
        return queryComponents(context.services.filters, intent, Integer.toUnsignedLong(flags),
                () -> super.queryIntentServices(intent, flags));
    }

    @Override public List<ResolveInfo> queryIntentServices(Intent intent, ResolveInfoFlags flags) {
        if (!internal(intent)) return super.queryIntentServices(intent, flags);
        return queryComponents(context.services.filters, intent, flags.getValue(),
                () -> super.queryIntentServices(intent, flags));
    }

    @Override public ResolveInfo resolveService(Intent intent, int flags) {
        if (!internal(intent)) return super.resolveService(intent, flags);
        List<ResolveInfo> matches = queryIntentServices(intent, flags);
        return matches.isEmpty() ? null : matches.get(0);
    }

    @Override public ResolveInfo resolveService(Intent intent, ResolveInfoFlags flags) {
        if (!internal(intent)) return super.resolveService(intent, flags);
        List<ResolveInfo> matches = queryIntentServices(intent, flags);
        return matches.isEmpty() ? null : matches.get(0);
    }

    @Override public List<ResolveInfo> queryBroadcastReceivers(Intent intent, int flags) {
        return queryComponents(context.receivers, intent, Integer.toUnsignedLong(flags), () -> super.queryBroadcastReceivers(intent, flags));
    }

    @Override public List<ResolveInfo> queryBroadcastReceivers(Intent intent, ResolveInfoFlags flags) {
        return queryComponents(context.receivers, intent, flags.getValue(), () -> super.queryBroadcastReceivers(intent, flags));
    }

    private List<ResolveInfo> queryComponents(XrIntentFilters<?> index, Intent intent, long flags,
                                             java.util.function.Supplier<List<ResolveInfo>> installed) {
        ComponentName target = intent.getComponent();
        String pkg = target == null ? intent.getPackage() : target.getPackageName();
        if (pkg != null && !self(pkg)) return installed.get();
        String mime = target == null ? intent.resolveTypeIfNeeded(context.getContentResolver()) : null;
        ArrayList<ResolveInfo> results = index.query(intent, mime, flags);
        for (ResolveInfo result : results) {
            if (result.serviceInfo != null) result.serviceInfo = copy(result.serviceInfo, flags, ServiceInfo::new);
            else result.activityInfo = copy(result.activityInfo, flags, ActivityInfo::new);
        }

        if (pkg == null) {
            for (ResolveInfo result : installed.get())
                if (result.activityInfo != null && !self(result.activityInfo.packageName)) results.add(result);
            XrIntentFilters.rank(results);
        } else if (results.isEmpty() && pkg.equals(context.getPackageName())) {
            return installed.get();
        }
        return results;
    }

    @Override public ActivityInfo getReceiverInfo(ComponentName name, int flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.receivers, Integer.toUnsignedLong(flags), ActivityInfo::new);
        return info != null ? info : super.getReceiverInfo(name, flags);
    }
    @Override public ActivityInfo getReceiverInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ActivityInfo info = component(name, context.receivers, flags.getValue(), ActivityInfo::new);
        return info != null ? info : super.getReceiverInfo(name, flags);
    }
    @Override public ProviderInfo resolveContentProvider(String name, int flags) {
        ProviderInfo info = context.providers.resolve(name, Integer.toUnsignedLong(flags));
        return info == null ? super.resolveContentProvider(name, flags)
                : copy(info, Integer.toUnsignedLong(flags), ProviderInfo::new);
    }
    @Override public ProviderInfo resolveContentProvider(String name, ComponentInfoFlags flags) {
        ProviderInfo info = context.providers.resolve(name, flags.getValue());
        return info == null ? super.resolveContentProvider(name, flags)
                : copy(info, flags.getValue(), ProviderInfo::new);
    }
    @Override public ProviderInfo getProviderInfo(ComponentName name, int flags) throws NameNotFoundException {
        ProviderInfo info = component(name, context.providers, Integer.toUnsignedLong(flags), ProviderInfo::new);
        return info != null ? info : super.getProviderInfo(name, flags);
    }
    @Override public ProviderInfo getProviderInfo(ComponentName name, ComponentInfoFlags flags) throws NameNotFoundException {
        ProviderInfo info = component(name, context.providers, flags.getValue(), ProviderInfo::new);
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

    // Keep Android's version selection and signing identity. Only the installed
    // package name is translated before applying the same archive view as above.
    private VersionedPackage installed(VersionedPackage requested) {
        return new VersionedPackage(context.getPackageName(), requested.getLongVersionCode());
    }

    @Override public PackageInfo getPackageInfo(VersionedPackage pkg, int flags) throws NameNotFoundException {
        if (!self(pkg.getPackageName())) return super.getPackageInfo(pkg, flags);
        return describe(super.getPackageInfo(installed(pkg), flags), Integer.toUnsignedLong(flags));
    }

    @Override public PackageInfo getPackageInfo(VersionedPackage pkg, PackageInfoFlags flags)
            throws NameNotFoundException {
        if (!self(pkg.getPackageName())) return super.getPackageInfo(pkg, flags);
        return describe(super.getPackageInfo(installed(pkg), flags), flags.getValue());
    }

    @Override public PackageInfo getPackageInfo(String name, int flags) throws NameNotFoundException {
        if (!self(name)) return super.getPackageInfo(name, flags);
        return describe(super.getPackageInfo(context.getPackageName(), flags), Integer.toUnsignedLong(flags));
    }

    @Override public PackageInfo getPackageInfo(String name, PackageInfoFlags flags) throws NameNotFoundException {
        if (!self(name)) return super.getPackageInfo(name, flags);
        return describe(super.getPackageInfo(context.getPackageName(), flags), flags.getValue());
    }
}
