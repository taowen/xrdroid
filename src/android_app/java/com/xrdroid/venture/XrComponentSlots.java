// SPDX-License-Identifier: GPL-3.0-or-later
package com.xrdroid.venture;

import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.pm.ServiceInfo;

/** Android can recreate a task or restart a Service without its original Intent.
 * Persist each first-use assignment until the library starts a new session. */
final class XrComponentSlots {
    static final String ACTIVITY = "com.xrdroid.venture.XrChildActivity";
    static final String SERVICE = "com.xrdroid.venture.XrService";
    final XrWorkerSession workers;

    XrComponentSlots(Context host, String session) {
        workers = new XrWorkerSession(host, session);
    }

    String activity(ActivityInfo info) {
        if (workers.isWorker) return workers.request("activity", info.name);
        int mode = info.launchMode;
        String slot = XrRuntime.activity(info.name, mode);
        if (slot == null) throw new ActivityNotFoundException("No private activity slot for " + info.name + " mode=" + mode);
        return slot;
    }

    String service(ServiceInfo info, int worker) {
        if (workers.isWorker) return workers.request("service", info.name);
        boolean stop = (info.flags & ServiceInfo.FLAG_STOP_WITH_TASK) != 0;
        String slot = XrRuntime.service(info.name, stop, worker);
        if (slot == null) throw new IllegalStateException("Private service capacity reached for " + info.name);
        return slot;
    }

    String assigned(String name) {
        return workers.isWorker ? workers.request("assigned", name) : XrRuntime.assigned(name);
    }

    String target(String slot) {
        return workers.isWorker ? workers.request("target", slot) : XrRuntime.target(slot);
    }
}
