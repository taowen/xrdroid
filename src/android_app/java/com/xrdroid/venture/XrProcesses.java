// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Application;
import android.content.pm.ComponentInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import java.util.ArrayList;
import java.util.TreeSet;

/** Manifest process groups are stable across cold starts, regardless of
 * component launch order. A worker is a same-UID process, never an isolated UID. */
final class XrProcesses {
    static final String MAIN = "com.xrdroid.venture";
    static final String WORKER = MAIN + ":xr_worker";
    static final String PROVIDER = MAIN + ".XrWorkerStartup";
    private final String primary;
    private final ArrayList<String> workers;
    final int current;

    static int workerIndex(String process) {
        if (process != null && process.startsWith(WORKER))
            for (int i = 0; i < XrSlots.WORKERS; i++) if (process.equals(WORKER + i)) return i;
        return -1;
    }

    XrProcesses(PackageInfo pkg) {
        primary = pkg.applicationInfo.processName == null ? pkg.packageName : pkg.applicationInfo.processName;
        TreeSet<String> names = new TreeSet<>();
        if (pkg.services != null) for (ServiceInfo service : pkg.services)
            if ((service.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) == 0) include(names, service);
        if (pkg.providers != null) for (ComponentInfo provider : pkg.providers) include(names, provider);
        workers = new ArrayList<>(names);
        current = workerIndex(Application.getProcessName());
        if (current >= workers.size()) throw new IllegalStateException("Expired private worker");
    }

    private void include(TreeSet<String> names, ComponentInfo info) {
        if (info.enabled && info.processName != null && !info.processName.equals(primary)) names.add(info.processName);
    }

    boolean local(ComponentInfo info) {
        if (info.processName == null || primary.equals(info.processName)) return current < 0;
        return current >= 0 && workers.get(current).equals(info.processName);
    }

    int index(ComponentInfo info) {
        if (info.processName == null || info.processName.equals(primary)) return -1;
        int id = workers.indexOf(info.processName);
        if (id < 0 || id >= XrSlots.WORKERS)
            throw new IllegalStateException("Unavailable private process: " + info.processName);
        return id;
    }
}
