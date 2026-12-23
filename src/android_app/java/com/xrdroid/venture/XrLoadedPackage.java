// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.ApplicationInfo;
import java.lang.ref.WeakReference;
import java.lang.reflect.Field;
import java.util.Map;

/** Tracks only the ActivityThread cache write made by one cold package load. */
final class XrLoadedPackage {
    final Object loaded;
    private final Object lock;
    private final Map<String, WeakReference<?>> packages;
    private final String key;
    private final WeakReference<?> previous;
    private final WeakReference<?> installed;

    private static Object field(Class<?> type, Object thread, String name)
            throws ReflectiveOperationException {
        Field field = type.getDeclaredField(name);
        field.setAccessible(true);
        return field.get(thread);
    }

    @SuppressWarnings("unchecked")
    XrLoadedPackage(ApplicationInfo info) throws ReflectiveOperationException {
        Class<?> at = Class.forName("android.app.ActivityThread");
        Class<?> compat = Class.forName("android.content.res.CompatibilityInfo");
        Object thread = at.getMethod("currentActivityThread").invoke(null);
        Object defaults = compat.getField("DEFAULT_COMPATIBILITY_INFO").get(null);
        java.lang.reflect.Method load = at.getMethod("getPackageInfoNoCheck", ApplicationInfo.class, compat);
        lock = field(at, thread, "mResourcesManager");
        packages = (Map<String, WeakReference<?>>) field(at, thread, "mPackages");
        key = info.packageName;
        // ActivityThread.getPackageInfo uses this monitor on B3110. Release
        // it before loading guest code, installing providers or calling attach.
        synchronized (lock) {
            previous = packages.get(key);
            loaded = load.invoke(thread, info, defaults);
            installed = packages.get(key);
        }
    }

    // A refreshed WeakReference to the same package is still valid.
    // Some Framework loads intentionally do not populate the cache.
    void verifyOwner() {
        synchronized (lock) {
            WeakReference<?> current = packages.get(key);
            if (current == null && installed == null) return;
            if (current == null || current.get() != loaded)
                throw new IllegalStateException("LoadedApk displaced during startup for " + key);
        }
    }

    void rollback() {
        if (installed == null || installed == previous || loaded == null) return;
        synchronized (lock) {
            if (packages.get(key) != installed || installed.get() != loaded) return;
            if (previous == null) packages.remove(key);
            else packages.put(key, previous);
        }
    }
}
