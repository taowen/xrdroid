// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.AppComponentFactory;
import android.app.Application;
import android.content.ContentProvider;
import android.content.pm.PackageInfo;
import android.content.pm.ProviderInfo;
import android.util.Log;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.Map;

/** Process-local provider declarations. Nothing here publishes an authority to other apps. */
final class XrProviders {
    private final ArrayList<ProviderInfo> startup = new ArrayList<>();
    private final Map<String, ProviderInfo> authorities = new HashMap<>();
    private final Map<String, String> attachedNames = new HashMap<>();
    final android.content.ContentResolver resolver;
    final boolean observers;
    final XrProcesses processes;

    XrProviders(PackageInfo archive, android.content.Context base, XrProcesses processes) {
        this.processes = processes;
        resolver = archive.providers == null ? base.getContentResolver() : XrContentResolver.create(base, this);
        String host = base.getPackageName();
        if (archive.providers == null) {
            observers = false;
            return;
        }
        for (ProviderInfo info : archive.providers) {
            if (!info.enabled || info.authority == null) continue;
            for (String name : info.authority.split(";")) authorities.put(name, info);
            if (info.multiprocess || processes.local(info))
                startup.add(info);
        }
        // Apps commonly compute authorities using Context.getPackageName().
        // Only add aliases for actual declarations, never for external packages.
        String prefix = archive.packageName + ".";
        for (ProviderInfo info : archive.providers) {
            if (!info.enabled || info.authority == null) continue;
            String names = info.authority;
            for (String name : info.authority.split(";")) {
                if (!name.startsWith(prefix)) continue;
                String alias = host + name.substring(prefix.length() - 1);
                if (authorities.putIfAbsent(alias, info) == null) names += ";" + alias;
            }
            // Some providers resolve the complete ProviderInfo.authority value
            // during attachInfo, before splitting the individual authorities.
            attachedNames.put(info.name, names);
            authorities.putIfAbsent(names, info);
        }
        observers = resolver instanceof XrContentResolver && XrContentObservers.install(this);
        startup.sort(Comparator.comparingInt((ProviderInfo p) -> p.initOrder).reversed());
    }

    ProviderInfo resolve(String authority) { return authorities.get(authority); }

    // Called from the bootstrap provider, after Application.attach and before
    // Application.onCreate. attachInfo dispatches onCreate itself.
    void install(Application app) {
        AppComponentFactory factory = new AppComponentFactory();
        for (ProviderInfo info : startup) {
            try {
                ContentProvider provider = factory.instantiateProvider(app.getClassLoader(), info.name);
                ProviderInfo attached = new ProviderInfo(info);
                attached.authority = attachedNames.get(info.name);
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
