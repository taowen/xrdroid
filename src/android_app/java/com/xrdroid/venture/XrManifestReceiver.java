// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.AppComponentFactory;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.util.Log;
import java.lang.reflect.Method;

/** A stable filter registration with one manifest receiver per delivery. */
final class XrManifestReceiver extends BroadcastReceiver {
    private static final Method SET_RESULT = findSetter();
    private static final AppComponentFactory FACTORY = new AppComponentFactory();
    private final ClassLoader loader;
    private final ComponentName component;

    // Some Android releases expose this public Framework method to apps,
    // but it is not part of the SDK. Respect platform access restrictions.
    private static Method findSetter() {
        try {
            return BroadcastReceiver.class.getMethod("setPendingResult", PendingResult.class);
        } catch (NoSuchMethodException | SecurityException unavailable) {
            Log.i("XrGame", "Using persistent receiver instances for manifest filters");
            return null;
        }
    }

    static BroadcastReceiver instantiate(ClassLoader loader, String name, Intent intent)
            throws ClassNotFoundException, InstantiationException, IllegalAccessException {
        Class<?> bound = XrComponentLoader.bind(loader.loadClass(name).asSubclass(BroadcastReceiver.class));
        ClassLoader boundLoader = bound.getClassLoader();
        AppComponentFactory factory = XrComponentFactory.guestFactoryFor(boundLoader);
        if (factory != null) {
            try {
                BroadcastReceiver receiver = factory.instantiateReceiver(
                        boundLoader, bound.getName(), intent);
                if (receiver != null) return receiver;
            } catch (Throwable error) {
                Log.w("XrGame", "Guest AppComponentFactory receiver failed", error);
            }
        }
        return FACTORY.instantiateReceiver(boundLoader, bound.getName(), intent);
    }

    static BroadcastReceiver create(ClassLoader loader, ActivityInfo info)
            throws ReflectiveOperationException {
        if (SET_RESULT == null) return instantiate(loader, info.name, null);
        return new XrManifestReceiver(loader, new ComponentName(info.packageName, info.name));
    }

    private XrManifestReceiver(ClassLoader loader, ComponentName component) {
        this.loader = loader;
        this.component = component;
    }

    @Override public void onReceive(Context context, Intent incoming) {
        Intent intent = new Intent(incoming).setComponent(component);
        // Undo the package translation in routeBroadcast for package-scoped sends.
        if (context.getPackageName().equals(intent.getPackage()))
            intent.setPackage(component.getPackageName());
        intent.setExtrasClassLoader(loader);
        BroadcastReceiver target;
        try {
            target = instantiate(loader, component.getClassName(), intent);
        } catch (ReflectiveOperationException | LinkageError | RuntimeException e) {
            Log.w("XrGame", "Unavailable private receiver " + component, e);
            return;
        }

        // Transfer the actual Android result. If the guest calls goAsync(),
        // it owns finish(); otherwise give the result back to the dispatcher.
        PendingResult pending = goAsync();
        try {
            SET_RESULT.invoke(target, pending);
        } catch (ReflectiveOperationException e) {
            pending.finish();
            Log.e("XrGame", "Cannot deliver broadcast to " + component, e);
            return;
        }
        try {
            target.onReceive(context, intent);
        } finally {
            PendingResult remaining = target.goAsync();
            if (remaining != null) {
                try {
                    SET_RESULT.invoke(this, remaining);
                } catch (ReflectiveOperationException e) {
                    remaining.finish();
                    Log.e("XrGame", "Cannot return broadcast result for " + component, e);
                }
            }
        }
    }
}
