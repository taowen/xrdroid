// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ContentResolver;
import android.content.pm.ProviderInfo;
import android.net.Uri;
import android.os.Binder;
import java.lang.reflect.*;
import java.util.List;

// Isolated app_process. Never register a subscription with system_server.
public final class Run {
    private static int deliveries;
    private static void check(boolean value) {
        if (!value) throw new AssertionError("deliveries=" + deliveries);
    }
    public static void main(String[] args) throws Exception {
        Field slot = ContentResolver.class.getDeclaredField("sContentService");
        slot.setAccessible(true);
        Class<?> api = slot.getType();
        Object original = slot.get(null);
        Object system = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                (proxy, method, params) -> { throw new AssertionError(method); });
        slot.set(null, system);
        try {
            ProviderInfo info = new ProviderInfo();
            info.authority = "com.xrdroid.test.one;com.xrdroid.test.two";
            Uri uri = Uri.parse("content://com.xrdroid.test.two/item");
            Class<?> observer = Class.forName("android.database.IContentObserver");
            Binder binder = new Binder();
            Object receiver = Proxy.newProxyInstance(observer.getClassLoader(), new Class<?>[]{observer},
                    (proxy, method, params) -> {
                        if ("asBinder".equals(method.getName())) return binder;
                        check("onChangeEtc".equals(method.getName()));
                        deliveries++;
                        return null;
                    });
            Method register = api.getMethod("registerContentObserver", Uri.class, boolean.class,
                    observer, int.class, int.class);
            Method notify = api.getMethod("notifyChange", Uri[].class, observer,
                    boolean.class, int.class, int.class, int.class, String.class);
            XrLocalObservers old = XrLocalObservers.install(List.of(info));
            Object first = slot.get(null);
            check(old != null && first != system);
            register.invoke(first, uri, false, receiver, 0, 36);
            notify.invoke(first, new Uri[]{uri}, null, false, 0, 0, 36, "fixture");
            check(deliveries == 1);
            XrLocalObservers retry = XrLocalObservers.install(List.of(info));
            check(retry != null);
            retry.discard();
            check(slot.get(null) == first);
            XrLocalObservers next = XrLocalObservers.install(List.of(info));
            Object current = slot.get(null);
            old.discard();
            check(current != first && slot.get(null) == current);
            notify.invoke(current, new Uri[]{uri}, null, false, 0, 0, 36, "fixture");
            check(deliveries == 1);
            next.discard();
            next.discard();
            check(slot.get(null) == system);
            System.out.println("PASS private observer delivery, retry, stale owner and final cleanup");
        } finally {
            slot.set(null, original);
        }
    }
}
