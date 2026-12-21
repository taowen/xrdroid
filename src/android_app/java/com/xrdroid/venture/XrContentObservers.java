// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ContentResolver;
import android.content.pm.ProviderInfo;
import android.database.ContentObserver;
import android.net.Uri;
import android.util.Log;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Collection;
import java.util.concurrent.ConcurrentHashMap;

/** registerContentObserver is final and goes straight to ContentService. In
 * the guest process only, translate local observer addresses in both directions.
 * Android still owns subscription matching, batching, user checks and delivery. */
final class XrContentObservers implements InvocationHandler {
    private final XrProviders providers;
    private final Object service;
    private final Method register, unregister, notify, transport, dispatch;
    private final ConcurrentHashMap<Object, Object> relays = new ConcurrentHashMap<>();

    static boolean install(XrProviders providers) {
        try {
            Method getter = ContentResolver.class.getMethod("getContentService");
            Class<?> api = getter.getReturnType();
            Object service = getter.invoke(null);
            if (service == null) return false;
            XrContentObservers handler = new XrContentObservers(providers, service, api);
            Object proxy = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api}, handler);
            Field field = ContentResolver.class.getDeclaredField("sContentService");
            field.setAccessible(true);
            if (field.get(null) != service) return false;
            field.set(null, proxy);
            return true;
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            Log.w("XrGame", "Private observer routing unavailable", e);
            return false;
        }
    }

    private XrContentObservers(XrProviders providers, Object service, Class<?> api)
            throws ReflectiveOperationException {
        this.providers = providers;
        this.service = service;
        transport = ContentObserver.class.getMethod("getContentObserver");
        Class<?> observer = transport.getReturnType();
        dispatch = observer.getMethod("onChangeEtc", boolean.class, Uri[].class, int.class, int.class);
        register = api.getMethod("registerContentObserver", Uri.class, boolean.class, observer, int.class, int.class);
        unregister = api.getMethod("unregisterContentObserver", observer);
        notify = api.getMethod("notifyChange", Uri[].class, observer, boolean.class, int.class, int.class,
                int.class, String.class);
    }

    static Uri map(XrProviders providers, Uri uri) {
        if (uri == null || !"content".equals(uri.getScheme())) return uri;
        ProviderInfo info = providers.resolve(uri.getAuthority());
        if (info == null) return uri;
        String path = uri.getEncodedPath();
        String prefix = "/changes/" + Uri.encode(info.packageName) + "/" + uri.getEncodedAuthority();
        return uri.buildUpon().authority(XrComponentFactory.STARTUP)
                .encodedPath(prefix + (path == null ? "" : path)).build();
    }

    private static Uri restore(Uri uri) {
        if (uri == null || !XrComponentFactory.STARTUP.equals(uri.getAuthority())) return uri;
        String path = uri.getEncodedPath();
        if (path == null || !path.startsWith("/changes/")) return uri;
        int offset = path.indexOf('/', "/changes/".length()) + 1;
        if (offset == 0) return uri;
        int end = path.indexOf('/', offset);
        return uri.buildUpon().encodedAuthority(end < 0 ? path.substring(offset) : path.substring(offset, end))
                .encodedPath(end < 0 ? "" : path.substring(end)).build();
    }

    private final class Relay extends ContentObserver {
        private final Object target;
        private final int user;
        Relay(Object target, int user) {
            super(null);
            this.target = target;
            this.user = user;
        }

        @Override public void onChange(boolean self, Collection<Uri> uris, int flags) {
            Uri[] original = new Uri[uris.size()];
            int i = 0;
            for (Uri uri : uris) original[i++] = restore(uri);
            try {
                dispatch.invoke(target, self, original, flags, user);
            } catch (InvocationTargetException e) {
                Throwable cause = e.getCause();
                if (cause instanceof RuntimeException) throw (RuntimeException) cause;
                if (cause instanceof Error) throw (Error) cause;
                Log.w("XrGame", "Private observer unavailable", cause);
            } catch (IllegalAccessException e) {
                Log.w("XrGame", "Cannot deliver private provider change", e);
            }
        }
    }

    private Object forward(Method method, Object... args) throws Throwable {
        try {
            return method.invoke(service, args);
        } catch (InvocationTargetException e) {
            throw e.getCause();
        }
    }

    // Don't publish a relay until the framework accepts its first registration.
    // A single observer may also have unrelated system subscriptions.
    private synchronized Object subscribe(Object[] args, Uri mapped) throws Throwable {
        Object observer = args[2];
        Object relay = relays.get(observer);
        if (relay == null) relay = transport.invoke(new Relay(observer, (int) args[3]));
        args[0] = mapped;
        args[2] = relay;
        Object result = forward(register, args);
        relays.put(observer, relay);
        return result;
    }

    private synchronized void unsubscribe(Object observer) throws Throwable {
        Object relay = relays.get(observer);
        if (relay != null) {
            forward(unregister, relay);
            relays.remove(observer);
        }
    }

    private Object sendChanges(Object[] args) throws Throwable {
        Uri[] source = (Uri[]) args[0];
        Uri[] mapped = null;
        int local = 0;
        for (int i = 0; i < source.length; ++i) {
            Uri uri = map(providers, source[i]);
            if (uri == source[i]) continue;
            if (mapped == null) mapped = source.clone();
            mapped[i] = uri;
            ++local;
        }
        if (mapped == null) return forward(notify, args);
        Object relay = args[1] == null ? null : relays.get(args[1]);
        if (relay != null) {
            // Self-notification filtering depends on binder identity. Only
            // private subscriptions use the relay binder.
            if (local != source.length) {
                ArrayList<Uri> external = new ArrayList<>(source.length - local);
                ArrayList<Uri> internal = new ArrayList<>(local);
                for (int i = 0; i < source.length; ++i) {
                    if (mapped[i] == source[i]) external.add(source[i]);
                    else internal.add(mapped[i]);
                }
                args[0] = external.toArray(new Uri[0]);
                forward(notify, args);
                mapped = internal.toArray(new Uri[0]);
            }
            args[1] = relay;
        }
        args[0] = mapped;
        return forward(notify, args);
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        if (register.equals(method)) {
            Uri mapped = map(providers, (Uri) args[0]);
            if (mapped != args[0]) return subscribe(args, mapped);
        } else if (unregister.equals(method)) {
            unsubscribe(args[0]);
        } else if (notify.equals(method)) {
            return sendChanges(args);
        }
        return forward(method, args);
    }
}
