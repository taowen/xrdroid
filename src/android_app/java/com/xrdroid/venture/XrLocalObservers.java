// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ContentResolver;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ProviderInfo;
import android.net.Uri;
import android.os.IInterface;
import android.os.IBinder;
import android.util.Log;
import java.lang.reflect.*;
import java.util.*;

/** Private changes stay within the selected archive, profile and session.
 * No private authority is registered with the system ContentService. */
final class XrLocalObservers implements InvocationHandler {
    private final Context host;
    private final String action;
    private BroadcastReceiver listener;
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

    private XrLocalObservers(Context host, Object system, Set<String> authorities) throws ReflectiveOperationException {
        this.host = host;
        action = android.os.Build.VERSION.SDK_INT >= 33 && host != null
                && host.getPackageName().equals(XrStubRoutes.hostPackage()) ? XrStubRoutes.observerAction() : null;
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
        updateSubscription();
    }

    static synchronized XrLocalObservers install(Context host, List<ProviderInfo> providers) {
        Set<String> names = new HashSet<>();
        for (ProviderInfo info : providers)
            for (String name : info.authority.split(";")) if (!name.isEmpty()) names.add(name);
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
            XrLocalObservers layer = new XrLocalObservers(host, previous, names);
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

    // Serialize registration changes, but release the observer list lock
    // before calling Framework. The last unsubscribe also drops the receiver.
    private synchronized void updateSubscription() {
        if (action == null) return;
        boolean needed;
        synchronized (observers) { needed = !retired && !observers.isEmpty(); }
        if (!needed && listener != null) {
            try { host.unregisterReceiver(listener); }
            catch (RuntimeException e) { Log.w("XrGame", "Private observer unregister failed", e); }
            listener = null;
        }
        if (!needed || listener != null) return;
        BroadcastReceiver receiver = new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent message) {
                if (retired || !action.equals(message.getAction())
                        || message.getIntExtra("pid", -1) == android.os.Process.myPid()) return;
                ArrayList<Uri> uris = message.getParcelableArrayListExtra("uris", Uri.class);
                if (uris == null || uris.isEmpty()) return;
                for (Uri uri : uris) if (!local(uri)) return;
                try {
                    deliver(uris, null, false, message.getIntExtra("flags", 0), message.getIntExtra("user", -1));
                } catch (ReflectiveOperationException e) {
                    Log.w("XrGame", "Private observer delivery failed", e);
                }
            }
        };
        try {
            host.registerReceiver(receiver, new IntentFilter(action), Context.RECEIVER_NOT_EXPORTED);
            listener = receiver;
        } catch (RuntimeException e) {
            Log.w("XrGame", "Private observer registration failed", e);
        }
    }

    private void publish(ArrayList<Uri> uris, int flags, int user) {
        if (action == null || retired) return;
        try {
            host.sendBroadcast(new Intent(action).setPackage(host.getPackageName())
                    .addFlags(Intent.FLAG_RECEIVER_REGISTERED_ONLY)
                    .putExtra("pid", android.os.Process.myPid()).putExtra("user", user)
                    .putExtra("flags", flags).putParcelableArrayListExtra("uris", uris));
        } catch (RuntimeException e) {
            Log.w("XrGame", "Private observer notification failed", e);
        }
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        String name = method.getName();
        if ("registerContentObserver".equals(name) && args.length >= 4 && args[0] instanceof Uri
                && local((Uri) args[0]) && args[2] instanceof IInterface) {
            Entry entry = new Entry((Uri) args[0], (boolean) args[1], (IInterface) args[2], (int) args[3]);
            synchronized (observers) { if (!retired) observers.add(entry); }
            updateSubscription();
            Log.d("XrGame", "Private observer registered");
            return null;
        }
        if ("unregisterContentObserver".equals(name) && args[0] instanceof IInterface) {
            IBinder key = ((IInterface) args[0]).asBinder();
            boolean removed;
            synchronized (observers) { removed = observers.removeIf(e -> e.observer.asBinder() == key); }
            if (removed) updateSubscription();
            // The same observer may also have subscriptions to system providers.
        }
        if ("notifyChange".equals(name) && args.length >= 5 && args[0] instanceof Uri[]) {
            Uri[] all = (Uri[]) args[0];
            ArrayList<Uri> owned = new ArrayList<>(), other = new ArrayList<>();
            for (Uri uri : all) (local(uri) ? owned : other).add(uri);
            if (!owned.isEmpty()) {
                publish(owned, (int) args[3], (int) args[4]);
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
            throws ReflectiveOperationException {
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
                if (e.getCause() instanceof RuntimeException) throw (RuntimeException) e.getCause();
                if (e.getCause() instanceof Error) throw (Error) e.getCause();
                if (!(e.getCause() instanceof android.os.RemoteException)) throw e;
                synchronized (observers) { observers.removeIf(entry -> entry.observer == observer); }
                updateSubscription();
            }
        }
        if (delivered != 0 && firstDelivery.compareAndSet(false, true))
            Log.i("XrGame", "First private observer delivery confirmed");
    }
}
