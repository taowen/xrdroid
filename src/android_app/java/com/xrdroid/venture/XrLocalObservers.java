// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ContentResolver;
import android.content.pm.ProviderInfo;
import android.net.Uri;
import android.os.IInterface;
import android.os.IBinder;
import android.util.Log;
import java.lang.reflect.*;
import java.util.*;

/** Notification bus for non-exported providers created inside this worker.
 * No system URI is opened and no private URI is published outside the worker. */
final class XrLocalObservers implements InvocationHandler {
    private final Object system;
    private final Set<String> authorities;
    private final Method changed;
    private final java.util.concurrent.atomic.AtomicBoolean firstDelivery = new java.util.concurrent.atomic.AtomicBoolean();
    private final List<Entry> observers = new ArrayList<>();

    private static final class Entry {
        final Uri uri;
        final boolean descendants;
        final IInterface observer;
        final int user;
        Entry(Uri uri, boolean descendants, IInterface observer, int user) {
            this.uri = uri;
            this.descendants = descendants;
            this.observer = observer;
            this.user = user;
        }
        boolean matches(Uri target, int targetUser, int flags) {
            if (user != targetUser || !uri.getAuthority().equals(target.getAuthority())) return false;
            List<String> registered = uri.getPathSegments(), path = target.getPathSegments();
            int common = Math.min(registered.size(), path.size());
            if (!registered.subList(0, common).equals(path.subList(0, common))) return false;
            if (registered.size() < path.size()) return descendants;
            return !descendants || (flags & ContentResolver.NOTIFY_SKIP_NOTIFY_FOR_DESCENDANTS) == 0;
        }
    }

    private XrLocalObservers(Object system, Set<String> authorities) throws ReflectiveOperationException {
        this.system = system;
        this.authorities = authorities;
        changed = Class.forName("android.database.IContentObserver").getMethod("onChangeEtc",
                boolean.class, Uri[].class, int.class, int.class);
    }

    private volatile boolean retired;
    private Field serviceField;

    // Retire by handler identity. A failed bootstrap may unwind after another
    // context took the slot, or before the provider batch was published.
    void discard() {
        synchronized (XrLocalObservers.class) {
            retired = true;
            synchronized (observers) { observers.clear(); }
            try {
                Object current = serviceField.get(null);
                Object previous = current;
                while (previous != null && Proxy.isProxyClass(previous.getClass())) {
                    InvocationHandler handler = Proxy.getInvocationHandler(previous);
                    if (!(handler instanceof XrLocalObservers)) break;
                    XrLocalObservers layer = (XrLocalObservers) handler;
                    if (!layer.retired) break;
                    previous = layer.system;
                }
                if (current != previous) serviceField.set(null, previous);
            } catch (ReflectiveOperationException | RuntimeException error) {
                Log.w("XrGame", "Private observer cleanup failed", error);
            }
        }
    }

    static synchronized XrLocalObservers install(List<ProviderInfo> local) {
        Set<String> names = new HashSet<>();
        for (ProviderInfo info : local) if (!info.exported && !info.multiprocess)
            Collections.addAll(names, info.authority.split(";"));
        if (names.isEmpty()) return null;
        try {
            Class<?> api = Class.forName("android.content.IContentService");
            Field field = ContentResolver.class.getDeclaredField("sContentService");
            field.setAccessible(true);
            Object previous = field.get(null);
            if (previous == null) {
                Method get = ContentResolver.class.getDeclaredMethod("getContentService");
                get.setAccessible(true);
                previous = get.invoke(null);
            }
            if (!api.isInstance(previous)) throw new IllegalStateException("Content service absent");
            XrLocalObservers layer = new XrLocalObservers(previous, names);
            layer.serviceField = field;
            Object proxy = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api}, layer);
            field.set(null, proxy);
            Log.i("XrGame", "Private observer authorities=" + names.size());
            return layer;
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            Log.w("XrGame", "Private observer support unavailable", e);
            return null;
        }
    }

    private boolean local(Uri uri) {
        return !retired && uri != null && "content".equals(uri.getScheme()) && authorities.contains(uri.getAuthority());
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        String name = method.getName();
        if ("registerContentObserver".equals(name) && args.length >= 4 && args[0] instanceof Uri
                && local((Uri) args[0]) && args[2] instanceof IInterface) {
            Entry entry = new Entry((Uri) args[0], (boolean) args[1], (IInterface) args[2], (int) args[3]);
            synchronized (observers) { if (!retired) observers.add(entry); }
            Log.d("XrGame", "Private observer registered");
            return null;
        }
        if ("unregisterContentObserver".equals(name) && args[0] instanceof IInterface) {
            IBinder key = ((IInterface) args[0]).asBinder();
            synchronized (observers) { observers.removeIf(e -> e.observer.asBinder() == key); }
            // The same observer may also have subscriptions to system providers.
        }
        if ("notifyChange".equals(name) && args.length >= 5 && args[0] instanceof Uri[]) {
            Uri[] all = (Uri[]) args[0];
            List<Uri> owned = new ArrayList<>(), other = new ArrayList<>();
            for (Uri uri : all) (local(uri) ? owned : other).add(uri);
            if (!owned.isEmpty()) {
                deliver(owned, (IInterface) args[1], (boolean) args[2], (int) args[3], (int) args[4]);
                if (other.isEmpty()) return null;
                args = args.clone();
                args[0] = other.toArray(new Uri[0]);
            }
        }
        try { return method.invoke(system, args); }
        catch (InvocationTargetException error) { throw error.getCause(); }
    }

    private void deliver(List<Uri> uris, IInterface origin, boolean includeSelf, int flags, int user)
            throws Throwable {
        List<Entry> snapshot;
        synchronized (observers) { snapshot = new ArrayList<>(observers); }
        // ContentService collects in notification order. UID, flags and user
        // are fixed for this private send. Overlapping registrations append
        // multiple matches to the same observer's single callback.
        IBinder source = origin == null ? null : origin.asBinder();
        Map<IInterface, List<Uri>> batches = new LinkedHashMap<>();
        for (Uri uri : uris) {
            for (Entry entry : snapshot) {
                if (!entry.matches(uri, user, flags)) continue;
                if (!includeSelf && source != null && source == entry.observer.asBinder()) continue;
                batches.computeIfAbsent(entry.observer, ignored -> new ArrayList<>()).add(uri);
            }
        }
        int delivered = 0;
        for (Map.Entry<IInterface, List<Uri>> batch : batches.entrySet()) {
            if (retired) return;
            IInterface observer = batch.getKey();
            boolean self = source != null && source == observer.asBinder();
            try {
                changed.invoke(observer, self, batch.getValue().toArray(new Uri[0]), flags, user);
                delivered++;
            } catch (InvocationTargetException e) {
                if (!(e.getCause() instanceof android.os.RemoteException)) throw e.getCause();
                synchronized (observers) { observers.removeIf(entry -> entry.observer == observer); }
            }
        }
        if (delivered != 0 && firstDelivery.compareAndSet(false, true))
            Log.i("XrGame", "First private observer delivery confirmed");
    }
}
