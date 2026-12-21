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
    private final AppComponentFactory factory;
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

    static BroadcastReceiver create(AppComponentFactory factory, ClassLoader loader, ActivityInfo info)
            throws ReflectiveOperationException {
        if (SET_RESULT == null) return factory.instantiateReceiver(loader, info.name, null);
        return new XrManifestReceiver(factory, loader, new ComponentName(info.packageName, info.name));
    }

    private XrManifestReceiver(AppComponentFactory factory, ClassLoader loader, ComponentName component) {
        this.factory = factory;
        this.loader = loader;
        this.component = component;
    }

    @Override public void onReceive(Context context, Intent incoming) {
        Intent intent = new Intent(incoming).setComponent(component);
        intent.setExtrasClassLoader(loader);
        BroadcastReceiver target;
        try {
            target = factory.instantiateReceiver(loader, component.getClassName(), intent);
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
