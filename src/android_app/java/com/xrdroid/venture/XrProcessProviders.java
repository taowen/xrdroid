// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.Context;
import android.content.Intent;
import android.content.pm.ProviderInfo;
import android.os.Bundle;
import android.os.IBinder;
import android.os.IInterface;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;

/** Private provider transports travel only on explicit, non-exported service
 * routes. The receiving worker takes metadata from its own archive. */
final class XrProcessProviders {
    private static final String EXTRA = "com.xrdroid.venture.PROVIDERS";
    private static final Bundle published = new Bundle();
    private static String session;

    private XrProcessProviders() {}

    static synchronized void attach(Intent intent, String id) {
        if (id != null && id.equals(session) && !published.isEmpty())
            intent.putExtra(EXTRA, new Bundle(published));
    }

    private static synchronized void publish(String id, String name, IBinder binder) {
        if (id == null || id.isEmpty()) return;
        if (!id.equals(session)) {
            published.clear();
            session = id;
        }
        published.putBinder(name, binder);
    }

    static void install(XrStubContext context, ProviderInfo[] providers, Intent service)
            throws ReflectiveOperationException {
        if (providers == null || providers.length == 0) return;
        String process = XrStubRoutes.processName();
        String pkg = context.getPackageName();
        if (process == null || process.isEmpty()) process = pkg;
        String sessionId = XrStubRoutes.sessionId();
        Bundle incoming = service == null ? null : service.getBundleExtra(EXTRA);
        List<ProviderInfo> local = new ArrayList<>();
        List<ProviderInfo> remote = new ArrayList<>();
        HashSet<String> declared = new HashSet<>();
        for (ProviderInfo info : providers) {
            if (info == null || info.authority == null || !pkg.equals(info.packageName)) continue;
            for (String name : info.authority.split(";")) declared.add(name);
            if (!info.enabled) continue;
            String owner = info.processName == null ? pkg : info.processName;
            if (info.multiprocess || process.equals(owner)) local.add(new ProviderInfo(info));
            else if (incoming != null && incoming.containsKey(info.name)) remote.add(new ProviderInfo(info));
        }
        if (local.isEmpty() && remote.isEmpty()) return;
        local.sort((a, b) -> Integer.compare(b.initOrder, a.initOrder));
        Framework framework = new Framework(!remote.isEmpty());
        // A local provider may query another process during its own onCreate.
        int imported = 0;
        for (ProviderInfo info : remote) {
            IBinder binder = incoming.getBinder(info.name);
            if (binder == null || !binder.isBinderAlive()) continue;
            framework.install(context, prepare(context, info, declared), binder);
            publish(sessionId, info.name, binder);
            imported++;
        }
        for (ProviderInfo info : local) {
            IBinder binder = framework.install(context, prepare(context, info, declared), null);
            publish(sessionId, info.name, binder);
        }
        Log.i("XrGame", "Provider initialization process=" + process + " count=" + local.size()
                + " imported=" + imported);
    }

    private static ProviderInfo prepare(XrStubContext context, ProviderInfo info, HashSet<String> declared) {
        info.applicationInfo = context.mAppInfo;
        String host = XrStubRoutes.hostPackage();
        for (String name : info.authority.split(";")) {
            if (host.isEmpty() || !name.startsWith(info.packageName + ".")) continue;
            String alias = host + name.substring(info.packageName.length());
            if (declared.add(alias)) info.authority += ";" + alias;
        }
        return info;
    }

    // Mirror ActivityThread's local installation without publishing guest
    // authorities to system_server. The runtime owns the transport lifetime.
    private static final class Framework {
        private final Class<?> holder = Class.forName("android.app.ContentProviderHolder");
        private final Field provider = holder.getField("provider");
        private final Class<?> type = Class.forName("android.app.ActivityThread");
        private final Object thread = type.getMethod("currentActivityThread").invoke(null);
        private final Method install = type.getDeclaredMethod("installProvider", Context.class,
                holder, ProviderInfo.class, boolean.class, boolean.class, boolean.class);

        private final Constructor<?> newHolder;
        private final Method asInterface;
        private final Field noReleaseNeeded;

        Framework(boolean importsProviders) throws ReflectiveOperationException {
            newHolder = importsProviders ? holder.getConstructor(ProviderInfo.class) : null;
            asInterface = importsProviders ? Class.forName("android.content.ContentProviderNative")
                    .getMethod("asInterface", IBinder.class) : null;
            noReleaseNeeded = importsProviders ? holder.getField("noReleaseNeeded") : null;
            install.setAccessible(true);
        }

        IBinder install(Context context, ProviderInfo info, IBinder binder)
                throws ReflectiveOperationException {
            Object source = null;
            if (binder != null) {
                source = newHolder.newInstance(info);
                provider.set(source, asInterface.invoke(null, binder));
                noReleaseNeeded.setBoolean(source, true);
            }
            try {
                Object result = install.invoke(thread, context, source, info, false, true, true);
                if (result == null || provider.get(result) == null)
                    throw new IllegalStateException("Missing provider transport " + info.name);
                return ((IInterface) provider.get(result)).asBinder();
            } catch (InvocationTargetException error) {
                throw new IllegalStateException("Provider initialization failed " + info.name, error.getCause());
            }
        }
    }
}
