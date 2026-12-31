// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import android.os.Bundle;
import android.os.Process;
import android.util.Log;
import java.util.HashSet;
import java.util.Set;

// Sanbuff StubReceiverBase and XRDroid 923a288e XrStubRoutes, restricted to
// explicit, private, same-process receivers. Android delivers the actual
// receiver returned by AppComponentFactory, including its PendingResult.
public final class GuestReceiver extends BroadcastReceiver {
    private static final String ROUTE = "com.xrdroid.sandbox.RECEIVER_ROUTE";
    private static final int GRANTS = Intent.FLAG_GRANT_READ_URI_PERMISSION
            | Intent.FLAG_GRANT_WRITE_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
            | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION;

    static final class Routes {
        private final Set<String> names = new HashSet<>();
        private final String pkg, host;

        Routes(PackageInfo info, String host) {
            this.host = host;
            pkg = info.packageName;
            if (info.receivers == null) return;
            for (ActivityInfo receiver : info.receivers) {
                if (receiver.enabled && !receiver.exported && receiver.permission == null
                        && pkg.equals(receiver.packageName)
                        && info.applicationInfo.processName.equals(receiver.processName))
                    names.add(receiver.name);
            }
        }

        private boolean local(ComponentName component) {
            return component != null && names.contains(component.getClassName())
                    && (pkg.equals(component.getPackageName()) || host.equals(component.getPackageName()));
        }

        Intent route(Intent original) {
            ComponentName target = original.getComponent();
            if (!local(target) || original.getSelector() != null || (original.getFlags() & GRANTS) != 0
                    || original.hasExtra(ROUTE) || (original.getPackage() != null
                    && !target.getPackageName().equals(original.getPackage()))) return original;
            Bundle route = new Bundle();
            route.putString("game", pkg);
            route.putString("target", target.flattenToString());
            route.putString("package", original.getPackage());
            route.putInt("pid", Process.myPid());
            route.putLong("start", Process.getStartElapsedRealtime());
            return new Intent(original).setPackage(host)
                    .setComponent(new ComponentName(host, GuestReceiver.class.getName())).putExtra(ROUTE, route);
        }

        String restore(Intent intent) {
            Bundle route = intent.getBundleExtra(ROUTE);
            if (route == null || !pkg.equals(route.getString("game"))
                    || route.getInt("pid") != Process.myPid()
                    || route.getLong("start", -1) != Process.getStartElapsedRealtime()
                    || (intent.getFlags() & GRANTS) != 0 || intent.getSelector() != null) return null;
            String flat = route.getString("target");
            ComponentName target = flat == null ? null : ComponentName.unflattenFromString(flat);
            String originalPackage = route.getString("package");
            if (!local(target) || (originalPackage != null && !target.getPackageName().equals(originalPackage)))
                return null;
            intent.removeExtra(ROUTE);
            intent.setComponent(target).setPackage(originalPackage);
            return target.getClassName();
        }
    }

    @Override public void onReceive(Context context, Intent intent) {
        Log.w("XRdroid", "Discarded stale or invalid game broadcast");
    }
}
