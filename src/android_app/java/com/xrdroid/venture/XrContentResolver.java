// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ContentProvider;
import android.content.ContentResolver;
import android.content.Context;
import android.content.IContentProvider;
import android.net.Uri;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;
import android.database.ContentObserver;
import java.util.Collection;
import java.util.ArrayList;
import android.util.Log;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.concurrent.ConcurrentHashMap;

/** Local transports use Android's own validation, cursors and descriptor handling.
 * External transports retain the system resolver's stable/unstable reference counts. */
final class XrContentResolver extends ContentResolver {
    private final XrProviders providers;
    private final ContentResolver system;
    private final ConcurrentHashMap<String, IContentProvider> local = new ConcurrentHashMap<>();

    // These framework callbacks are absent from android.jar. Probe once, without
    // changing ART policy. Never partially install a resolver on an incompatible OS.
    private final Method transport, stable, existing, unstable, release, releaseUnstable, died;

    static ContentResolver create(Context base, XrProviders providers) {
        try {
            return new XrContentResolver(base, providers);
        } catch (ReflectiveOperationException | LinkageError | SecurityException e) {
            Log.w("XrGame", "Local provider transport unavailable", e);
            return base.getContentResolver();
        }
    }

    private XrContentResolver(Context base, XrProviders providers) throws ReflectiveOperationException {
        super(base);
        this.providers = providers;
        system = base.getContentResolver();
        transport = ContentProvider.class.getMethod("getIContentProvider");
        stable = ContentResolver.class.getMethod("acquireProvider", String.class);
        existing = ContentResolver.class.getMethod("acquireExistingProvider", Uri.class);
        unstable = ContentResolver.class.getMethod("acquireUnstableProvider", String.class);
        release = ContentResolver.class.getMethod("releaseProvider", IContentProvider.class);
        releaseUnstable = ContentResolver.class.getMethod("releaseUnstableProvider", IContentProvider.class);
        died = ContentResolver.class.getMethod("unstableProviderDied", IContentProvider.class);
    }

    private static Object invoke(Method method, Object receiver, Object... args) {
        try {
            return method.invoke(receiver, args);
        } catch (IllegalAccessException e) {
            throw new IllegalStateException(method.getName(), e);
        } catch (InvocationTargetException e) {
            Throwable cause = e.getCause();
            if (cause instanceof RuntimeException) throw (RuntimeException) cause;
            if (cause instanceof Error) throw (Error) cause;
            throw new IllegalStateException(method.getName(), cause);
        }
    }

    void publish(String name, ContentProvider provider) {
        local.put(name, (IContentProvider) invoke(transport, provider));
    }

    // Publish only a transport already attached in this process. Asking the
    // resolver recursively from this Binder call could deadlock two workers.
    Bundle exportLocal(String name) {
        if (name == null) return null;
        IContentProvider provider = local.get(name);
        if (provider == null) return null;
        Bundle reply = new Bundle();
        reply.putBinder("transport", ((IInterface) provider).asBinder());
        return reply;
    }

    private final ConcurrentHashMap<String, IContentProvider> remote = new ConcurrentHashMap<>();
    // A client may release its reference after the worker has died and been
    // replaced. Never forward those releases to the system resolver.
    private final java.util.Map<IContentProvider, Boolean> acquired =
            java.util.Collections.synchronizedMap(new java.util.WeakHashMap<>());

    private IContentProvider connect(android.content.pm.ProviderInfo info, boolean existingOnly) {
        IContentProvider cached = remote.get(info.name);
        if (cached != null && ((IInterface) cached).asBinder().isBinderAlive()) return cached;
        if (existingOnly || info.multiprocess || providers.processes.local(info)) return null;
        int worker = providers.processes.index(info);
        String authority = worker < 0 ? XrComponentFactory.STARTUP : XrProcesses.MAIN + ".game.worker" + worker;
        Bundle request = new Bundle();
        request.putString("name", info.name);
        Bundle reply = system.call(authority, "provider", XrComponentFactory.sessionId(), request);
        IBinder binder = reply == null ? null : reply.getBinder("transport");
        if (binder == null) return null;
        try {
            Method convert = Class.forName("android.content.ContentProviderNative")
                    .getMethod("asInterface", IBinder.class);
            IContentProvider proxy = (IContentProvider) invoke(convert, null, binder);
            if (proxy == null) return null;
            acquired.put(proxy, true);
            remote.put(info.name, proxy);
            return proxy;
        } catch (ReflectiveOperationException | SecurityException e) {
            if (used.add(info.name)) Log.w("XrGame", "Remote provider transport unavailable", e);
            return null;
        }
    }

    private boolean privateTransport(IContentProvider provider) {
        return local.containsValue(provider) || acquired.containsKey(provider);
    }

    private IContentProvider acquire(String authority, Method method) {
        android.content.pm.ProviderInfo info = providers.resolve(authority);
        if (info != null) {
            IContentProvider result = local.get(info.name);
            boolean inProcess = result != null;
            if (!inProcess) result = connect(info, method == existing);
            if (result != null && used.add(authority))
                Log.i("XrGame", (inProcess ? "Local" : "Remote") + " provider acquired: " + info.name);
            return result;
        }
        Object key = method == existing ? new Uri.Builder().scheme("content").authority(authority).build() : authority;
        return (IContentProvider) invoke(method, system, key);
    }

    private final java.util.Set<String> used = ConcurrentHashMap.newKeySet();

    // Even if this Android build cannot route observer registrations, a
    // private change must never be published under the installed app's URI.
    private Uri notification(Uri uri) {
        return providers.observers ? uri : XrContentObservers.map(providers, uri);
    }

    @Override public void notifyChange(Uri uri, ContentObserver observer) {
        system.notifyChange(notification(uri), observer);
    }
    @Override public void notifyChange(Uri uri, ContentObserver observer, boolean sync) {
        system.notifyChange(notification(uri), observer, sync);
    }
    @Override public void notifyChange(Uri uri, ContentObserver observer, int flags) {
        system.notifyChange(notification(uri), observer, flags);
    }
    @Override public void notifyChange(Collection<Uri> uris, ContentObserver observer, int flags) {
        if (providers.observers) {
            system.notifyChange(uris, observer, flags);
            return;
        }
        ArrayList<Uri> mapped = new ArrayList<>(uris.size());
        for (Uri uri : uris) mapped.add(notification(uri));
        system.notifyChange(mapped, observer, flags);
    }

    protected IContentProvider acquireProvider(Context context, String name) { return acquire(name, stable); }
    protected IContentProvider acquireExistingProvider(Context context, String name) { return acquire(name, existing); }
    protected IContentProvider acquireUnstableProvider(Context context, String name) { return acquire(name, unstable); }
    public boolean releaseProvider(IContentProvider provider) {
        return privateTransport(provider) || (boolean) invoke(release, system, provider);
    }
    public boolean releaseUnstableProvider(IContentProvider provider) {
        return privateTransport(provider) || (boolean) invoke(releaseUnstable, system, provider);
    }
    public void unstableProviderDied(IContentProvider provider) {
        if (!privateTransport(provider)) invoke(died, system, provider);
        else remote.values().removeIf(value -> value == provider);
    }
}
