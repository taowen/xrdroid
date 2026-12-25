// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.BroadcastReceiver;
import android.content.IntentFilter;
import android.content.Intent;
import android.content.pm.ProviderInfo;
import android.os.Bundle;
import android.os.Parcelable;
import android.os.IBinder;
import android.os.IInterface;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.HashMap;
import java.util.Objects;
import java.util.IdentityHashMap;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;

/** Preserve Framework holders on private, non-exported worker routes.
 * The receiving archive controls which registrations can be imported. */
final class XrProcessProviders {
    static final String EXTRA = "com.xrdroid.venture.PROVIDERS";
    private static List<Entry> published = Collections.emptyList();
    // Keep BinderProxy liveness current without retaining a guest Context
    // or issuing synchronous pings on the main thread.
    private static final IBinder.DeathRecipient PROVIDER_DEATH =
            () -> Log.i("XrGame", "Imported provider transport died");

    private static final class Entry {
        final Parcelable holder;
        final ProviderInfo info;
        final IBinder binder;

        // Keep an enabled remote declaration even when its process has
        // not published a holder yet. It is never sent to another worker.
        Entry(ProviderInfo declaration) {
            info = new ProviderInfo(declaration);
            holder = null;
            binder = null;
        }

        boolean live() { return binder != null && binder.isBinderAlive(); }

        Entry(Object value, Field metadata, Field provider) throws IllegalAccessException {
            holder = (Parcelable) value;
            info = (ProviderInfo) metadata.get(value);
            binder = ((IInterface) provider.get(value)).asBinder();
        }

        boolean matches(ProviderInfo declared, XrStubContext context) {
            return declared.name.equals(info.name) && declared.packageName.equals(info.packageName)
                    && declared.authority.equals(info.authority)
                    && Objects.equals(declared.processName, info.processName)
                    && declared.exported == info.exported && !info.multiprocess && info.enabled
                    && info.applicationInfo != null
                    && declared.packageName.equals(info.applicationInfo.packageName)
                    && info.applicationInfo.uid == context.mAppInfo.uid
                    && Objects.equals(info.applicationInfo.sourceDir, context.mAppInfo.sourceDir);
        }
    }

    private static XrStubContext owner;
    private static BroadcastReceiver panelListener;
    private static String session;
    private static XrStubContext authorityOwner;
    private static Set<String> archiveAuthorities = Collections.emptySet();

    // A process may import a provider whose owner dies later. The resulting
    // ActivityThread cache miss must not resolve to a different installed UID.
    static synchronized boolean ownsAuthority(String guest, String authority) {
        return authorityOwner != null && guest.equals(authorityOwner.mPkg)
                && archiveAuthorities.contains(authority);
    }

    static synchronized void reserve(XrStubContext context, ProviderInfo[] providers) {
        Set<String> authorities = new HashSet<>();
        for (ProviderInfo info : providers) {
            if (info == null || info.authority == null || !context.mPkg.equals(info.packageName)) continue;
            // Export controls access by other apps. It does not transfer
            // ownership to a system-installed copy during worker startup.
            for (String authority : info.authority.split(";"))
                if (!authority.isEmpty()) authorities.add(authority);
        }
        authorityOwner = context;
        archiveAuthorities = authorities;
    }

    private XrProcessProviders() {}

    private static ArrayList<Parcelable> liveHolders(boolean toPanel) {
        List<Entry> batch;
        synchronized (XrProcessProviders.class) {
            if (published.isEmpty()) return null;
            batch = published;
        }
        // The list is immutable after publication. Do not hold the lock while
        // probing remote transports or creating a Framework parcel slice.
        ArrayList<Parcelable> live = new ArrayList<>();
        for (Entry entry : batch) {
            // A live panel already owns its main providers. Do not send its
            // imported Binder proxies back on every worker callback.
            if (toPanel && !(entry.binder instanceof android.os.Binder)) continue;
            if (!entry.info.multiprocess && entry.live()) live.add(entry.holder);
        }
        return live.isEmpty() ? null : live;
    }

    static void attach(Intent intent, String id, boolean toPanel) {
        if (id == null) return;
        synchronized (XrProcessProviders.class) {
            if (!id.equals(session)) return;
        }
        ArrayList<Parcelable> live = liveHolders(toPanel);
        if (live == null) return;
        List<Entry> batch;
        synchronized (XrProcessProviders.class) {
            if (!id.equals(session) || published.isEmpty()) return;
            batch = published;
        }
        try {
            // ProviderInfo can include large ApplicationInfo and metadata.
            // Framework slices the list to avoid a single oversized transaction.
            Parcelable slice = (Parcelable) Class.forName("android.content.pm.ParceledListSlice")
                    .getConstructor(List.class).newInstance(live);
            synchronized (XrProcessProviders.class) {
                if (published == batch) intent.putExtra(EXTRA, slice);
            }
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("Cannot parcel private provider holders", e);
        }
    }

    // Framework ParceledListSlice instances are single-use on recent Android
    // releases. Route Intents can be parcelled again by the system service
    // manager (for example bind then unbind), so system-delivered envelopes
    // carry a plain Parcelable array list that can be written repeatedly.
    static void attachDeliver(Intent intent, String id, boolean toPanel) {
        if (id == null) return;
        List<Entry> batch;
        synchronized (XrProcessProviders.class) {
            if (!id.equals(session) || published.isEmpty()) return;
            batch = published;
        }
        ArrayList<Parcelable> live = liveHolders(toPanel);
        if (live == null) return;
        synchronized (XrProcessProviders.class) {
            if (published == batch) intent.putParcelableArrayListExtra(EXTRA, live);
        }
    }

    private static Object delivered(Intent envelope) {
        if (envelope == null || !envelope.hasExtra(EXTRA)) return null;
        Bundle extras = envelope.getExtras();
        return extras == null ? null : extras.get(EXTRA);
    }

    private static synchronized void publish(XrStubContext context, String id, List<Entry> batch) {
        if (id == null || id.isEmpty()) return;
        owner = context;
        session = id;
        published = batch;
    }

    // A worker may never start a component in the panel. Publish its local
    // holders once Application.onCreate has succeeded, without waking a panel.
    static void committed(XrStubContext context) {
        if (android.os.Build.VERSION.SDK_INT < 33) return;
        String id;
        synchronized (XrProcessProviders.class) {
            if (context != owner || published.isEmpty()) return;
            id = session;
        }
        try {
            Context host = context.getBaseContext().getApplicationContext();
            String action = XrStubRoutes.sessionAction("PROVIDERS_READY");
            if (action == null || !id.equals(XrStubRoutes.sessionId())
                    || !host.getPackageName().equals(XrStubRoutes.hostPackage())) return;
            if (!XrStubRuntime.inPanelProcess()) {
                Intent message = new Intent(action).setPackage(host.getPackageName())
                        .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY | Intent.FLAG_RECEIVER_FOREGROUND);
                attachDeliver(message, id, true);
                if (message.hasExtra(EXTRA)) host.sendBroadcast(message);
                return;
            }
            BroadcastReceiver listener = new BroadcastReceiver() {
                @Override public void onReceive(Context ignored, Intent message) {
                    if (this != panelListener || !action.equals(message.getAction())) return;
                    refresh(message, id);
                }
            };
            host.registerReceiver(listener, new IntentFilter(action), Context.RECEIVER_NOT_EXPORTED);
            panelListener = listener;
        } catch (RuntimeException error) {
            Log.w("XrGame", "Provider publication unavailable", error);
        }
    }

    static synchronized void discard(XrStubContext context) {
        if (authorityOwner == context) {
            archiveAuthorities = Collections.emptySet();
            authorityOwner = null;
        }
        if (owner != context) return;
        if (panelListener != null) {
            try { context.getBaseContext().getApplicationContext().unregisterReceiver(panelListener); }
            catch (RuntimeException error) { Log.w("XrGame", "Provider listener cleanup failed", error); }
            panelListener = null;
        }
        published = Collections.emptyList();
        session = null;
        owner = null;
    }

    // Either process can predate the sender, or outlive a previous sender.
    // Never reconstruct its Application or replace a live transport.
    static boolean refresh(Intent envelope, String id) {
        if (!envelope.hasExtra(EXTRA)) return true;
        List<Entry> before;
        XrStubContext context;
        synchronized (XrProcessProviders.class) {
            if (!id.equals(session) || published.isEmpty()) return true;
            before = published;
            context = owner;
        }
        Framework framework = null;
        boolean committed = false;
        try {
            Map<String, Entry> incoming = null;
            List<Entry> next = null;
            for (int i = 0; i < before.size(); ++i) {
                Entry old = before.get(i);
                if (old.live() || old.info.multiprocess) continue;
                if (incoming == null) incoming = Framework.read(delivered(envelope));
                Entry candidate = incoming.get(old.info.name);
                if (candidate == null || !candidate.live()) continue;
                if (!candidate.matches(old.info, context))
                    throw new IllegalStateException("Provider replacement mismatch " + old.info.name);
                if (framework == null) {
                    framework = new Framework(true);
                    next = new ArrayList<>(before);
                }
                if (old.binder != null) framework.removeDead(old.binder);
                next.set(i, framework.install(context.mApp, candidate.info, candidate));
                Log.i("XrGame", (old.binder == null ? "Imported late provider " : "Replaced dead provider ")
                        + old.info.name);
            }
            if (next != null) {
                synchronized (XrProcessProviders.class) {
                    if (published != before) return false;
                    published = next;
                    committed = true;
                }
            }
            return true;
        } catch (ReflectiveOperationException | RuntimeException error) {
            Log.w("XrGame", "Cannot refresh process providers", error);
            return false;
        } finally {
            if (!committed && framework != null) framework.rollback();
        }
    }

    static void install(XrStubContext context, ProviderInfo[] providers, Intent envelope)
            throws ReflectiveOperationException {
        if (providers == null || providers.length == 0) return;
        String process = XrStubRoutes.processName();
        String pkg = context.getPackageName();
        if (process == null || process.isEmpty()) process = pkg;
        String sessionId = XrStubRoutes.sessionId();
        Map<String, Entry> incoming = Collections.emptyMap();
        if (envelope != null && sessionId != null && !sessionId.isEmpty()
                && sessionId.equals(envelope.getStringExtra("TARGET_SESSION")) && envelope.hasExtra(EXTRA))
            incoming = Framework.read(delivered(envelope));
        List<ProviderInfo> observable = new ArrayList<>();
        List<Entry> batch = new ArrayList<>();
        List<ProviderInfo> local = new ArrayList<>();
        List<Entry> remote = new ArrayList<>();
        for (ProviderInfo info : providers) {
            if (info == null || info.authority == null || !pkg.equals(info.packageName)) continue;
            if (!info.enabled) continue;
            if (!info.exported && !info.multiprocess) observable.add(info);
            String owner = info.processName == null ? pkg : info.processName;
            // A service worker can share the logical process name with the activity
            // while running in another PID. Prefer the session's existing owner.
            Entry existing = incoming.get(info.name);
            if (!info.multiprocess && existing != null && existing.live()) {
                if (!existing.matches(info, context))
                    throw new IllegalStateException("Provider does not match archive " + info.name);
                remote.add(existing);
            } else if (info.multiprocess || process.equals(owner))
                local.add(new ProviderInfo(info));
            else
                batch.add(new Entry(info));
        }
        // Subscriptions belong to the declaration and can outlive a remote
        // holder. A worker with no local providers may still subscribe.
        context.installObservers(observable);
        if (local.isEmpty() && remote.isEmpty()) {
            if (!batch.isEmpty()) publish(context, sessionId, batch);
            return;
        }
        // ActivityThread installs providers with the attached Application before
        // Application.onCreate. Provider.getContext() must expose that same object.
        android.app.Application application = context.mApp;
        if (application == null) throw new IllegalStateException("Provider installation before Application.attach");
        Framework framework = new Framework(!remote.isEmpty());
        context.pendingProviders = framework;
        // A local provider may query another process during its own onCreate.
        int imported = 0;
        for (Entry entry : remote) {
            ProviderInfo info = entry.info;
            if (!entry.live()) {
                if (process.equals(info.processName == null ? pkg : info.processName))
                    local.add(new ProviderInfo(info));
                else
                    batch.add(new Entry(info));
                continue;
            }
            batch.add(framework.install(application, info, entry));
            imported++;
        }
        // A remote that died between selection and import can now be local.
        local.sort((a, b) -> Integer.compare(b.initOrder, a.initOrder));
        for (ProviderInfo info : local) {
            batch.add(framework.install(application, prepare(context, info), null));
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
        private final Field metadata = holder.getField("info");
        private final Class<?> type = Class.forName("android.app.ActivityThread");
        private final Object thread = type.getMethod("currentActivityThread").invoke(null);
        private final Method install = type.getDeclaredMethod("installProvider", Context.class,
                holder, ProviderInfo.class, boolean.class, boolean.class, boolean.class);

        static Map<String, Entry> read(Object source) throws ReflectiveOperationException {
            Class<?> holder = Class.forName("android.app.ContentProviderHolder");
            Field metadata = holder.getField("info");
            Field provider = holder.getField("provider");
            List<?> entries;
            if (source instanceof List) {
                entries = (List<?>) source;
            } else if (source instanceof Object[]) {
                entries = java.util.Arrays.asList((Object[]) source);
            } else {
                Class<?> type = Class.forName("android.content.pm.ParceledListSlice");
                entries = (List<?>) type.getMethod("getList").invoke(type.cast(source));
            }
            Map<String, Entry> result = new HashMap<>();
            for (Object value : entries) {
                Entry entry = new Entry(holder.cast(value), metadata, provider);
                if (result.put(entry.info.name, entry) != null)
                    throw new IllegalArgumentException("Duplicate provider " + entry.info.name);
            }
            return result;
        }

        private final Map<?, ?> authorities = index("mProviderMap");
        private final Map<?, ?> local = index("mLocalProviders");
        private final Map<?, ?> names = index("mLocalProvidersByName");
        private final Map<?, ?> references;
        private final Field client;
        private final Set<Object> added = Collections.newSetFromMap(new IdentityHashMap<>());
        private final List<IBinder> watched = new ArrayList<>();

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
            for (IBinder binder : watched) binder.unlinkToDeath(PROVIDER_DEATH, 0);
            watched.clear();
        }

        Framework(boolean importsProviders) throws ReflectiveOperationException {
            references = importsProviders ? index("mProviderRefCountMap") : null;
            client = importsProviders ? Class.forName("android.app.ActivityThread$ProviderRefCount")
                    .getDeclaredField("client") : null;
            if (client != null) client.setAccessible(true);
            install.setAccessible(true);
        }

        void removeDead(IBinder binder) throws ReflectiveOperationException {
            Method died = type.getDeclaredMethod("handleUnstableProviderDiedLocked",
                    IBinder.class, boolean.class);
            died.setAccessible(true);
            synchronized (authorities) {
                // The guest transport has no system_server provider connection.
                if (references.containsKey(binder)) died.invoke(thread, binder, false);
            }
        }

        Entry install(Context context, ProviderInfo info, Entry imported)
                throws ReflectiveOperationException {
            Parcelable source = imported == null ? null : imported.holder;
            IBinder binder = imported == null ? null : imported.binder;
            try {
                boolean existing;
                synchronized (authorities) {
                    existing = binder == null
                            ? names.containsKey(new android.content.ComponentName(info.packageName, info.name))
                            : references.containsKey(binder);
                }
                // Never hold ActivityThread's provider lock across guest code.
                if (!existing && binder != null) {
                    try {
                        binder.linkToDeath(PROVIDER_DEATH, 0);
                        watched.add(binder);
                    } catch (android.os.RemoteException dead) {
                        throw new IllegalStateException("Provider died during import " + info.name, dead);
                    }
                }
                Object result = install.invoke(thread, context, source, info, false, true, true);
                if (result == null || provider.get(result) == null)
                    throw new IllegalStateException("Missing provider transport " + info.name);
                Entry registered = new Entry(result, metadata, provider);
                IBinder transport = registered.binder;
                if (!existing) {
                    synchronized (authorities) {
                        Object record = binder == null ? local.get(transport) : references.get(transport);
                        if (record != null) {
                            added.add(record);
                            if (binder != null) added.add(client.get(record));
                        }
                    }
                }
                return registered;
            } catch (InvocationTargetException error) {
                throw new IllegalStateException("Provider initialization failed " + info.name, error.getCause());
            }
        }
    }
}
