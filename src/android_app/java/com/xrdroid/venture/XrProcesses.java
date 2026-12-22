// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.pm.ComponentInfo;
import android.content.pm.PackageInfo;
import android.content.pm.ServiceInfo;
import java.util.ArrayList;

/** Manifest process declarations used to validate the private launch plan.
 * Components keep their manifest process names so the session records the
 * policies (regular/stopWithTask) and provider declarations it was built for. */
final class XrProcesses {
    private XrProcesses() {}

    // Preserve each declaration. Native planning needs the per-policy demand,
    // including processes declared only by a provider.
    static String[] services(PackageInfo pkg, boolean stopWithTask) {
        ArrayList<String> names = new ArrayList<>();
        if (pkg.services != null) for (ServiceInfo service : pkg.services) {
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
}
