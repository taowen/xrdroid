// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.AppComponentFactory;
import android.app.Application;
import android.content.ContentProvider;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.util.Log;

/** Process-local provider declarations. Nothing here publishes an authority to other apps. */
final class XrProviders extends XrComponents<ProviderInfo> {
    private final int[] startup;
    final android.content.ContentResolver resolver;
    final boolean observers;
    final XrProcesses processes;

    XrProviders(PackageInfo archive, android.content.Context base, XrProcesses processes) {
        super(Kind.PROVIDER, archive.providers);
        this.processes = processes;
        resolver = archive.providers == null ? base.getContentResolver() : XrContentResolver.create(base, this);
        startup = entries == null ? new int[0] : XrRuntime.registerProviders(base.getPackageName(), entries);
        observers = resolver instanceof XrContentResolver && XrContentObservers.install(this);
    }

    ProviderInfo resolve(String authority, long flags) {
        if (entries == null || authority == null || (flags & PackageManager.MATCH_SYSTEM_ONLY) != 0)
            return null;
        int index = XrRuntime.providerIndex(authority,
                (flags & PackageManager.MATCH_DISABLED_COMPONENTS) != 0);
        return index < 0 ? null : entries[index];
    }

    ProviderInfo resolve(String authority) { return resolve(authority, 0); }

    // Called from the bootstrap provider, after Application.attach and before
    // Application.onCreate. attachInfo dispatches onCreate itself.
    void install(Application app) {
        ClassLoader loader = app.getClassLoader();
        AppComponentFactory factory = XrComponentFactory.guestFactoryFor(loader);
        if (factory == null) factory = new AppComponentFactory();
        for (int index : startup) {
            ProviderInfo info = entries[index];
            try {
                ContentProvider provider = factory.instantiateProvider(loader, info.name);
                ProviderInfo attached = new ProviderInfo(info);
                attached.authority = XrRuntime.providerAuthorities(index);
                provider.attachInfo(app, attached);
                if (resolver instanceof XrContentResolver)
                    ((XrContentResolver) resolver).publish(info.name, provider);
                Log.i("XrGame", "Initialized " + info.name);
            } catch (ReflectiveOperationException | RuntimeException e) {
                throw new IllegalStateException("Cannot initialize private provider " + info.name, e);
            }
        }
    }
}
