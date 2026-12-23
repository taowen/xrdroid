// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.LocaleManager;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.os.LocaleList;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Proxy;

/** The private APK has no installed per-app locale entry. Keep its language
 * choice in its own data directory. Never set the host or system language. */
final class XrGuestLocales {
    private final Resources resources;
    private final LocaleList initial;
    private final SharedPreferences preferences;

    private XrGuestLocales(Context base) {
        resources = base.getResources();
        initial = resources.getConfiguration().getLocales();
        preferences = base.getSharedPreferences("xrdroid.application_locales", Context.MODE_PRIVATE);
        LocaleList saved = get();
        if (!saved.isEmpty()) apply(saved);
    }

    private LocaleList get() {
        return LocaleList.forLanguageTags(preferences.getString("tags", ""));
    }

    private synchronized void set(LocaleList locales) {
        if (get().equals(locales)) return;
        apply(locales);
        preferences.edit().putString("tags", locales.toLanguageTags()).apply();
    }

    @SuppressWarnings("deprecation")
    private void apply(LocaleList locales) {
        Configuration config = new Configuration(resources.getConfiguration());
        config.setLocales(locales.isEmpty() ? initial : locales);
        resources.updateConfiguration(config, resources.getDisplayMetrics());
    }

    static void install(Context base, Object[] cache) throws ReflectiveOperationException {
        LocaleManager manager = base.getSystemService(LocaleManager.class);
        if (manager == null) return;
        Field field = LocaleManager.class.getDeclaredField("mService");
        field.setAccessible(true);
        Object system = field.get(manager);
        if (system == null) return;
        String pkg = base.getPackageName();
        Integer user = (Integer) Context.class.getDeclaredMethod("getUserId").invoke(base);
        Class<?> api = field.getType();
        XrGuestLocales local = new XrGuestLocales(base);
        Object proxy = Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[]{api},
                (ignored, method, args) -> {
                    if (args != null && args.length >= 2 && pkg.equals(args[0]) && user.equals(args[1])) {
                        if ("getApplicationLocales".equals(method.getName()) && args.length == 2)
                            return local.get();
                        if ("setApplicationLocales".equals(method.getName())
                                && args.length >= 3 && args[2] instanceof LocaleList) {
                            local.set((LocaleList) args[2]);
                            return null;
                        }
                    }
                    try { return method.invoke(system, args); }
                    catch (InvocationTargetException failure) { throw failure.getCause(); }
                });
        Constructor<LocaleManager> ctor = LocaleManager.class.getDeclaredConstructor(Context.class, api);
        ctor.setAccessible(true);
        XrStubContext.replaceGuestService(cache, manager, ctor.newInstance(base, proxy));
    }
}
