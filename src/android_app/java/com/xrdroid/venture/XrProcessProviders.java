// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.Intent;
import android.content.pm.ProviderInfo;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.IdentityHashMap;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;

/** Private provider transports travel only on explicit, non-exported service
 * routes. The receiving worker takes metadata from its own archive. */
final class XrProcessProviders {
    static final String EXTRA = "com.xrdroid.venture.PROVIDERS";
    private static Bundle published = new Bundle();
    private static XrStubContext owner;
    private static String session;
    private static XrStubContext authorityOwner;
    private static Set<String> privateAuthorities = Collections.emptySet();

    // A process may import a provider whose owner dies later. The resulting
    // ActivityThread cache miss must not resolve to a different installed UID.
    static synchronized boolean isPrivateAuthority(String guest, String authority) {
        return authorityOwner != null && guest.equals(authorityOwner.mPkg)
                && privateAuthorities.contains(authority);
    }

    private static synchronized void reserve(XrStubContext context, Set<String> authorities) {
        authorityOwner = context;
        privateAuthorities = authorities;
    }

    private XrProcessProviders() {}

    static void attach(Intent intent, String id) {
        Bundle batch, snapshot;
        synchronized (XrProcessProviders.class) {
            if (id == null || !id.equals(session) || published.isEmpty()) return;
            batch = published;
            snapshot = new Bundle(batch);
        }
        // Never hold the publication lock while asking a transport about
        // its lifetime. A previously forwarded remote owner may have died.
        Bundle live = new Bundle();
        for (String key : snapshot.keySet()) {
            IBinder binder = snapshot.getBinder(key);
            if (binder != null && binder.isBinderAlive()) live.putBinder(key, binder);
        }
        synchronized (XrProcessProviders.class) {
            if (batch != published) return;
            // Another sender can prune this same batch while we inspect it.
            // Keep its live entries, and never resurrect an entry it removed.
            for (String key : snapshot.keySet()) {
                if (live.getBinder(key) == null) batch.remove(key);
                else if (batch.getBinder(key) == null) live.remove(key);
            }
            if (!live.isEmpty()) intent.putExtra(EXTRA, live);
        }
    }

    private static synchronized void publish(XrStubContext context, String id, Bundle batch) {
        if (id == null || id.isEmpty()) return;
        owner = context;
        session = id;
        published = batch;
    }

    static synchronized void discard(XrStubContext context) {
        if (authorityOwner == context) {
            privateAuthorities = Collections.emptySet();
            authorityOwner = null;
        }
        if (owner != context) return;
        published = new Bundle();
        session = null;
        owner = null;
    }

    static void install(XrStubContext context, ProviderInfo[] providers, Intent envelope)
            throws ReflectiveOperationException {
        if (providers == null || providers.length == 0) return;
        String process = XrStubRoutes.processName();
        String pkg = context.getPackageName();
        if (process == null || process.isEmpty()) process = pkg;
        String sessionId = XrStubRoutes.sessionId();
        Bundle incoming = envelope != null && sessionId != null && !sessionId.isEmpty()
                && sessionId.equals(envelope.getStringExtra("TARGET_SESSION"))
                ? envelope.getBundleExtra(EXTRA) : null;
        Set<String> reserved = new HashSet<>();
        List<ProviderInfo> local = new ArrayList<>();
        List<ProviderInfo> remote = new ArrayList<>();
        for (ProviderInfo info : providers) {
            if (info == null || info.authority == null || !pkg.equals(info.packageName)) continue;
            if (!info.exported) {
                for (String authority : info.authority.split(";"))
                    if (!authority.isEmpty()) reserved.add(authority);
            }
            if (!info.enabled) continue;
            String owner = info.processName == null ? pkg : info.processName;
            // A service worker can share the logical process name with the activity
            // while running in another PID. Prefer the session's existing owner.
            IBinder existing = incoming == null ? null : incoming.getBinder(info.name);
            if (!info.multiprocess && existing != null && existing.isBinderAlive())
                remote.add(new ProviderInfo(info));
            else if (info.multiprocess || process.equals(owner))
                local.add(new ProviderInfo(info));
        }
        reserve(context, reserved);
        if (local.isEmpty() && remote.isEmpty()) return;
        // ActivityThread installs providers with the attached Application before
        // Application.onCreate. Provider.getContext() must expose that same object.
        android.app.Application application = context.mApp;
        if (application == null) throw new IllegalStateException("Provider installation before Application.attach");
        Bundle batch = new Bundle();
        Framework framework = new Framework(!remote.isEmpty());
        context.pendingProviders = framework;
        // A local provider may query another process during its own onCreate.
        int imported = 0;
        for (ProviderInfo info : remote) {
            IBinder binder = incoming.getBinder(info.name);
            if (binder == null || !binder.isBinderAlive()) {
                if (process.equals(info.processName == null ? pkg : info.processName)) local.add(info);
                continue;
            }
            IBinder registered = framework.install(application, prepare(context, info), binder);
            batch.putBinder(info.name, registered);
            imported++;
        }
        // A remote that died between selection and import can now be local.
        context.installObservers(local);
        local.sort((a, b) -> Integer.compare(b.initOrder, a.initOrder));
        for (ProviderInfo info : local) {
            IBinder binder = framework.install(application, prepare(context, info), null);
            batch.putBinder(info.name, binder);
        }
        publish(context, sessionId, batch);
        Log.i("XrGame", "Provider initialization process=" + process + " count=" + local.size()
                + " imported=" + imported);
    }

    private static ProviderInfo prepare(XrStubContext context, ProviderInfo info) {
        // attachInfo exposes this metadata to the provider. Synthetic host aliases
        // become part of guest-built content URIs and break observer registration.
        info.applicationInfo = context.mAppInfo;
        return info;
    }

    // Mirror ActivityThread's local installation without publishing guest
    // authorities to system_server. The runtime owns the transport lifetime.
    static final class Framework {
        private final Class<?> holder = Class.forName("android.app.ContentProviderHolder");
        private final Field provider = holder.getField("provider");
        private final Class<?> type = Class.forName("android.app.ActivityThread");
        private final Object thread = type.getMethod("currentActivityThread").invoke(null);
        private final Method install = type.getDeclaredMethod("installProvider", Context.class,
                holder, ProviderInfo.class, boolean.class, boolean.class, boolean.class);

        private final Constructor<?> newHolder;
        private final Method asInterface;
        private final Field noReleaseNeeded;

        private final Map<?, ?> authorities = index("mProviderMap");
        private final Map<?, ?> local = index("mLocalProviders");
        private final Map<?, ?> names = index("mLocalProvidersByName");
        private final Map<?, ?> references;
        private final Field client;
        private final Set<Object> added = Collections.newSetFromMap(new IdentityHashMap<>());

        private Map<?, ?> index(String name) throws ReflectiveOperationException {
            Field field = type.getDeclaredField(name);
            field.setAccessible(true);
            return (Map<?, ?>) field.get(thread);
        }

        // Only records returned by this install batch belong to the failed
        // Application. Other providers can be acquired inside guest callbacks.
        void rollback() {
            synchronized (authorities) {
                for (Map<?, ?> map : new Map<?, ?>[]{authorities, names, local, references}) {
                    if (map == null) continue;
                    java.util.Iterator<?> values = map.values().iterator();
                    while (values.hasNext()) if (added.contains(values.next())) values.remove();
                }
            }
        }

        Framework(boolean importsProviders) throws ReflectiveOperationException {
            newHolder = importsProviders ? holder.getConstructor(ProviderInfo.class) : null;
            asInterface = importsProviders ? Class.forName("android.content.ContentProviderNative")
                    .getMethod("asInterface", IBinder.class) : null;
            noReleaseNeeded = importsProviders ? holder.getField("noReleaseNeeded") : null;
            references = importsProviders ? index("mProviderRefCountMap") : null;
            client = importsProviders ? Class.forName("android.app.ActivityThread$ProviderRefCount")
                    .getDeclaredField("client") : null;
            if (client != null) client.setAccessible(true);
            install.setAccessible(true);
        }

        IBinder install(Context context, ProviderInfo info, IBinder binder)
                throws ReflectiveOperationException {
            Object source = null;
            if (binder != null) {
                source = newHolder.newInstance(info);
                provider.set(source, asInterface.invoke(null, binder));
                noReleaseNeeded.setBoolean(source, true);
            }
            try {
                boolean existing;
                synchronized (authorities) {
                    existing = binder == null
                            ? names.containsKey(new android.content.ComponentName(info.packageName, info.name))
                            : references.containsKey(binder);
                }
                // Never hold ActivityThread's provider lock across guest code.
                Object result = install.invoke(thread, context, source, info, false, true, true);
                if (result == null || provider.get(result) == null)
                    throw new IllegalStateException("Missing provider transport " + info.name);
                IBinder transport = ((IInterface) provider.get(result)).asBinder();
                if (!existing) {
                    synchronized (authorities) {
                        Object record = binder == null ? local.get(transport) : references.get(transport);
                        if (record != null) {
                            added.add(record);
                            if (binder != null) added.add(client.get(record));
                        }
                    }
                }
                return transport;
            } catch (InvocationTargetException error) {
                throw new IllegalStateException("Provider initialization failed " + info.name, error.getCause());
            }
        }
    }
}
