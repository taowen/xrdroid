// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.sandbox;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageInfo;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Set;

/** Secondary stub Activities for multi-Activity Quest games in :stub1. */
public abstract class GuestActivity extends Activity {
    public static final class A extends GuestActivity {}
    public static final class B extends GuestActivity {}

    private static final String[] STUBS = {
        A.class.getName(), B.class.getName()
    };

    static boolean isStub(String name) {
        for (String stub : STUBS) if (stub.equals(name)) return true;
        return false;
    }

    static final class Routes {
        private final String game, host;
        private final Set<String> allowed = new HashSet<>();
        private final HashMap<String, String> assigned = new HashMap<>();

        Routes(PackageInfo info, String host, String primaryActivity) {
            this.host = host;
            this.game = info.packageName;
            if (info.activities == null) return;
            for (ActivityInfo activity : info.activities) {
                if (activity.enabled && game.equals(activity.packageName)
                        && !activity.name.equals(primaryActivity)
                        && (activity.processName == null
                        || (info.applicationInfo != null
                        && info.applicationInfo.processName.equals(activity.processName)))) {
                    allowed.add(activity.name);
                }
            }
        }

        synchronized Intent route(Intent source) {
            if (source == null) return null;
            ComponentName target = source.getComponent();
            if (target == null || !allowed.contains(target.getClassName())
                    || !(game.equals(target.getPackageName()) || host.equals(target.getPackageName())))
                return source;
            String stub = assigned.get(target.getClassName());
            if (stub == null) {
                if (assigned.size() == STUBS.length) return source;
                stub = STUBS[assigned.size()];
                assigned.put(target.getClassName(), stub);
            }
            return new Intent(source).setPackage(host).setClassName(host, stub);
        }

        synchronized String target(String stub) {
            for (String name : assigned.keySet()) if (stub.equals(assigned.get(name))) return name;
            return null;
        }
    }
}
