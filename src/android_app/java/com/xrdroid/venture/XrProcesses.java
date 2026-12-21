// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.app.Application;
import android.content.pm.ComponentInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import java.util.ArrayList;

/** Manifest process groups are stable across cold starts, regardless of
 * component launch order. A worker is a same-UID process, never an isolated UID. */
final class XrProcesses {
    static final String MAIN = "com.xrdroid.venture";
    static final String WORKER = MAIN + ":xr_worker";
    static final String PROVIDER = MAIN + ".XrWorkerStartup";
    final int current = workerIndex(Application.getProcessName());

    static int workerIndex(String process) {
        if (process != null && process.startsWith(WORKER))
            for (int i = 0; i < XrSlots.WORKERS; i++) if (process.equals(WORKER + i)) return i;
        return -1;
    }

    // Preserve each declaration. Native planning needs the per-policy demand,
    // including processes declared only by a provider.
    static String[] services(PackageInfo pkg, boolean stopWithTask) {
        ArrayList<String> names = new ArrayList<>();
        if (pkg.services != null) for (ServiceInfo service : pkg.services) {
            if ((service.flags & ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) continue;
            if (((service.flags & ServiceInfo.FLAG_STOP_WITH_TASK) != 0) == stopWithTask)
                include(names, service);
        }
        return names.toArray(new String[0]);
    }

    static String[] providers(PackageInfo pkg) {
        ArrayList<String> names = new ArrayList<>();
        if (pkg.providers != null) for (ComponentInfo provider : pkg.providers) include(names, provider);
        return names.toArray(new String[0]);
    }

    private static void include(ArrayList<String> names, ComponentInfo info) {
        if (info.enabled && info.processName != null) names.add(info.processName);
    }

    boolean local(ComponentInfo info) {
        return current == index(info);
    }

    int index(ComponentInfo info) {
        return info.processName == null ? -1 : XrRuntime.processIndex(info.processName);
    }
}
